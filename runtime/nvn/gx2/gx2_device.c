#include "acnh_render_trace.h"
// Native Wii U Latte GX2 device lifecycle, 32 MiB MEM1 eDRAM RT allocator,
// Cemu-2.6-safe & real-HW-safe timestamp completion drain, DRS controller, and
// 1-pass Luma AMD FidelityFX CAS present pipeline with DRC GamePad mirroring.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <proc_ui/procui.h>

#include "acnh_perf_hooks.h"
#include "gx2/gx2_backend.h"

extern void vi_notify_vsync(void);

Gx2Device g_gx2;
// Boot-detected real Wii U hardware flag (initialized in main_wiiu.c before gx2_device_init()).
bool g_gx2_is_real_wiiu = false;
// Wave 25: non-zero while AcnhGx2Owner is actively replaying a GX2 command batch on Core 0.
volatile uint32_t g_gx2_replaying = 0u;

// ================================================================== MEM1 eDRAM RT allocator
void *gx2_rt_alloc(size_t size, size_t align, bool *out_in_mem1) {
    if (align < 256u) align = 256u;
    if (size == 0)    size  = align;
    void *p = wiiu_mem1_alloc(size, align);
    if (p) {
        if (out_in_mem1) *out_in_mem1 = true;
        g_gx2.mem1_rt_allocs++;
        return p;
    }
    p = wiiu_mem2_alloc(size, align);
    if (out_in_mem1) *out_in_mem1 = false;
    g_gx2.mem2_rt_fallbacks++;
    if (g_gx2.mem2_rt_fallbacks <= 8u) {
        LOG("[gx2] MEM1 full (free=%zu KiB): RT %zu KiB fell back to MEM2\n",
            wiiu_mem1_free_bytes() >> 10, size >> 10);
    }
    return p;
}

void gx2_rt_free(void *ptr, bool in_mem1) {
    if (!ptr) return;
    if (in_mem1) wiiu_mem1_free(ptr);
    else         wiiu_mem2_free(ptr);
}

// ================================================================== Cemu-2.6 & real-HW safe sync
// Cemu 2.6 exports GX2DrawDone as void even though WUT declares BOOL.
// Never trust GX2DrawDone()'s return value: compare retired vs last submitted timestamps.
bool gx2_drain_completed(void) {
    if (!g_gx2.initialized) return true;
    g_gx2.frame_drains++;
    g_gx2.total_drains++;
    GX2DrawDone();
    OSTime submitted = GX2GetLastSubmittedTimeStamp();
    return GX2GetRetiredTimeStamp() >= submitted;
}

// ================================================================== Cafe OS Core 0 GX2 owner + Async FIFO
// Wii U Cafe OS (gx2.rpl) and Cemu 2.6 bind the GX2 PM4 command ring to the thread/core
// that called GX2Init(). Running AcnhGx2Owner on Core 0 (WIIU_CORE_AUX) leaves Core 1's
// 2 MiB L2 cache 100% dedicated to AcnhMain while overlapping Guest CPU with GX2 replay!
typedef enum Gx2JobKind {
    GX2_JOB_SYNC_FN = 0,
    GX2_JOB_BATCH,
    GX2_JOB_FENCE,
    GX2_JOB_FLUSH,
    GX2_JOB_DESTROY_TEX,
    GX2_JOB_DESTROY_SMP,
    GX2_JOB_DESTROY_PROG,
    GX2_JOB_PRESENT,
} Gx2JobKind;

#define GX2_FIFO_CAP 64u

typedef struct __attribute__((aligned(32))) Gx2FifoJob {
    Gx2JobKind kind;
    union {
        struct {
            void (*fn)(void *);
            void *arg;
            volatile bool *done;
        } sync_fn;
        struct {
            uint64_t handles[32];
            int      count;
            uint64_t seq;
        } batch;
        struct {
            uint64_t seq;
        } fence;
        struct {
            Gx2TexBackend *tex_backend;
        } destroy_tex;
        struct {
            void *smp_backend;
        } destroy_smp;
        struct {
            NvnProgram *prog;
        } destroy_prog;
        struct {
            NvnTexture *tex;
            int         crop[4];
            bool        has_crop;
        } present;
    } u;
} Gx2FifoJob;

typedef struct __attribute__((aligned(32))) Gx2FenceSlot {
    uint64_t      seq;
    OSTime        ts;
    volatile bool done;
} Gx2FenceSlot;

static Gx2FifoJob   s_fifo[GX2_FIFO_CAP];
static Gx2FenceSlot s_fence_ts[64];
static uint64_t     s_batch_pub_seq      = 0ull;
static bool         s_batch_pub_inited   = false;
static uint32_t     s_low_draw_streak    = 0u;
static int          s_hw_swap_interval   = 1;

// Diagnostic only: serialize CPU frame production against actual GPU retirement.
static bool s_gfx_serial_present;
static bool s_gfx_serial_config_read;
static void read_gfx_serial_config(void) {
    if (s_gfx_serial_config_read) return;
    s_gfx_serial_config_read = true;
    FILE *f = fopen("/vol/external01/acnh_gfx_serial.txt", "rb");
    if (f) {
        s_gfx_serial_present = (fgetc(f) == '1');
        fclose(f);
    }
    LOG("[gx2/diag] serial_gpu_present=%u (SD acnh_gfx_serial.txt)\n",
        (unsigned)s_gfx_serial_present);
}

// Diagnostic only: let CPU replay consume a submitted batch before its producer
// continues. This does not flush GX2 or wait for GPU completion, and isolates
// deferred guest-memory reads from the separate serial-present experiment.
static bool s_gfx_submit_serial;
static bool s_gfx_submit_config_read;
static void read_gfx_submit_config(void) {
    if (s_gfx_submit_config_read) return;
    s_gfx_submit_config_read = true;
    FILE *f = fopen("/vol/external01/acnh_gfx_submit_serial.txt", "rb");
    if (f) {
        s_gfx_submit_serial = (fgetc(f) == '1');
        fclose(f);
    }
    LOG("[gx2/diag] serial_cpu_submit=%u (SD acnh_gfx_submit_serial.txt)\n",
        (unsigned)s_gfx_submit_serial);
}

static float        s_last_cas_ubo[8];
static bool         s_cas_ubo_valid      = false;
static volatile uint32_t s_flip_cb_count = 0u;
static uint64_t     s_pace_deadline_ns   = 0ull;
static uint64_t     s_prev_gpu_retire_ns = 0ull;
static bool         s_trimmed_for_3d     = false;

// 5-second rolling telemetry window (Core 0 only)
static uint64_t     s_5s_start_ns      = 0ull;
static uint32_t     s_5s_frames        = 0u;
static uint64_t     s_5s_draws_sum     = 0ull;
static uint64_t     s_5s_passes_sum    = 0ull;
static uint64_t     s_5s_cpu_work_ns   = 0ull;
static uint64_t     s_5s_cpu_wait_ns   = 0ull;
static uint64_t     s_5s_rep_ns        = 0ull;
static uint64_t     s_5s_gpu_ns        = 0ull;

// 7 quantized Latte-tile-aligned DRS steps (exact 64x36 increments on 1024x576; exact integers on 512x288)
#define DRS_STEP_COUNT 7u
#define DRS_MAX_STEP   6u
static const float s_drs_steps[DRS_STEP_COUNT] = {
    0.625f,   // 640x360  (62.50% emergency step; 640 = 10x64, 360 = 10x36)
    0.6875f,  // 704x396  (68.75%; 704 = 11x64, 396 = 11x36)
    0.75f,    // 768x432  (75.00%)
    0.8125f,  // 832x468  (81.25%)
    0.875f,   // 896x504  (87.50%)
    0.9375f,  // 960x540  (93.75%)
    1.0f      // 1024x576 (100.00%)
};

// Safe PPC32 rA=0 atomic add/sub (avoids Cemu 2.6 lwarx/stwcx. rA!=0 JIT hazard)
static inline void gx2_atomic_add_u32(volatile uint32_t *ptr, int32_t delta) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   add    %0, %0, %3\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(delta)
        : "cc", "memory");
#else
    __atomic_add_fetch(ptr, (uint32_t)delta, __ATOMIC_RELAXED);
#endif
}

// Lock-free tear-free 64-bit monotonic sequence load/store on 32-bit PowerPC (zero lwarx, zero libatomic)
static inline void seq64_store(volatile uint32_t *hi_pre, volatile uint32_t *lo,
                               volatile uint32_t *hi_post, uint64_t val) {
    uint32_t nh = (uint32_t)(val >> 32);
    uint32_t nl = (uint32_t)val;
    if (__builtin_expect(*hi_pre != nh, 0)) {
        *hi_pre = nh;
#ifdef __WIIU__
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
        *lo = nl;
#ifdef __WIIU__
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
        *hi_post = nh;
    } else {
#ifdef __WIIU__
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
        *lo = nl;
    }
}

static inline uint64_t seq64_load(const volatile uint32_t *hi_pre, const volatile uint32_t *lo,
                                  const volatile uint32_t *hi_post) {
    for (;;) {
        uint32_t h2 = *hi_post;
#ifdef __WIIU__
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        uint32_t l  = *lo;
#ifdef __WIIU__
        __asm__ __volatile__("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        uint32_t h1 = *hi_pre;
        if (__builtin_expect(h1 == h2, 1)) {
            return ((uint64_t)h1 << 32) | (uint64_t)l;
        }
    }
}

static void gx2_flip_event_cb(GX2EventType type, void *user_data) {
    (void)type;
    (void)user_data;
    __atomic_store_n(&s_flip_cb_count, __atomic_load_n(&s_flip_cb_count, __ATOMIC_RELAXED) + 1u, __ATOMIC_RELEASE);
    if (g_gx2.rpc_req_cv) {
        wiiu_cond_signal(g_gx2.rpc_req_cv);
    }
}

static void gx2_device_init_on_owner(void);
static void gx2_device_shutdown_on_owner(void);
static void flush_on_owner(void *arg);

static inline void fifo_publish_tail_locked(void) {
    uint32_t next_tail = g_gx2.fifo_tail + 1u;
    __atomic_store_n(&g_gx2.fifo_tail, next_tail, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_gx2.owner_sleeping, __ATOMIC_ACQUIRE) != 0u) {
        wiiu_cond_signal(g_gx2.rpc_req_cv);
    }
}

static void fifo_wait_space_locked(void) {
    uint32_t head = __atomic_load_n(&g_gx2.fifo_head, __ATOMIC_ACQUIRE);
    if ((g_gx2.fifo_tail - head) < GX2_FIFO_CAP) return;
    uint64_t tw0 = wiiu_time_ns();
    g_gx2.fifo_waiters++;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
    while ((g_gx2.fifo_tail - __atomic_load_n(&g_gx2.fifo_head, __ATOMIC_ACQUIRE)) >= GX2_FIFO_CAP &&
           !g_gx2.rpc_shutdown) {
        wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
    }
    gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
    g_gx2.fifo_waiters--;
    g_gx2.cpu_rpc_wait_ns += wiiu_time_ns() - tw0;
}

void gx2_exec_on_owner(void (*fn)(void *), void *arg) {
    if (!fn) return;
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        fn(arg);
        return;
    }
    volatile bool done = false;
    uint64_t tw0 = wiiu_time_ns();

    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    if (g_gx2.rpc_shutdown) {
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        return;
    }
    Gx2FifoJob *slot    = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
    slot->kind          = GX2_JOB_SYNC_FN;
    slot->u.sync_fn.fn  = fn;
    slot->u.sync_fn.arg = arg;
    slot->u.sync_fn.done = &done;
    fifo_publish_tail_locked();

    gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
    while (!done && !g_gx2.rpc_shutdown) {
        wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
    }
    gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
    g_gx2.cpu_rpc_wait_ns += wiiu_time_ns() - tw0;
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
}

void gx2_enqueue_batch(const uint64_t *handles, int count) {
    if (!handles || count <= 0) return;
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        // No asynchronous consumer can race this path, but its nested command lists
        // still need their lifetime/last-used accounting before execution.
        uint64_t bseq = backend_batch_submit_seq();
        nvn_cmdbuf_on_submit(handles, count, bseq ? bseq : 1ull);
        g_gx2_replaying = 1u;
        __asm__ __volatile__("" ::: "memory");
        gx2_replay_execute_batch_direct(handles, count);
        __asm__ __volatile__("" ::: "memory");
        g_gx2_replaying = 0u;
        return;
    }
    int pos = 0;
    while (pos < count) {
        int chunk = count - pos;
        if (chunk > 32) chunk = 32;
        // Phase 1: reserve the exact monotonic batch sequence under rpc_mtx, then release
        // rpc_mtx BEFORE nvn_cmdbuf_on_submit() so Core 0 wakeups and other RPC callers never
        // stall behind cmdbuf stamping and rpc_mtx/s_overflow_lock are never nested.
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        if (g_gx2.rpc_shutdown) {
            wiiu_mutex_unlock(g_gx2.rpc_mtx);
            return;
        }
        uint64_t prev_bseq = seq64_load(&g_gx2.batch_submit_hi_pre, &g_gx2.batch_submit_lo,
                                        &g_gx2.batch_submit_hi_post);
        if (!s_batch_pub_inited) {
            s_batch_pub_seq    = prev_bseq;
            s_batch_pub_inited = true;
        }
        uint64_t bseq = prev_bseq + 1ull;
        seq64_store(&g_gx2.batch_submit_hi_pre, &g_gx2.batch_submit_lo,
                    &g_gx2.batch_submit_hi_post, bseq);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);

        // Phase 2: pin the complete CALL/JUMP graph and fence batch_seqs outside rpc_mtx,
        // strictly BEFORE the release-store exposes this batch to Core 0 and trim_overflow.
        nvn_cmdbuf_on_submit(handles + pos, chunk, bseq);

        // Phase 3: publish to s_fifo in strict monotonic bseq order so batch_done_seq stays
        // monotonic even with concurrent producer threads.
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        while (s_batch_pub_seq + 1ull != bseq && !g_gx2.rpc_shutdown) {
            wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
        }
        if (!g_gx2.rpc_shutdown) {
            fifo_wait_space_locked();
        }
        if (g_gx2.rpc_shutdown) {
            wiiu_mutex_unlock(g_gx2.rpc_mtx);
            return;
        }
        Gx2FifoJob *slot     = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind           = GX2_JOB_BATCH;
        slot->u.batch.count  = chunk;
        slot->u.batch.seq    = bseq;
        memcpy(slot->u.batch.handles, handles + pos, (size_t)chunk * sizeof(uint64_t));
        s_batch_pub_seq      = bseq;
        fifo_publish_tail_locked();
        if (seq64_load(&g_gx2.batch_submit_hi_pre, &g_gx2.batch_submit_lo,
                       &g_gx2.batch_submit_hi_post) > bseq) {
            wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        }
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        // The owner needs rpc_mtx to wake waiters, so never wait while holding
        // the producer lock. Wait for this exact batch, not later GPU work.
        if (s_gfx_submit_serial) backend_wait_batch_seq(bseq);
        pos += chunk;
    }
}

uint64_t backend_batch_submit_seq(void) {
    if (!g_gx2.initialized) return 0ull;
    return seq64_load(&g_gx2.batch_submit_hi_pre, &g_gx2.batch_submit_lo,
                      &g_gx2.batch_submit_hi_post);
}

uint64_t backend_batch_done_seq(void) {
    if (!g_gx2.initialized) return ~0ull;
    return seq64_load(&g_gx2.batch_done_hi_pre, &g_gx2.batch_done_lo,
                      &g_gx2.batch_done_hi_post);
}

void backend_wait_batch_seq(uint64_t seq) {
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) return;
    // Fast lock-free exit if already completed
    uint64_t sub_now = backend_batch_submit_seq();
    uint64_t target  = (seq > sub_now) ? sub_now : seq;
    if (backend_batch_done_seq() >= target) return;

    wiiu_mutex_lock(g_gx2.rpc_mtx);
    sub_now = backend_batch_submit_seq();
    target  = (seq > sub_now) ? sub_now : seq;
    if (backend_batch_done_seq() < target && !g_gx2.rpc_shutdown) {
        uint64_t tw0 = wiiu_time_ns();
        g_gx2.batch_waiters++;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
        while (backend_batch_done_seq() < target && !g_gx2.rpc_shutdown) {
            wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
        }
        gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
        g_gx2.batch_waiters--;
        g_gx2.cpu_rpc_wait_ns += wiiu_time_ns() - tw0;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
}

void gx2_enqueue_destroy_tex(Gx2TexBackend *b) {
    if (!b) return;
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        gx2_destroy_tex_backend_on_owner(b);
        return;
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind                    = GX2_JOB_DESTROY_TEX;
        slot->u.destroy_tex.tex_backend = b;
        fifo_publish_tail_locked();
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        return;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    gx2_destroy_tex_backend_on_owner(b);
}

void gx2_enqueue_destroy_sampler(void *sb) {
    if (!sb) return;
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        gx2_destroy_sampler_backend_on_owner(sb);
        return;
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind                    = GX2_JOB_DESTROY_SMP;
        slot->u.destroy_smp.smp_backend = sb;
        fifo_publish_tail_locked();
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        return;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    gx2_destroy_sampler_backend_on_owner(sb);
}

void gx2_enqueue_destroy_program(NvnProgram *prog) {
    if (!prog) return;
    if (!g_gx2.initialized || !g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        gx2_replay_forget_program(prog);
        free(prog);
        return;
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind               = GX2_JOB_DESTROY_PROG;
        slot->u.destroy_prog.prog = prog;
        fifo_publish_tail_locked();
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        return;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    free(prog);
}

void backend_program_destroyed(NvnProgram *prog) {
    gx2_enqueue_destroy_program(prog);
}

void gx2_pump_owner_queue(uint64_t wait_ns) {
    // GX2 is owned by dedicated Core 0 AcnhGx2Owner thread; Core 1 main() sleeps so
    // AcnhMain gets 100% of Core 1 and its 2 MiB L2 cache.
    if (wait_ns) wiiu_sleep_ns(wait_ns);
}

// Executes a non-present FIFO job on Core 0 without holding rpc_mtx (zero mutex traffic on
// batch/flush/destroy jobs when no waiter is blocked!).
static void gx2_owner_exec_non_present_job(const Gx2FifoJob *job) {
    switch (job->kind) {
    case GX2_JOB_SYNC_FN:
        if (job->u.sync_fn.fn) job->u.sync_fn.fn(job->u.sync_fn.arg);
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        if (job->u.sync_fn.done) *job->u.sync_fn.done = true;
        wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        break;

    case GX2_JOB_BATCH:
        g_gx2_replaying = 1u;
        __asm__ __volatile__("" ::: "memory");
        gx2_replay_execute_batch_direct(job->u.batch.handles, job->u.batch.count);
        __asm__ __volatile__("" ::: "memory");
        g_gx2_replaying = 0u;
        seq64_store(&g_gx2.batch_done_hi_pre, &g_gx2.batch_done_lo,
                    &g_gx2.batch_done_hi_post, job->u.batch.seq);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_gx2.batch_waiters, __ATOMIC_ACQUIRE) > 0u, 0)) {
            wiiu_mutex_lock(g_gx2.rpc_mtx);
            wiiu_cond_broadcast(g_gx2.rpc_done_cv);
            wiiu_mutex_unlock(g_gx2.rpc_mtx);
        }
        break;

    case GX2_JOB_FENCE: {
        GX2Flush();
        OSTime ts = GX2GetLastSubmittedTimeStamp();
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        uint32_t idx = (uint32_t)(job->u.fence.seq & 63u);
        if (s_fence_ts[idx].seq == job->u.fence.seq) {
            s_fence_ts[idx].ts   = ts;
            s_fence_ts[idx].done = true;
        }
        wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        break;
    }

    case GX2_JOB_FLUSH:
        flush_on_owner(NULL);
        break;

    case GX2_JOB_DESTROY_TEX:
        gx2_destroy_tex_backend_on_owner(job->u.destroy_tex.tex_backend);
        break;

    case GX2_JOB_DESTROY_SMP:
        gx2_destroy_sampler_backend_on_owner(job->u.destroy_smp.smp_backend);
        break;

    case GX2_JOB_DESTROY_PROG:
        gx2_replay_forget_program(job->u.destroy_prog.prog);
        free(job->u.destroy_prog.prog);
        break;

    default:
        break;
    }
}

static inline void fifo_advance_head_lockfree(void) {
    uint32_t next_head = g_gx2.fifo_head + 1u;
    __atomic_store_n(&g_gx2.fifo_head, next_head, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&g_gx2.fifo_waiters, __ATOMIC_ACQUIRE) > 0u, 0)) {
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
    }
}

// Pops and executes AT MOST 1 currently queued non-present FIFO job on Core 0 without blocking.
// Caller must NOT hold g_gx2.rpc_mtx. Returns true if a job was executed.
static bool gx2_owner_drain_one_non_present_now(void) {
    if (!g_gx2.rpc_mtx) return false;
    uint32_t head = g_gx2.fifo_head;
    uint32_t tail = __atomic_load_n(&g_gx2.fifo_tail, __ATOMIC_ACQUIRE);
    if (head == tail) return false;
    const Gx2FifoJob *slot = &s_fifo[head & (GX2_FIFO_CAP - 1u)];
    if (slot->kind == GX2_JOB_PRESENT) return false;
    Gx2FifoJob job = *slot;
    fifo_advance_head_lockfree();
    gx2_owner_exec_non_present_job(&job);
    return true;
}

static void gx2_owner_thread_main(void *arg) {
    (void)arg;
    gx2_device_init_on_owner();

    wiiu_mutex_lock(g_gx2.rpc_mtx);
    g_gx2.rpc_init_done = true;
    wiiu_cond_broadcast(g_gx2.rpc_done_cv);
    wiiu_mutex_unlock(g_gx2.rpc_mtx);

    while (1) {
        uint32_t head = g_gx2.fifo_head;
        uint32_t tail = __atomic_load_n(&g_gx2.fifo_tail, __ATOMIC_ACQUIRE);
        if (head == tail) {
            wiiu_mutex_lock(g_gx2.rpc_mtx);
            __atomic_store_n(&g_gx2.owner_sleeping, 1u, __ATOMIC_RELEASE);
            while (g_gx2.fifo_head == g_gx2.fifo_tail && !g_gx2.rpc_shutdown) {
                wiiu_cond_wait(g_gx2.rpc_req_cv, g_gx2.rpc_mtx);
            }
            __atomic_store_n(&g_gx2.owner_sleeping, 0u, __ATOMIC_RELEASE);
            bool done_exit = (g_gx2.fifo_head == g_gx2.fifo_tail && g_gx2.rpc_shutdown);
            wiiu_mutex_unlock(g_gx2.rpc_mtx);
            if (done_exit) break;
            continue;
        }
        Gx2FifoJob job = s_fifo[head & (GX2_FIFO_CAP - 1u)];
        fifo_advance_head_lockfree();

        if (job.kind == GX2_JOB_PRESENT) {
            gx2_present(job.u.present.tex, job.u.present.has_crop ? job.u.present.crop : NULL);
            wiiu_mutex_lock(g_gx2.rpc_mtx);
            if (g_gx2.in_flight_presents > 0u) g_gx2.in_flight_presents--;
            wiiu_cond_broadcast(g_gx2.rpc_done_cv);
            wiiu_mutex_unlock(g_gx2.rpc_mtx);
        } else {
            gx2_owner_exec_non_present_job(&job);
        }
    }

    gx2_device_shutdown_on_owner();
}

static void sync_on_owner(void *arg) {
    (void)arg;
    gx2_replay_end_active_pass();
    gx2_tex_flush_pending_uploads();
    if (!gx2_drain_completed()) {
        g_gx2.gpu_faulted = true;
        LOG("[gx2] WARNING: gx2_drain_completed() retired < submitted\n");
    }
    gx2_replay_on_gpu_sync();
}

static void noop_on_owner(void *arg) { (void)arg; }

void backend_sync(void) {
    if (!g_gx2.initialized) return;
    gx2_exec_on_owner(sync_on_owner, NULL);
}

void backend_drain_fifo(void) {
    if (!g_gx2.initialized) return;
    gx2_exec_on_owner(noop_on_owner, NULL);
}

static void flush_on_owner(void *arg) {
    (void)arg;
    g_gx2.frame_flushes++;
    g_gx2.total_flushes++;
    GX2Flush();
}

void backend_flush(void) {
    if (!g_gx2.initialized) return;
    if (!g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        flush_on_owner(NULL);
        return;
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind       = GX2_JOB_FLUSH;
        fifo_publish_tail_locked();
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
}

uint64_t backend_fence_seq(void) {
    if (!g_gx2.initialized) return 0ull;
    if (!g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        GX2Flush();
        OSTime ts = GX2GetLastSubmittedTimeStamp();
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        uint64_t seq = ++g_gx2.submit_seq;
        uint32_t idx = (uint32_t)(seq & 63u);
        s_fence_ts[idx].seq  = seq;
        s_fence_ts[idx].ts   = ts;
        s_fence_ts[idx].done = true;
        wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
        return seq;
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    fifo_wait_space_locked();
    uint64_t seq = ++g_gx2.submit_seq;
    uint32_t idx = (uint32_t)(seq & 63u);
    s_fence_ts[idx].seq  = seq;
    s_fence_ts[idx].ts   = 0;
    s_fence_ts[idx].done = false;
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot  = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind        = GX2_JOB_FENCE;
        slot->u.fence.seq = seq;
        fifo_publish_tail_locked();
    } else {
        s_fence_ts[idx].done = true;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    return seq;
}

bool backend_seq_is_done(uint64_t seq) {
    if (!g_gx2.initialized || seq == 0ull) return true;
    uint32_t idx = (uint32_t)(seq & 63u);
    OSTime ts = 0;
    bool done = true;
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    if (s_fence_ts[idx].seq == seq) {
        done = s_fence_ts[idx].done;
        ts   = s_fence_ts[idx].ts;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    if (!done) return false;
    return (ts <= 0 || GX2GetRetiredTimeStamp() >= ts);
}

void backend_wait_seq(uint64_t seq) {
    if (!g_gx2.initialized || seq == 0ull) return;
    uint32_t idx = (uint32_t)(seq & 63u);
    OSTime ts = 0;

    wiiu_mutex_lock(g_gx2.rpc_mtx);
    if (s_fence_ts[idx].seq == seq && !s_fence_ts[idx].done && !g_gx2.rpc_shutdown) {
        uint64_t tw0 = wiiu_time_ns();
        gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
        while (s_fence_ts[idx].seq == seq && !s_fence_ts[idx].done && !g_gx2.rpc_shutdown) {
            wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
        }
        gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
        g_gx2.cpu_rpc_wait_ns += wiiu_time_ns() - tw0;
    }
    if (s_fence_ts[idx].seq == seq) {
        ts = s_fence_ts[idx].ts;
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);

    if (ts <= 0 || GX2GetRetiredTimeStamp() >= ts) return;
    // Wait directly on the calling guest thread instead of stalling Core 0's AcnhGx2Owner FIFO,
    // and account GPU-wait duration to cpu_rpc_wait_ns so Core 1 cpu_work_ms excludes GPU stalls.
    uint64_t tw0 = wiiu_time_ns();
    gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
    GX2WaitTimeStamp(ts);
    gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
    uint64_t dt_wait = wiiu_time_ns() - tw0;
    if (g_gx2.rpc_mtx) {
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        g_gx2.cpu_rpc_wait_ns += dt_wait;
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
    } else {
        g_gx2.cpu_rpc_wait_ns += dt_wait;
    }
}

static void swap_interval_on_owner(void *arg) {
    int interval = *(int *)arg;
    s_low_draw_streak  = 0u;
    // Hardware swap interval stays at 1 (60Hz flip) for 30fps soft pacing (interval>=2) or 1
    int hw = (interval <= 0) ? 0 : 1;
    s_hw_swap_interval = hw;
    GX2SetSwapInterval((uint32_t)hw);
}

void backend_set_swap_interval(int interval) {
    int requested = interval;
    if (interval < 1) interval = 1;
    if (interval > 4) interval = 4;
    g_gx2.swap_interval = interval;
    static uint32_t swap_diag_count;
    if (swap_diag_count++ < 8u) {
        LOG("[nvn/swap] requested=%d stored=%d initialized=%u\n",
            requested, interval, (unsigned)g_gx2.initialized);
    }
    if (g_gx2.initialized) gx2_exec_on_owner(swap_interval_on_owner, &interval);
}

// Cadence is requested by the NVN window, never inferred from scene complexity.
// Keep hardware flips at60Hz; larger intervals use a cumulative soft deadline.
static uint64_t pace_frame_period_ns(int interval) {
    if (interval < 1) interval = 1;
    if (interval > 4) interval = 4;
    return ((uint64_t)interval * 1000000000ull) / 60ull;
}

static uint64_t pace_next_deadline_ns(int interval, uint64_t previous_deadline,
                                      uint64_t frame_start, uint64_t now) {
    if (interval <= 1) return 0ull;
    // The actual prior flip is a lower bound: missed deadlines must not turn
    // subsequent frames into catch-up frames or accumulate an old timing debt.
    uint64_t base = previous_deadline > frame_start ? previous_deadline : frame_start;
    if (!base) base = now;
    uint64_t deadline = base + pace_frame_period_ns(interval);
    return deadline < now ? now : deadline;
}

static uint64_t pace_sleep_remaining_ns(uint64_t deadline, uint64_t now) {
    const uint64_t lead_margin_ns = 12000000ull;
    if (deadline <= now || deadline - now <= lead_margin_ns) return 0ull;
    return deadline - now - lead_margin_ns;
}

// ================================================================== DRS & CAS controls
static uint8_t drs_quantize_step(float s) {
    uint8_t best = DRS_MAX_STEP;
    float best_d = 10.0f;
    for (uint8_t i = 0; i < DRS_STEP_COUNT; i++) {
        float d = fabsf(s - s_drs_steps[i]);
        if (d < best_d) { best_d = d; best = i; }
    }
    return best;
}

void gx2_drs_set_scale(float sx, float sy) {
    if (sx < 0.625f) sx = 0.625f;
    if (sx > 1.0f)   sx = 1.0f;
    if (sy < 0.625f) sy = 0.625f;
    if (sy > 1.0f)   sy = 1.0f;
    uint8_t idx = drs_quantize_step(sx);
    g_gx2.drs_step_idx    = idx;
    g_gx2.drs_scale_x     = s_drs_steps[idx];
    g_gx2.drs_scale_y     = s_drs_steps[idx];
    g_gx2.frame_drs_scale = s_drs_steps[idx];
}

void gx2_drs_get_scale(float *sx, float *sy) {
    if (sx) *sx = g_gx2.frame_drs_scale;
    if (sy) *sy = g_gx2.frame_drs_scale;
}

void gx2_drs_set_override(int step_idx) {
    if (step_idx >= 0 && step_idx <= (int)DRS_MAX_STEP) {
        g_gx2.drs_override_step = (int8_t)step_idx;
        g_gx2.drs_step_idx      = (uint8_t)step_idx;
        g_gx2.drs_scale_x       = s_drs_steps[step_idx];
        g_gx2.drs_scale_y       = s_drs_steps[step_idx];
        g_gx2.frame_drs_scale   = s_drs_steps[step_idx];
    } else {
        g_gx2.drs_override_step = -1;
    }
}

// GPU-busy-driven 7-step quantized DRS controller (62.5%..100%).
// Hysteresis: panic drop 2 steps after 2 consecutive frames > 32.5 ms GPU busy;
//             drop 1 step after 3 consecutive frames > 27.0 ms GPU busy;
//             step up 1 step after 45 consecutive frames with ema < 21.5 ms && gpu_busy < 22.0 ms;
//             force 100% immediately on low-draw / loading / 2D menu screens (draws < 55).
void gx2_drs_update_gpu(float gpu_busy_ms, uint32_t snap_draws) {
    g_gx2.last_gpu_busy_ms = gpu_busy_ms;
    if (g_gx2.drs_override_step >= 0 && g_gx2.drs_override_step <= (int)DRS_MAX_STEP) {
        uint8_t st = (uint8_t)g_gx2.drs_override_step;
        g_gx2.drs_step_idx    = st;
        g_gx2.drs_scale_x     = s_drs_steps[st];
        g_gx2.drs_scale_y     = s_drs_steps[st];
        g_gx2.frame_drs_scale = s_drs_steps[st];
        return;
    }
    if (!g_gx2.drs_enabled || snap_draws < 55u) {
        g_gx2.drs_step_idx     = DRS_MAX_STEP;
        g_gx2.drs_panic_streak = 0u;
        g_gx2.drs_high_streak  = 0u;
        g_gx2.drs_low_streak   = 0u;
        g_gx2.drs_scale_x      = 1.0f;
        g_gx2.drs_scale_y      = 1.0f;
        g_gx2.frame_drs_scale  = 1.0f;
        return;
    }
    if (gpu_busy_ms > 200.0f) gpu_busy_ms = 200.0f;
    g_gx2.drs_ema_ms = (g_gx2.drs_ema_ms <= 0.01f) ? gpu_busy_ms : (g_gx2.drs_ema_ms * 0.80f + gpu_busy_ms * 0.20f);

    if (gpu_busy_ms > 32.5f) {
        g_gx2.drs_low_streak = 0u;
        if (g_gx2.drs_panic_streak < 250u) g_gx2.drs_panic_streak++;
        if (g_gx2.drs_high_streak  < 250u) g_gx2.drs_high_streak++;
        if (g_gx2.drs_panic_streak >= 2u) {
            g_gx2.drs_step_idx     = (g_gx2.drs_step_idx >= 2u) ? (uint8_t)(g_gx2.drs_step_idx - 2u) : 0u;
            g_gx2.drs_panic_streak = 0u;
            g_gx2.drs_high_streak  = 0u;
        } else if (g_gx2.drs_high_streak >= 3u) {
            if (g_gx2.drs_step_idx > 0u) g_gx2.drs_step_idx--;
            g_gx2.drs_high_streak = 0u;
        }
    } else if (gpu_busy_ms > 27.0f) {
        g_gx2.drs_panic_streak = 0u;
        g_gx2.drs_low_streak   = 0u;
        if (g_gx2.drs_high_streak < 250u) g_gx2.drs_high_streak++;
        if (g_gx2.drs_high_streak >= 3u) {
            if (g_gx2.drs_step_idx > 0u) g_gx2.drs_step_idx--;
            g_gx2.drs_high_streak = 0u;
        }
    } else if (g_gx2.drs_ema_ms < 21.5f && gpu_busy_ms < 22.0f) {
        g_gx2.drs_panic_streak = 0u;
        g_gx2.drs_high_streak  = 0u;
        if (g_gx2.drs_low_streak < 250u) g_gx2.drs_low_streak++;
        if (g_gx2.drs_low_streak >= 45u) {
            if (g_gx2.drs_step_idx < DRS_MAX_STEP) g_gx2.drs_step_idx++;
            g_gx2.drs_low_streak = 0u;
        }
    } else {
        g_gx2.drs_panic_streak = 0u;
        g_gx2.drs_high_streak  = 0u;
        g_gx2.drs_low_streak   = 0u;
    }
    float s = s_drs_steps[g_gx2.drs_step_idx];
    if (s < g_gx2.drs_min_scale) s = g_gx2.drs_min_scale;
    if (s > g_gx2.drs_max_scale) s = g_gx2.drs_max_scale;
    g_gx2.drs_scale_x     = s;
    g_gx2.drs_scale_y     = s;
    g_gx2.frame_drs_scale = s;
}

void gx2_drs_update(uint64_t frame_ns) {
    gx2_drs_update_gpu((float)frame_ns * 1e-6f, g_gx2.frame_draws);
}

void gx2_cas_set_sharpness(float sharpness) {
    if (sharpness < 0.0f) sharpness = 0.0f;
    if (sharpness > 1.0f) sharpness = 1.0f;
    g_gx2.cas_sharpness = sharpness;
}

// ================================================================== init & shutdown
static void *alloc_fg_or_mem2(uint32_t size, uint32_t align, bool *out_fg) {
    MEMHeapHandle fg = MEMGetBaseHeapHandle(MEM_BASE_HEAP_FG);
    if (fg) {
        void *p = MEMAllocFromFrmHeapEx(fg, size, (int)align);
        if (p) {
            if (out_fg) *out_fg = true;
            return p;
        }
    }
    if (out_fg) *out_fg = false;
    return wiiu_mem2_alloc(size, align);
}

static bool init_primary_color_buffer_mem2(GX2ColorBuffer *cb, uint32_t w, uint32_t h) {
    memset(cb, 0, sizeof *cb);
    cb->surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    cb->surface.width     = w;
    cb->surface.height    = h;
    cb->surface.depth     = 1;
    cb->surface.mipLevels = 1;
    cb->surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    cb->surface.aa        = GX2_AA_MODE1X;
    cb->surface.use       = GX2_SURFACE_USE_TEXTURE_COLOR_BUFFER_TV;
    cb->surface.tileMode  = GX2_TILE_MODE_DEFAULT;
    cb->surface.swizzle   = 0;
    cb->viewMip           = 0;
    cb->viewFirstSlice    = 0;
    cb->viewNumSlices     = 1;
    GX2CalcSurfaceSizeAndAlignment(&cb->surface);
    size_t align = cb->surface.alignment < 256u ? 256u : cb->surface.alignment;
    cb->surface.image = wiiu_mem2_alloc(cb->surface.imageSize, align);
    if (!cb->surface.image) return false;
    GX2InitColorBufferRegs(cb);
    memset(cb->surface.image, 0, cb->surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                  cb->surface.image, cb->surface.imageSize);
    return true;
}

static bool init_primary_depth_buffer_mem2(GX2DepthBuffer *db, uint32_t w, uint32_t h) {
    memset(db, 0, sizeof *db);
    db->surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    db->surface.width     = w;
    db->surface.height    = h;
    db->surface.depth     = 1;
    db->surface.mipLevels = 1;
    db->surface.format    = GX2_SURFACE_FORMAT_UNORM_R24_X8;
    db->surface.aa        = GX2_AA_MODE1X;
    db->surface.use       = GX2_SURFACE_USE_DEPTH_BUFFER;
    db->surface.tileMode  = GX2_TILE_MODE_DEFAULT;
    db->surface.swizzle   = 0;
    db->viewMip           = 0;
    db->viewFirstSlice    = 0;
    db->viewNumSlices     = 1;
    db->depthClear        = 1.0f;
    db->stencilClear      = 0;
    GX2CalcSurfaceSizeAndAlignment(&db->surface);
    db->surface.image = wiiu_mem2_alloc(db->surface.imageSize, db->surface.alignment);
    if (!db->surface.image) return false;
    GX2InitDepthBufferRegs(db);
    GX2InitDepthBufferHiZEnable(db, GX2_DISABLE);
    memset(db->surface.image, 0, db->surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_DEPTH_BUFFER,
                  db->surface.image, db->surface.imageSize);
    return true;
}

static void gx2_device_init_on_owner(void) {
    // 1. GX2 command buffer pool (1.5 MiB in MEM2, 64-byte aligned — saves 2.5 MiB vs 4 MiB default)
    const uint32_t cmd_buf_sz = 1536u * 1024u;
    g_gx2.cmd_buf_pool = (uint32_t *)wiiu_mem2_alloc(cmd_buf_sz, GX2_COMMAND_BUFFER_ALIGNMENT);
    if (!g_gx2.cmd_buf_pool) FATAL("gx2: failed to allocate 1.5 MiB GX2 command buffer pool");
    uint32_t init_attribs[] = {
        GX2_INIT_CMD_BUF_BASE,      (uint32_t)(uintptr_t)g_gx2.cmd_buf_pool,
        GX2_INIT_CMD_BUF_POOL_SIZE, cmd_buf_sz,
        GX2_INIT_ARGC,              0,
        GX2_INIT_ARGV,              0,
        GX2_INIT_END
    };
    GX2Init(init_attribs);
    GX2SetEventCallback(GX2_EVENT_TYPE_FLIP, gx2_flip_event_cb, NULL);

    // 2. Context state (256-byte aligned in MEM2)
    g_gx2.ctx = (GX2ContextState *)wiiu_mem2_alloc(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
    if (!g_gx2.ctx) FATAL("gx2: failed to allocate GX2ContextState");
    memset(g_gx2.ctx, 0, sizeof(GX2ContextState));
    GX2SetupContextStateEx(g_gx2.ctx, GX2_TRUE);
    GX2SetContextState(g_gx2.ctx);

    // 3. TV scanbuffer (720p on 720p/1080p TVs, 480p on SD/480p TVs) + DRC 854x480 scanbuffer
    GX2TVScanMode tv_scan_mode = GX2GetSystemTVScanMode();
    GX2DrcRenderMode drc_mode  = GX2GetSystemDRCMode();
    GX2TVRenderMode tv_render_mode = GX2_TV_RENDER_MODE_WIDE_720P;
    uint32_t tv_scale_w = GX2_TV_WIDTH, tv_scale_h = GX2_TV_HEIGHT;
    if (tv_scan_mode == GX2_TV_SCAN_MODE_576I || tv_scan_mode == GX2_TV_SCAN_MODE_480I ||
        tv_scan_mode == GX2_TV_SCAN_MODE_480P) {
        if (GX2GetSystemTVAspectRatio() == GX2_ASPECT_RATIO_4_3) {
            tv_render_mode = GX2_TV_RENDER_MODE_STANDARD_480P;
            tv_scale_w = 640u; tv_scale_h = 480u;
        } else {
            tv_render_mode = GX2_TV_RENDER_MODE_WIDE_480P;
            tv_scale_w = 854u; tv_scale_h = 480u;
        }
    }
    uint32_t unk = 0;
    GX2CalcTVSize(tv_render_mode, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                  GX2_BUFFERING_MODE_DOUBLE, &g_gx2.tv_scan_size, &unk);
    g_gx2.tv_scan_buf = alloc_fg_or_mem2(g_gx2.tv_scan_size, GX2_SCAN_BUFFER_ALIGNMENT, &g_gx2.tv_scan_fg);
    if (!g_gx2.tv_scan_buf) FATAL("gx2: failed to allocate TV scanbuffer (%u bytes)", g_gx2.tv_scan_size);
    memset(g_gx2.tv_scan_buf, 0, g_gx2.tv_scan_size);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, g_gx2.tv_scan_buf, g_gx2.tv_scan_size);
    GX2SetTVBuffer(g_gx2.tv_scan_buf, g_gx2.tv_scan_size, tv_render_mode,
                   GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);
    GX2SetTVScale(tv_scale_w, tv_scale_h);

    g_gx2.drc_enabled = (drc_mode != GX2_DRC_RENDER_MODE_DISABLED);
    if (g_gx2.drc_enabled) {
        GX2CalcDRCSize(drc_mode, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                       GX2_BUFFERING_MODE_DOUBLE, &g_gx2.drc_scan_size, &unk);
        g_gx2.drc_scan_buf = alloc_fg_or_mem2(g_gx2.drc_scan_size, GX2_SCAN_BUFFER_ALIGNMENT, &g_gx2.drc_scan_fg);
        if (!g_gx2.drc_scan_buf) FATAL("gx2: failed to allocate DRC scanbuffer (%u bytes)", g_gx2.drc_scan_size);
        memset(g_gx2.drc_scan_buf, 0, g_gx2.drc_scan_size);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU, g_gx2.drc_scan_buf, g_gx2.drc_scan_size);
        GX2SetDRCBuffer(g_gx2.drc_scan_buf, g_gx2.drc_scan_size, drc_mode,
                        GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);
        GX2SetDRCScale(GX2_DRC_WIDTH, GX2_DRC_HEIGHT);
    }

    // 4. Primary TV color & depth buffers in MEM2 (tv_cb is written once/frame by 1-draw CAS with
    //    0 overdraw/depth; keeping it in MEM2 reclaims 4.3 MiB of 35 GB/s MEM1 eDRAM for 3D RTs + HiZ!)
    g_gx2.tv_cb_mem1 = false;
    if (!init_primary_color_buffer_mem2(&g_gx2.tv_cb, GX2_TV_WIDTH, GX2_TV_HEIGHT)) {
        FATAL("gx2: failed to allocate TV color buffer in MEM2");
    }
    g_gx2.tv_db_mem1 = false;
    if (!init_primary_depth_buffer_mem2(&g_gx2.tv_db, GX2_TV_WIDTH, GX2_TV_HEIGHT)) {
        FATAL("gx2: failed to allocate TV depth buffer in MEM2");
    }

    // 5. Present 1-pass Luma AMD FidelityFX CAS fullscreen triangle VBO, UBO, and sampler
    static const float s_fs_tri[12] = {
        // pos.xy,    uv.xy
        -1.0f, -1.0f, 0.0f, 1.0f,
         3.0f, -1.0f, 2.0f, 1.0f,
        -1.0f,  3.0f, 0.0f, -1.0f
    };
    g_gx2.cas_vbo = wiiu_mem2_alloc(256u, GX2_VERTEX_BUFFER_ALIGNMENT);
    g_gx2.cas_ubo = wiiu_mem2_alloc(GX2_UNIFORM_BLOCK_ALIGNMENT, GX2_UNIFORM_BLOCK_ALIGNMENT);
    if (g_gx2.cas_vbo) {
        memcpy(g_gx2.cas_vbo, s_fs_tri, sizeof s_fs_tri);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, g_gx2.cas_vbo, 256u);
    }
    GX2InitSampler(&g_gx2.cas_sampler, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);
    GX2InitSamplerLOD(&g_gx2.cas_sampler, 0.0f, 0.0f, 0.0f);
    GX2InitSamplerZMFilter(&g_gx2.cas_sampler, GX2_TEX_Z_FILTER_MODE_NONE, GX2_TEX_MIP_FILTER_MODE_NONE);

    // 6. Initialize default GPU state (TV/DRC enabled AFTER first GX2SwapScanBuffers like WUT WHBGfxFinishRender!)
    GX2SetColorBuffer(&g_gx2.tv_cb, GX2_RENDER_TARGET_0);
    GX2SetDepthBuffer(&g_gx2.tv_db);
    GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetViewport(0.0f, 0.0f, (float)GX2_TV_WIDTH, (float)GX2_TV_HEIGHT, 0.0f, 1.0f);
    GX2SetScissor(0, 0, GX2_TV_WIDTH, GX2_TV_HEIGHT);
    GX2SetRasterizerClipControlHalfZ(GX2_TRUE, GX2_TRUE, GX2_TRUE);
    gx2_set_default_shader_mode();
    g_gx2.ctx_dirty      = false;
    s_low_draw_streak    = 0u;
    s_hw_swap_interval   = 1;
    s_pace_deadline_ns   = 0ull;
    s_prev_gpu_retire_ns = 0ull;
    s_trimmed_for_3d     = false;
    GX2SetSwapInterval(1u);

    g_gx2.owner_thread   = OSGetCurrentThread();
    g_gx2.owner_core     = (int)OSGetCoreId();
    g_gx2.initialized    = true;
    g_gx2.frame_start_ns = wiiu_time_ns();
    s_5s_start_ns        = g_gx2.frame_start_ns;

    // 7. Bring up subsystems on the GX2 owner thread
    gx2_textures_init();
    {
        // One-time hardware probe of gx2.rpl default SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP vs CB_COLOR_INFO.ENDIAN
        static const struct { const char *name; GX2SurfaceFormat fmt; bool is_cb; } k_probe[] = {
            { "RGBA8",  GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,       true  },
            { "R10A2",  GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2,    true  },
            { "R11G11", GX2_SURFACE_FORMAT_FLOAT_R11_G11_B10,       true  },
            { "RGBA16", GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16,   true  },
            { "R16F",   GX2_SURFACE_FORMAT_FLOAT_R16,               true  },
            { "R32F",   GX2_SURFACE_FORMAT_FLOAT_R32,               false },
            { "D24S8",  GX2_SURFACE_FORMAT_FLOAT_D24_S8,            false },
            { "R16U",   GX2_SURFACE_FORMAT_UNORM_R16,               false },
            { "U32x4",  GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32,    false },
        };
        char pbuf[256];
        size_t pos = 0;
        for (size_t i = 0; i < sizeof(k_probe) / sizeof(k_probe[0]); i++) {
            GX2Texture pt;
            memset(&pt, 0, sizeof pt);
            pt.surface.dim = GX2_SURFACE_DIM_TEXTURE_2D;
            pt.surface.width = 16; pt.surface.height = 16; pt.surface.depth = 1; pt.surface.mipLevels = 1;
            pt.surface.format = k_probe[i].fmt;
            pt.surface.aa = GX2_AA_MODE1X;
            pt.surface.use = GX2_SURFACE_USE_TEXTURE | (k_probe[i].is_cb ? GX2_SURFACE_USE_COLOR_BUFFER : 0u);
            pt.surface.tileMode = GX2_TILE_MODE_DEFAULT;
            GX2CalcSurfaceSizeAndAlignment(&pt.surface);
            pt.viewNumMips = 1; pt.viewNumSlices = 1;
            pt.compMap = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
            GX2InitTextureRegs(&pt);
            uint32_t te = (pt.regs[2] >> 12) & 3u;
            int ce = -1;
            if (k_probe[i].is_cb) {
                GX2ColorBuffer pcb;
                memset(&pcb, 0, sizeof pcb);
                pcb.surface = pt.surface;
                pcb.viewNumSlices = 1;
                GX2InitColorBufferRegs(&pcb);
                ce = (int)((pcb.regs[1] >> 6) & 3u);
            }
            if (ce >= 0) pos += (size_t)snprintf(pbuf + pos, sizeof(pbuf) - pos, " %s=%u/%d", k_probe[i].name, (unsigned)te, ce);
            else         pos += (size_t)snprintf(pbuf + pos, sizeof(pbuf) - pos, " %s=%u", k_probe[i].name, (unsigned)te);
            if (pos >= sizeof(pbuf) - 16) break;
        }
        LOG("[gx2/endian-probe] tex/cb:%s\n", pbuf);
    }
    gx2_shaders_init(g_shader_pak_path ? g_shader_pak_path : "/vol/content/wiiu_shaders.pak");
    gx2_replay_init();
    gx2_compute_init();

    LOG("[gx2] initialized on Core %d (async FIFO=%u): TV %ux%u (scan=%d mode=%d MEM1=%d FG=%d) + DRC %ux%u (mode=%d FG=%d mirror=%d), MEM1 free=%zu KiB\n",
        g_gx2.owner_core, GX2_FIFO_CAP,
        tv_scale_w, tv_scale_h, (int)tv_scan_mode, (int)tv_render_mode, g_gx2.tv_cb_mem1 ? 1 : 0, g_gx2.tv_scan_fg ? 1 : 0,
        GX2_DRC_WIDTH, GX2_DRC_HEIGHT, (int)drc_mode, g_gx2.drc_scan_fg ? 1 : 0, g_gx2.drc_mirror_tv ? 1 : 0,
        wiiu_mem1_free_bytes() >> 10);
}

static void gx2_device_shutdown_on_owner(void) {
    gx2_replay_end_active_pass();
    gx2_drain_completed();
    gx2_compute_shutdown();
    gx2_replay_shutdown();
    gx2_shaders_shutdown();
    gx2_textures_shutdown();

    GX2SetEventCallback(GX2_EVENT_TYPE_FLIP, NULL, NULL);
    GX2SetTVEnable(GX2_FALSE);
    GX2SetDRCEnable(GX2_FALSE);
    GX2Shutdown();

    gx2_rt_free(g_gx2.tv_cb.surface.image, g_gx2.tv_cb_mem1);
    gx2_rt_free(g_gx2.tv_db.surface.image, g_gx2.tv_db_mem1);
    if (g_gx2.drc_cb.surface.image) gx2_rt_free(g_gx2.drc_cb.surface.image, g_gx2.drc_cb_mem1);
    if (!g_gx2.tv_scan_fg)  wiiu_mem2_free(g_gx2.tv_scan_buf);
    if (!g_gx2.drc_scan_fg) wiiu_mem2_free(g_gx2.drc_scan_buf);
    wiiu_mem2_free(g_gx2.cas_vbo);
    wiiu_mem2_free(g_gx2.cas_ubo);
    wiiu_mem2_free(g_gx2.ctx);
    wiiu_mem2_free(g_gx2.cmd_buf_pool);
    s_cas_ubo_valid      = false;
    s_pace_deadline_ns   = 0ull;
    s_prev_gpu_retire_ns = 0ull;
    s_trimmed_for_3d     = false;
    g_gx2.initialized    = false;
}

static void gx2_device_stop_owner_for_release(void) {
    if (!g_gx2.owner_wiiu_thread) return;
    g_gx2.initialized = false;
    if (g_gx2.rpc_mtx) {
        wiiu_mutex_lock(g_gx2.rpc_mtx);
        g_gx2.rpc_shutdown = true;
        wiiu_cond_signal(g_gx2.rpc_req_cv);
        wiiu_cond_broadcast(g_gx2.rpc_done_cv);
        wiiu_mutex_unlock(g_gx2.rpc_mtx);
    }
    wiiu_thread_join(g_gx2.owner_wiiu_thread);
    g_gx2.owner_wiiu_thread = NULL;
    g_gx2.owner_thread      = NULL;
}

static uint32_t gx2_proc_release_cb(void *context) {
    (void)context;
    // Cafe OS is revoking foreground (e.g. Power button or system exit).
    // Stop and join Core 0 AcnhGx2Owner cleanly BEFORE ProcUI frees FG/MEM1 so gx2.rpl never faults!
    // Keep rpc_mtx/conds alive until main() stops guest threads and calls gx2_device_shutdown().
    LOG("[gx2] ProcUI release: stopping Core 0 GX2 owner cleanly before FG/MEM1 release...\n");
    gx2_device_stop_owner_for_release();
    wiiu_log_flush_sync();
    return 0u;
}

void gx2_device_init(void) {
    if (g_gx2.initialized) return;
    read_gfx_serial_config();
    read_gfx_submit_config();
    memset(&g_gx2, 0, sizeof g_gx2);
    memset(s_fence_ts, 0, sizeof s_fence_ts);
    s_batch_pub_seq         = 0ull;
    s_batch_pub_inited      = false;
    s_cas_ubo_valid         = false;
    g_gx2.drs_scale_x       = 1.0f;
    g_gx2.drs_scale_y       = 1.0f;
    g_gx2.drs_min_scale     = 0.625f;
    g_gx2.drs_max_scale     = 1.0f;
    g_gx2.frame_drs_scale   = 1.0f;
    g_gx2.drs_step_idx      = DRS_MAX_STEP; // Start at 100% (1024x576); step down only when GPU-bound
    g_gx2.drs_override_step = -1;
    g_gx2.drs_enabled       = true;  // 3D scene RTs only; 720p UI & 1024x576 swapchain stay 100% crisp
    g_gx2.win_drawn_drs_x   = 1.0f;
    g_gx2.win_drawn_drs_y   = 1.0f;
    g_gx2.cas_sharpness     = 0.55f;
    g_gx2.swap_interval     = 2; // ACNH 30 FPS soft-paced target over 60 Hz hardware flip
    g_gx2.drc_mirror_tv     = true;
    LOG("[nvn/swap] startup default stored=%d hardware=%d\n",
        g_gx2.swap_interval, s_hw_swap_interval);

    g_gx2.rpc_mtx     = wiiu_mutex_create();
    g_gx2.rpc_req_cv  = wiiu_cond_create();
    g_gx2.rpc_done_cv = wiiu_cond_create();

    // Spawn dedicated Core 0 GX2 owner thread (prio 10: higher than workers 16..24,
    // keeps Core 1's 2 MiB L2 cache 100% free for AcnhMain!)
    g_gx2.owner_wiiu_thread = wiiu_thread_create("AcnhGx2Owner", gx2_owner_thread_main,
                                                 NULL, 131072u, 10, WIIU_CORE_AUX);
    if (!g_gx2.owner_wiiu_thread) {
        FATAL("gx2: failed to create Core 0 AcnhGx2Owner thread");
    }
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    while (!g_gx2.rpc_init_done) {
        wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    ProcUIRegisterCallback(PROCUI_CALLBACK_RELEASE, gx2_proc_release_cb, NULL, 100u);
}

void gx2_device_shutdown(void) {
    if (!g_gx2.initialized && !g_gx2.owner_wiiu_thread && !g_gx2.rpc_mtx) return;
    gx2_device_stop_owner_for_release();
    if (g_gx2.rpc_done_cv) { wiiu_cond_destroy(g_gx2.rpc_done_cv); g_gx2.rpc_done_cv = NULL; }
    if (g_gx2.rpc_req_cv)  { wiiu_cond_destroy(g_gx2.rpc_req_cv);  g_gx2.rpc_req_cv  = NULL; }
    if (g_gx2.rpc_mtx)     { wiiu_mutex_destroy(g_gx2.rpc_mtx);    g_gx2.rpc_mtx     = NULL; }
    s_batch_pub_seq    = 0ull;
    s_batch_pub_inited = false;
    memset(&g_gx2, 0, sizeof g_gx2);
}

void backend_init(void)     { gx2_device_init(); }
void backend_shutdown(void) { gx2_device_shutdown(); }

// ================================================================== Present + Luma CAS + DRC Mirror
void gx2_present(NvnTexture *tex, const int crop[4]) {
    if (!g_gx2.initialized) return;
    uint64_t t_pres_start = wiiu_time_ns();

    // Close any active NVN render pass and drain queued surface copies outside pass
    gx2_replay_end_active_pass();
    gx2_tex_flush_pending_uploads();

    Gx2TexBackend *src = tex ? gx2_tex_get_or_create(tex, false) : NULL;
    Gx2ShaderProg *cas = gx2_shader_get_cas();

    if (src && src->tex.surface.image) {
        // Ensure source color buffer writes are visible to texture fetch / copy engine
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                      src->tex.surface.image, src->tex.surface.imageSize);
        src->cb_inval_dirty     = false;
        src->cb_inval_mip_dirty = false;

        if (cas && cas->vs && cas->ps && g_gx2.cas_vbo && g_gx2.cas_ubo) {
            // 1-pass Luma AMD FidelityFX CAS upscale/sharpen into TV 720p color buffer
            float ubo_data[8];
            float sw = (float)(src->width  ? src->width  : GX2_TV_WIDTH);
            float sh = (float)(src->height ? src->height : GX2_TV_HEIGHT);
            ubo_data[0] = 1.0f / sw;            // _MainTex_TexelSize.x
            ubo_data[1] = 1.0f / sh;            // _MainTex_TexelSize.y
            ubo_data[2] = sw;                   // _MainTex_TexelSize.z
            ubo_data[3] = sh;                   // _MainTex_TexelSize.w
            float crop_sx = 1.0f, crop_sy = 1.0f;
            if (crop && crop[2] > 0 && crop[3] > 0 && src->width && src->height) {
                crop_sx = (float)crop[2] / sw;
                crop_sy = (float)crop[3] / sh;
                if (crop_sx > 1.0f) crop_sx = 1.0f;
                if (crop_sy > 1.0f) crop_sy = 1.0f;
            }
            // Dynamic CAS sharpness: scales smoothly from 0.55 (100%) up to 0.78 (<= 75% DRS)
            float base_sharp = g_gx2.cas_sharpness;
            float hi_sharp   = (base_sharp > 0.78f) ? base_sharp : 0.78f;
            float t_sharp    = (1.0f - g_gx2.frame_drs_scale) * 4.0f; // 0.0 at 100%, 1.0 at <= 75%
            if (t_sharp < 0.0f) t_sharp = 0.0f;
            if (t_sharp > 1.0f) t_sharp = 1.0f;
            float dyn_sharp  = base_sharp + t_sharp * (hi_sharp - base_sharp);
            if (dyn_sharp > 1.0f) dyn_sharp = 1.0f;
            ubo_data[4] = dyn_sharp;                    // _CasParams.x (_CasSharpness)
            // Couple CAS UV strictly to the DRS scale actually used when drawing into the swapchain RT
            ubo_data[5] = g_gx2.win_drawn_drs_x * crop_sx;
            ubo_data[6] = g_gx2.win_drawn_drs_y * crop_sy;
            ubo_data[7] = 0.0f;
            // Skip cas_ubo write + flush when params are identical to previous frame
            if (!s_cas_ubo_valid || memcmp(ubo_data, s_last_cas_ubo, sizeof ubo_data) != 0) {
                // Latte R600 uniform blocks (GX2Set*UniformBlock) are read in Little-Endian byte order!
                uint8_t *dst_ubo = (uint8_t *)g_gx2.cas_ubo;
                for (int i = 0; i < 8; i++) {
                    uint32_t bits;
                    memcpy(&bits, &ubo_data[i], 4);
                    le_st32(dst_ubo + i * 4, bits);
                }
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK,
                              g_gx2.cas_ubo, GX2_UNIFORM_BLOCK_ALIGNMENT);
                memcpy(s_last_cas_ubo, ubo_data, sizeof ubo_data);
                s_cas_ubo_valid = true;
            }

            // Always restore GX2ContextState + UNIFORM_BLOCK + HalfZ before CAS present on real HW
            gx2_restore_context_state();
            GX2SetColorBuffer(&g_gx2.tv_cb, GX2_RENDER_TARGET_0);
            GX2SetDepthBuffer(&g_gx2.tv_db);
            GX2SetViewport(0.0f, 0.0f, (float)GX2_TV_WIDTH, (float)GX2_TV_HEIGHT, 0.0f, 1.0f);
            GX2SetScissor(0, 0, GX2_TV_WIDTH, GX2_TV_HEIGHT);
            GX2SetDepthOnlyControl(GX2_DISABLE, GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS);
            GX2SetPolygonControl(GX2_FRONT_FACE_CCW, GX2_DISABLE, GX2_DISABLE, GX2_DISABLE,
                                 GX2_POLYGON_MODE_TRIANGLE, GX2_POLYGON_MODE_TRIANGLE,
                                 GX2_DISABLE, GX2_DISABLE, GX2_DISABLE);
            GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
            GX2SetAlphaToMask(GX2_DISABLE, GX2_ALPHA_TO_MASK_MODE_NON_DITHERED);
            GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, GX2_DISABLE, GX2_ENABLE);
            GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0,
                                     (GX2ChannelMask)0, (GX2ChannelMask)0);
            GX2SetFetchShader(gx2_fetch_shader_get_fs_tri());
            GX2SetVertexShader(cas->vs);
            GX2SetPixelShader(cas->ps);
            GX2SetAttribBuffer(0, 12u * sizeof(float), 4u * sizeof(float), g_gx2.cas_vbo);
            GX2SetPixelUniformBlock(0, GX2_UNIFORM_BLOCK_ALIGNMENT, g_gx2.cas_ubo);
            // Sample SRGB swapchain via raw UNORM view so CAS runs on display-referred sRGB bytes
            // and writes directly into UNORM tv_cb without linearizing without re-encoding.
            GX2Texture src_raw = src->tex;
            if (src_raw.surface.format == GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8) {
                src_raw.surface.format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
                GX2InitTextureRegs(&src_raw);
                GX2SetPixelTexture(&src_raw, 0);
            } else {
                GX2SetPixelTexture(&src->tex, 0);
            }
            GX2SetPixelSampler(&g_gx2.cas_sampler, 0);
            GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLES, 3, 0, 1);
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          g_gx2.tv_cb.surface.image, g_gx2.tv_cb.surface.imageSize);
            gx2_replay_invalidate_state_cache();
        } else if (src->width == GX2_TV_WIDTH && src->height == GX2_TV_HEIGHT &&
                   src->gx2_fmt == g_gx2.tv_cb.surface.format) {
            // Fast direct surface copy when CAS shader is not present in wiiu_shaders.pak
            GX2CopySurface(&src->tex.surface, 0, 0, &g_gx2.tv_cb.surface, 0, 0);
            g_gx2.ctx_dirty = true;
            gx2_replay_invalidate_state_cache();
        } else if (src->has_cb) {
            // Fallback direct scanout from source color buffer
            GX2CopyColorBufferToScanBuffer(&src->cb, GX2_SCAN_TARGET_TV);
            if (g_gx2.drc_enabled) {
                GX2CopyColorBufferToScanBuffer(&src->cb, GX2_SCAN_TARGET_DRC);
            }
            g_gx2.ctx_dirty = true;
            gx2_replay_invalidate_state_cache();
            goto do_swap;
        }
    }

    // Hardware TV + DRC scanout (DRC mirrors TV via Latte's built-in scanout downscaler)
    GX2CopyColorBufferToScanBuffer(&g_gx2.tv_cb, GX2_SCAN_TARGET_TV);
    if (g_gx2.drc_enabled) {
        GX2CopyColorBufferToScanBuffer(&g_gx2.tv_cb, GX2_SCAN_TARGET_DRC);
    }
    // GX2CopyColorBufferToScanBuffer can clobber GX2ContextState on real hardware: force restore next frame!
    g_gx2.ctx_dirty = true;
    gx2_replay_invalidate_state_cache();

do_swap: {
    // Respect the requested window cadence on every scene, including low-draw
    // UI/loading animation. Draw count remains a cache/profiling classification.
    uint32_t snap_draws       = g_gx2.frame_draws;
    acnh_render_trace_frame(snap_draws);
    uint32_t snap_passes      = g_gx2.frame_passes;
    uint32_t snap_win_draws   = g_gx2.frame_win_draws;
    uint32_t snap_clears      = g_gx2.frame_clears;
    uint32_t snap_tex_uploads = g_gx2.frame_tex_uploads;
    uint32_t snap_drains      = g_gx2.frame_drains;
    uint64_t snap_replay_ns     = g_gx2.cur_frame_replay_ns;
    uint64_t snap_first_kick_ns = g_gx2.t_first_gpu_kick_ns;
    float    snap_drs_x         = g_gx2.frame_drs_scale;
    uint32_t snap_src_w         = src ? (uint32_t)src->width  : 0u;
    uint32_t snap_src_h         = src ? (uint32_t)src->height : 0u;

    bool is_loading_mode = false;
    if (snap_draws < 60u) {
        if (s_low_draw_streak < 1000u) s_low_draw_streak++;
        if (s_low_draw_streak >= 4u) {
            is_loading_mode = true;
        }
    } else {
        s_low_draw_streak = 0u;
        is_loading_mode   = false;
    }
    // Evict save-file read cache once on 2D->3D transition, or every 60 frames if MEM2 < 48 MiB
    // (never call wiiu_mem2_free_bytes() / mallinfo() on every 3D frame).
    extern void fs_wiiu_trim_save_cache(void) __attribute__((weak));
    if (is_loading_mode) {
        s_trimmed_for_3d = false;
    }
    if (fs_wiiu_trim_save_cache) {
        if (snap_draws >= 60u && !s_trimmed_for_3d) {
            fs_wiiu_trim_save_cache();
            s_trimmed_for_3d = true;
        } else if ((g_gx2.frame_count % 60u) == 0u &&
                   wiiu_mem2_free_bytes() < 48u * 1024u * 1024u) {
            fs_wiiu_trim_save_cache();
        }
    }

    // Kick Frame N's GPU work immediately, capture its exact submit timestamp BEFORE Frame N+1
    // jobs execute, and rotate the 3-slot UBO ring + reap deferred frees.
    GX2Flush();
    OSTime   frame_submit_ts  = GX2GetLastSubmittedTimeStamp();
    uint64_t t_pre_vsync      = wiiu_time_ns();

    g_gx2.flip_wait_ns = 0ull;
    gx2_replay_flip_ubo_ring();
    uint64_t snap_flip_wait_ns = g_gx2.flip_wait_ns;
    gx2_tex_reap_deferred();
    gx2_tex_trim_mem2_budget();
    if ((g_gx2.frame_count % 10u) == 0u ||
        ((g_gx2.frame_count & 3u) == 0u && wiiu_mem2_free_bytes() < 175u * 1024u * 1024u)) {
        nvn_cmdbuf_trim_overflow(backend_batch_done_seq(), g_gx2.frame_count);
    }
    uint64_t t_after_flip = wiiu_time_ns();

    g_gx2.frame_count++;
    uint64_t snap_frame_num   = g_gx2.frame_count;
    g_gx2.last_frame_draws    = snap_draws;
    g_gx2.cur_frame_replay_ns = 0ull;
    g_gx2.t_first_gpu_kick_ns = 0ull;
    g_gx2.frame_draws         = 0u;
    g_gx2.frame_passes        = 0u;
    g_gx2.frame_clears        = 0u;
    g_gx2.frame_win_draws     = 0u;
    g_gx2.frame_tex_uploads   = 0u;
    g_gx2.frame_ubo_wraps     = 0u;
    g_gx2.frame_drains        = 0u;
    g_gx2.frame_flushes       = 0u;
    g_gx2.frame_sync_waits    = 0u;
    g_gx2.win_drawn_drs_x     = 1.0f;
    g_gx2.win_drawn_drs_y     = 1.0f;

    uint64_t t_gpu_retire = (GX2GetRetiredTimeStamp() >= frame_submit_ts) ? t_after_flip : 0ull;

    // Interval2/3/4 requests30/20/15fps over60Hz hardware flips. Preserve a
    //12ms lead so presentation lands on the target VSync without a hard divisor
    // dropping a slightly slow30fps frame directly to15fps.
    if (g_gx2.swap_interval >= 2) {
        s_pace_deadline_ns = pace_next_deadline_ns(g_gx2.swap_interval,
            s_pace_deadline_ns, g_gx2.frame_start_ns, wiiu_time_ns());
        while (!g_gx2.rpc_shutdown) {
            if (!t_gpu_retire && GX2GetRetiredTimeStamp() >= frame_submit_ts) {
                t_gpu_retire = wiiu_time_ns();
            }
            uint64_t now_p = wiiu_time_ns();
            uint64_t rem = pace_sleep_remaining_ns(s_pace_deadline_ns, now_p);
            if (rem == 0ull) break;
            if (!t_gpu_retire && rem > 1000000ull) {
                rem = 1000000ull; // 1 ms poll granularity only until Frame N retires on GPU
            }
            wiiu_sleep_ns(rem);
        }
    } else {
        s_pace_deadline_ns = 0ull;
    }

    uint32_t sc_before = 0u, fc_before = 0u;
    OSTime   lf_before = 0,  lv_before = 0;
    GX2GetSwapStatus(&sc_before, &fc_before, &lf_before, &lv_before);

    GX2SwapScanBuffers();
    GX2Flush();
    // Exact WUT WHBGfxFinishRender() sequence: enable TV & DRC AFTER GX2SwapScanBuffers()+GX2Flush()
    GX2SetTVEnable(GX2_TRUE);
    if (g_gx2.drc_enabled) {
        GX2SetDRCEnable(GX2_TRUE);
    }

    // Event-driven flip wait via GX2SetEventCallback(GX2_EVENT_TYPE_FLIP) + bounded fallback timeout.
    if (s_hw_swap_interval > 0) {
        uint32_t sc_now = 0u, fc_now = 0u;
        OSTime   lf_now = 0,  lv_now = 0;
        GX2GetSwapStatus(&sc_now, &fc_now, &lf_now, &lv_now);
        uint32_t sc_target = (sc_now != sc_before) ? sc_now : (sc_before + 1u);
        bool wait_by_flip  = ((int32_t)(sc_target - fc_now) >= 1);
        bool wait_by_vsync = (!wait_by_flip && fc_now == fc_before &&
                              lf_now == lf_before && lv_now == lv_before);

        if (wait_by_flip || wait_by_vsync) {
            const uint64_t t_swap_start = wiiu_time_ns();
            const uint64_t max_wait_ns  = wait_by_flip ? 80000000ull : 40000000ull;
            while (!g_gx2.rpc_shutdown) {
                // Always check GPU retirement and flip completion BEFORE draining Frame N+1 work
                if (!t_gpu_retire && GX2GetRetiredTimeStamp() >= frame_submit_ts) {
                    t_gpu_retire = wiiu_time_ns();
                }
                uint32_t flip_snap = __atomic_load_n(&s_flip_cb_count, __ATOMIC_ACQUIRE);
                GX2GetSwapStatus(&sc_now, &fc_now, &lf_now, &lv_now);
                if (wait_by_flip  && (int32_t)(fc_now - sc_target) >= 0) break;
                if (wait_by_vsync && (lv_now != lv_before || lf_now != lf_before)) break;

                uint64_t now_w   = wiiu_time_ns();
                uint64_t elapsed = (now_w > t_swap_start) ? (now_w - t_swap_start) : 0ull;
                if (elapsed >= max_wait_ns) {
                    // Only wait for VSync on timeout if the flip genuinely has not completed yet
                    GX2GetSwapStatus(&sc_now, &fc_now, &lf_now, &lv_now);
                    bool still_pending =
                        (wait_by_flip  && (int32_t)(fc_now - sc_target) < 0) ||
                        (wait_by_vsync && lv_now == lv_before && lf_now == lf_before);
                    if (still_pending) {
                        GX2WaitForVsync();
                    }
                    break;
                }

                // Overlap AT MOST 1 non-present job per check, and stop draining once flip is imminent (>=12 ms)
                bool can_drain = (elapsed < 12000000ull);
                if (can_drain && gx2_owner_drain_one_non_present_now()) {
                    continue;
                }

                uint64_t rem     = max_wait_ns - elapsed;
                // Cap wait_to to 2 ms while GPU has not retired yet so gpu_busy_ms is accurate
                uint64_t cap_ns  = !t_gpu_retire ? 2000000ull
                                 : (can_drain ? 16000000ull : 4000000ull);
                uint64_t wait_to = (rem < cap_ns) ? rem : cap_ns;
                wiiu_mutex_lock(g_gx2.rpc_mtx);
                bool fifo_has_work = can_drain &&
                    (g_gx2.fifo_head != g_gx2.fifo_tail) &&
                    (s_fifo[g_gx2.fifo_head & (GX2_FIFO_CAP - 1u)].kind != GX2_JOB_PRESENT);
                if (!g_gx2.rpc_shutdown &&
                    __atomic_load_n(&s_flip_cb_count, __ATOMIC_ACQUIRE) == flip_snap &&
                    !fifo_has_work) {
                    __atomic_store_n(&g_gx2.owner_sleeping, 1u, __ATOMIC_RELEASE);
                    wiiu_cond_timedwait_ns(g_gx2.rpc_req_cv, g_gx2.rpc_mtx, wait_to);
                    __atomic_store_n(&g_gx2.owner_sleeping, 0u, __ATOMIC_RELEASE);
                }
                wiiu_mutex_unlock(g_gx2.rpc_mtx);
            }
        }
    }
    vi_notify_vsync();
    uint64_t t_post_vsync = wiiu_time_ns();
    if (!t_gpu_retire && GX2GetRetiredTimeStamp() >= frame_submit_ts) {
        t_gpu_retire = t_post_vsync;
    }
    // Phase-lock the requested cadence to real VSync when on schedule (prevents59.94Hz drift)
    if (s_pace_deadline_ns != 0ull) {
        uint64_t diff = (t_post_vsync > s_pace_deadline_ns)
                      ? (t_post_vsync - s_pace_deadline_ns)
                      : (s_pace_deadline_ns - t_post_vsync);
        if (diff <= 5000000ull) {
            s_pace_deadline_ns = t_post_vsync;
        }
    }

    uint64_t gx2_sub = (uint64_t)GX2GetLastSubmittedTimeStamp();
    uint64_t gx2_ret = (uint64_t)GX2GetRetiredTimeStamp();
    int64_t  gx2_lag = (int64_t)gx2_sub - (int64_t)gx2_ret;

    uint64_t now = t_post_vsync;
    float frame_ms = 0.0f;
    if (g_gx2.frame_start_ns && now > g_gx2.frame_start_ns) {
        uint64_t dt_ns       = now - g_gx2.frame_start_ns;
        uint64_t work_ns     = (t_pre_vsync > g_gx2.frame_start_ns) ? (t_pre_vsync - g_gx2.frame_start_ns) : 0ull;
        uint64_t flip_ns     = (t_after_flip > t_pre_vsync) ? (t_after_flip - t_pre_vsync) : 0ull;
        uint64_t wait_ns     = (t_post_vsync > t_after_flip) ? (t_post_vsync - t_after_flip) : 0ull;
        uint64_t pres_ns     = (t_pre_vsync > t_pres_start) ? (t_pre_vsync - t_pres_start) : 0ull;
        uint64_t rep_ns      = snap_replay_ns;
        uint64_t cpu_ns      = g_gx2.last_cpu_frame_ns;
        uint64_t cpu_wait_ns = g_gx2.last_cpu_wait_ns;
        if (cpu_ns == 0ull && t_pres_start > g_gx2.frame_start_ns) {
            cpu_ns = t_pres_start - g_gx2.frame_start_ns;
        }
        frame_ms = (float)dt_ns * 1e-6f;

        // True GPU active span: measure cleanly from t_first_gpu_kick_ns -> t_gpu_retire
        // (excluding post-retirement soft-pace sleep and Frame N-1 overlap), without double-counting
        // replay+present+tail or adding fake gx2_lag * 8.0 ms during unlocked SwapInterval=0 loading.
        uint64_t t_gpu_start = snap_first_kick_ns ? snap_first_kick_ns : t_pres_start;
        if (s_prev_gpu_retire_ns > t_gpu_start && s_prev_gpu_retire_ns < t_after_flip) {
            t_gpu_start = s_prev_gpu_retire_ns;
        }
        uint64_t gpu_active_ns = 0ull;
        if (t_gpu_retire > 0ull) {
            gpu_active_ns = (t_gpu_retire > t_gpu_start) ? (t_gpu_retire - t_gpu_start) : 0ull;
        } else if (s_hw_swap_interval == 0) {
            // Unlocked 2D loading (100+ FPS pipelined): never add fake gx2_lag * 8.0 ms
            gpu_active_ns = snap_replay_ns + pres_ns + snap_flip_wait_ns;
        } else {
            gpu_active_ns = (t_post_vsync > t_gpu_start)
                          ? (t_post_vsync - t_gpu_start)
                          : (snap_replay_ns + pres_ns + snap_flip_wait_ns);
        }
        float gpu_busy_ms = (float)gpu_active_ns * 1e-6f;
        if (!t_gpu_retire && s_hw_swap_interval > 0 && gx2_lag > 0) {
            // If GPU still hasn't retired by post-vsync in 3D VSync mode, add bounded lag penalty
            float lag_ms = (gx2_lag > 1000ll) ? ((float)gx2_lag / 62156.25f) : ((float)gx2_lag * 4.0f);
            if (lag_ms > 33.3f) lag_ms = 33.3f;
            if (lag_ms > 0.0f) gpu_busy_ms += lag_ms;
        }
        if (gpu_busy_ms > 100.0f) gpu_busy_ms = 100.0f;
        uint64_t gpu_busy_ns = (uint64_t)(gpu_busy_ms * 1e6f);

        gx2_drs_update_gpu(gpu_busy_ms, snap_draws);
        uint64_t bottleneck_ns = cpu_ns;
        if (rep_ns > bottleneck_ns)      bottleneck_ns = rep_ns;
        if (gpu_busy_ns > bottleneck_ns) bottleneck_ns = gpu_busy_ns;
        acnh_perf_on_frame_end(snap_frame_num, snap_draws, bottleneck_ns);
        if (g_gx2.win_stat_frames == 0u) {
            g_gx2.win_stat_start_ns   = g_gx2.frame_start_ns;
            g_gx2.win_stat_min_ms     = frame_ms;
            g_gx2.win_stat_max_ms     = frame_ms;
            g_gx2.win_work_ns_sum     = 0ull;
            g_gx2.win_wait_ns_sum     = 0ull;
            g_gx2.win_cpu_ns_sum      = 0ull;
            g_gx2.win_cpu_wait_ns_sum = 0ull;
            g_gx2.win_replay_ns_sum   = 0ull;
            g_gx2.win_present_ns_sum  = 0ull;
            g_gx2.win_flip_ns_sum     = 0ull;
            g_gx2.win_gpu_ns_sum      = 0ull;
        } else {
            if (frame_ms < g_gx2.win_stat_min_ms) g_gx2.win_stat_min_ms = frame_ms;
            if (frame_ms > g_gx2.win_stat_max_ms) g_gx2.win_stat_max_ms = frame_ms;
        }
        g_gx2.win_work_ns_sum     += work_ns;
        g_gx2.win_wait_ns_sum     += wait_ns;
        g_gx2.win_cpu_ns_sum      += cpu_ns;
        g_gx2.win_cpu_wait_ns_sum += cpu_wait_ns;
        g_gx2.win_replay_ns_sum   += rep_ns;
        g_gx2.win_present_ns_sum  += pres_ns;
        g_gx2.win_flip_ns_sum     += flip_ns;
        g_gx2.win_gpu_ns_sum      += gpu_busy_ns;
        g_gx2.win_stat_frames++;

        // Accumulate 5-second rolling telemetry window
        if (s_5s_start_ns == 0ull) s_5s_start_ns = g_gx2.frame_start_ns;
        s_5s_frames++;
        s_5s_draws_sum  += snap_draws;
        s_5s_passes_sum += snap_passes;
        s_5s_cpu_work_ns += cpu_ns;
        s_5s_cpu_wait_ns += cpu_wait_ns;
        s_5s_rep_ns      += rep_ns;
        s_5s_gpu_ns      += gpu_busy_ns;
    }
    g_gx2.frame_start_ns = now;
    if (t_gpu_retire > 0ull) {
        s_prev_gpu_retire_ns = t_gpu_retire;
    }

    // Emit clean 5-second 5-phase summary line for tools/wiiu_perf_model.py
    if (s_5s_frames > 0u && s_5s_start_ns && now > s_5s_start_ns &&
        (now - s_5s_start_ns) >= 5000000000ull) {
        float sec5   = (float)(now - s_5s_start_ns) * 1e-9f;
        float inv_f  = 1.0f / (float)s_5s_frames;
        float inv_ms = 1e-6f * inv_f;
        unsigned drs_pct5 = (unsigned)(snap_drs_x * 100.0f + 0.5f);
        LOG("[ACNH/5S] f=%u fps=%.1f draws=%.0f passes=%.0f cpu_work_ms=%.2f cpu_wait_ms=%.2f "
            "rep_ms=%.2f gpu_ms=%.2f drs=%u%% mem1_free=%zuK mem2_free=%zuM\n",
            (unsigned)snap_frame_num,
            (float)s_5s_frames / sec5,
            (float)s_5s_draws_sum * inv_f,
            (float)s_5s_passes_sum * inv_f,
            (float)s_5s_cpu_work_ns * inv_ms,
            (float)s_5s_cpu_wait_ns * inv_ms,
            (float)s_5s_rep_ns * inv_ms,
            (float)s_5s_gpu_ns * inv_ms,
            drs_pct5,
            wiiu_mem1_free_bytes() >> 10,
            wiiu_mem2_free_bytes() >> 20);
        acnh_perf_log_stats();
        s_5s_start_ns    = now;
        s_5s_frames      = 0u;
        s_5s_draws_sum   = 0ull;
        s_5s_passes_sum  = 0ull;
        s_5s_cpu_work_ns = 0ull;
        s_5s_cpu_wait_ns = 0ull;
        s_5s_rep_ns      = 0ull;
        s_5s_gpu_ns      = 0ull;
    }

    extern void fs_get_rom_stats(uint32_t *out_reads, uint32_t *out_lz4_misses);
    uint32_t rom_reads = 0, lz4_misses = 0;
    fs_get_rom_stats(&rom_reads, &lz4_misses);
    wiiu_log_set_perf_counters(g_gx2.total_drains, g_gx2.total_flushes, rom_reads, lz4_misses);
    wiiu_log_set_gpu_diag(snap_frame_num, snap_draws, g_gx2.in_render_pass ? 1u : 0u,
                          g_gx2.last_vs_hash, g_gx2.last_fs_hash,
                          gx2_sub, gx2_ret,
                          g_gx2.mem2_rt_fallbacks, g_gx2.total_shader_misses);

    if (snap_frame_num == 1 || snap_frame_num == 5 || snap_frame_num == 10 ||
        snap_frame_num == 30 || (snap_frame_num % 60u) == 0u ||
        snap_frame_num == 150 || snap_frame_num == 220) {
        float win_sec = (g_gx2.win_stat_start_ns && now > g_gx2.win_stat_start_ns)
                      ? (float)(now - g_gx2.win_stat_start_ns) * 1e-9f : 0.0f;
        float avg_fps = (win_sec > 0.001f && g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_stat_frames / win_sec) : 0.0f;
        float avg_ms  = (g_gx2.win_stat_frames > 0u && win_sec > 0.0f)
                      ? ((win_sec * 1000.0f) / (float)g_gx2.win_stat_frames) : frame_ms;
        float work_ms = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_work_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float wait_ms = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_wait_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float cpu_ms  = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_cpu_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float rep_ms  = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_replay_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float pres_ms = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_present_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float flip_ms = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_flip_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float gpu_ms  = (g_gx2.win_stat_frames > 0u)
                      ? ((float)g_gx2.win_gpu_ns_sum * 1e-6f / (float)g_gx2.win_stat_frames) : 0.0f;
        float budget_ms = (float)pace_frame_period_ns(g_gx2.swap_interval) * 1e-6f;
        unsigned load_pct = (unsigned)((work_ms / budget_ms) * 100.0f + 0.5f);
        unsigned drs_pct  = (unsigned)(snap_drs_x * 100.0f + 0.5f);
        LOG("[ACNH] GX2 f=%u | fps=%.1f (avg=%.1f min=%.1f max=%.1f | cpu=%.1f rep=%.1f pres=%.1f gpu=%.1f wait=%.1f flip=%.1f ld=%u%%) "
            "d=%u(%u) p=%u clr=%u up=%u drn=%u | %ux%u drs=%u%% lag=%lld | M2=%zuM M1=%zuK fb=%u(g=%u)\n",
            (unsigned)snap_frame_num,
            avg_fps, avg_ms, g_gx2.win_stat_min_ms, g_gx2.win_stat_max_ms,
            cpu_ms, rep_ms, pres_ms, gpu_ms, wait_ms, flip_ms, load_pct,
            (unsigned)snap_draws, (unsigned)snap_win_draws, (unsigned)snap_passes, (unsigned)snap_clears,
            (unsigned)snap_tex_uploads, (unsigned)snap_drains,
            (unsigned)snap_src_w, (unsigned)snap_src_h,
            drs_pct,
            (long long)gx2_lag,
            wiiu_mem2_free_bytes() >> 20,
            wiiu_mem1_free_bytes() >> 10,
            (unsigned)g_gx2.mem2_rt_fallbacks,
            (unsigned)g_gx2.mem2_rt_gated);
        if (snap_frame_num <= 60u || (snap_frame_num % 120u) == 0u) {
            wiiu_log_flush();
        }
        kernel_prof_on_frame(snap_frame_num);
        g_gx2.win_stat_frames     = 0u;
        g_gx2.win_stat_start_ns   = now;
        g_gx2.win_stat_min_ms     = 0.0f;
        g_gx2.win_stat_max_ms     = 0.0f;
        g_gx2.win_work_ns_sum     = 0ull;
        g_gx2.win_wait_ns_sum     = 0ull;
        g_gx2.win_gpu_ns_sum      = 0ull;
        g_gx2.win_cpu_wait_ns_sum = 0ull;
    }
}
}

static void serial_present_drain_on_owner(void *arg) {
    // gx2_exec_on_owner executes directly when called by the owner, so this is
    // safe in both backend_present paths and never queues a wait on itself.
    GX2Flush();
    sync_on_owner(arg);
    // GX2DrawDone's Cemu return type differs from WUT. Enforce retirement using
    // the timestamp even when that call returned before the GPU finished.
    OSTime ts = GX2GetLastSubmittedTimeStamp();
    if (ts > 0 && GX2GetRetiredTimeStamp() < ts) GX2WaitTimeStamp(ts);
}

static void serial_present_wait(void) {
    if (s_gfx_serial_present) gx2_exec_on_owner(serial_present_drain_on_owner, NULL);
}

void backend_present(NvnTexture *tex, const int crop[4]) {
    if (!g_gx2.initialized) return;
    if (!g_gx2.owner_thread || OSGetCurrentThread() == g_gx2.owner_thread) {
        gx2_present(tex, crop);
        serial_present_wait();
        return;
    }

    uint64_t t_now    = wiiu_time_ns();
    uint64_t tw_pres0 = t_now;
    wiiu_mutex_lock(g_gx2.rpc_mtx);
    uint64_t w_rpc = g_gx2.cpu_rpc_wait_ns;
    g_gx2.cpu_rpc_wait_ns = 0ull;
    if (g_gx2.cpu_frame_start_ns && t_now > g_gx2.cpu_frame_start_ns) {
        uint64_t elapsed = t_now - g_gx2.cpu_frame_start_ns;
        g_gx2.last_cpu_frame_ns = (elapsed > w_rpc) ? (elapsed - w_rpc) : 0ull;
        g_gx2.last_cpu_wait_ns  = w_rpc;
    }
    if (g_gx2.in_flight_presents >= 1u ||
        (g_gx2.fifo_tail - __atomic_load_n(&g_gx2.fifo_head, __ATOMIC_ACQUIRE)) >= GX2_FIFO_CAP) {
        g_gx2.fifo_waiters++;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        gx2_atomic_add_u32(&g_gx2_in_rpc, 1);
        while ((g_gx2.in_flight_presents >= 1u ||
                (g_gx2.fifo_tail - __atomic_load_n(&g_gx2.fifo_head, __ATOMIC_ACQUIRE)) >= GX2_FIFO_CAP) &&
               !g_gx2.rpc_shutdown) {
            wiiu_cond_wait(g_gx2.rpc_done_cv, g_gx2.rpc_mtx);
        }
        gx2_atomic_add_u32(&g_gx2_in_rpc, -1);
        g_gx2.fifo_waiters--;
    }
    if (!g_gx2.rpc_shutdown) {
        Gx2FifoJob *slot = &s_fifo[g_gx2.fifo_tail & (GX2_FIFO_CAP - 1u)];
        slot->kind               = GX2_JOB_PRESENT;
        slot->u.present.tex      = tex;
        slot->u.present.has_crop = (crop != NULL);
        if (crop) memcpy(slot->u.present.crop, crop, sizeof slot->u.present.crop);
        g_gx2.in_flight_presents++;
        fifo_publish_tail_locked();
    }
    wiiu_mutex_unlock(g_gx2.rpc_mtx);
    serial_present_wait();
    uint64_t t_after_pres = wiiu_time_ns();
    g_gx2.last_cpu_wait_ns  += (t_after_pres > tw_pres0) ? (t_after_pres - tw_pres0) : 0ull;
    g_gx2.cpu_frame_start_ns = t_after_pres;
}
