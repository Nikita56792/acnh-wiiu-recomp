// Wave W.6 TSan / ASan / UBSan Multi-Threaded Concurrency Verification for
// runtime/hle/game_hot_hle_t22_render_smp.c:
//   1. Win #2A + Win #4: done_cv Dekker sleep/wake stress (fast spin + delayed sleep
//      wake + preempted AudRen spin threshold + clean signal_stop/shutdown wake) and
//      untimed wiiu_cond_wait helper idle sleep + clean exit.
//   2. Win #2B + Win #2C: g_audren_active=1 fallback to sw_core=1 (Core 0) across all
//      4 helper claimers (t22_claim_idle_helpers, t22_claim_coarse_helpers,
//      t22_try_claim_md_helpers, t22_try_claim_second_md_helper), Real Wii U dual-busy
//      skip, AND real multi-threaded ActiveList chunked work-stealing on sw_core=1.
//   3. Win #3: Stage-9 Middle (eui::Draw) 0x3u core mask on Real Wii U when !gx2_busy
//      (0x1u when gx2_busy != 0) + w1 ring ordering [Middle -> Stage 11 -> Small -> cb8].
#define _POSIX_C_SOURCE 200809L
#define T22_HAS_STRONG_WIIU_COND_WAIT 1
#define T22_HAS_STRONG_WIIU_MUTEX_TRYLOCK 1
#define ACNH_PERF_HOOKS_TEST 1

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"
#include "kernel.h"
#include "rt.h"
#include "wiiu_platform.h"

// ============================================================================
// POSIX wiiu_platform & minimal runtime shims for single-TU sanitizer harness
// ============================================================================
void wiiu_log(const char *fmt, ...) { (void)fmt; }

uint8_t *g_guest_base       = NULL;
uint8_t *g_guest_arena      = NULL;
size_t   g_guest_arena_size = 0;

volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_audren_active = 0u;

static volatile uint32_t s_mock_jq_push_override = 0u;
static volatile uint32_t s_last_push_jq_mask     = 0u;

void t12_set_jq_push_mask_override(uint32_t mask) {
    __atomic_store_n(&s_mock_jq_push_override, mask, __ATOMIC_RELEASE);
}
void hle_game_02a26100(Cpu *c)                    { (void)c; }
void hle_game_029b6c90(Cpu *c)                    { (void)c; }
void hle_game_029b6e40(Cpu *c)                    { (void)c; }
void hle_override(uint64_t pc, GuestFn fn, const char *name) {
    (void)pc; (void)fn; (void)name;
}

struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };
struct WiiuThread {
    pthread_t    pt;
    WiiuThreadFn fn;
    void        *arg;
    int          core;
};

static pthread_key_t  s_core_key;
static pthread_once_t s_core_key_once = PTHREAD_ONCE_INIT;
static void s_init_core_key(void) { pthread_key_create(&s_core_key, NULL); }

static void *s_thread_trampoline(void *p) {
    WiiuThread *t = (WiiuThread *)p;
    pthread_once(&s_core_key_once, s_init_core_key);
    pthread_setspecific(s_core_key, (void *)(intptr_t)(t->core + 1));
    t->fn(t->arg);
    return NULL;
}

static volatile uint32_t s_cond_wait_calls       = 0u;
static volatile uint32_t s_done_cv_wait_calls    = 0u;
static volatile uint32_t s_done_cv_bcast_calls   = 0u;
static WiiuCond * volatile s_tracked_done_cv     = NULL;

uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(WiiuMutex));
    assert(m != NULL);
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_destroy(WiiuMutex *m) { pthread_mutex_destroy(&m->m); free(m); }
void wiiu_mutex_lock(WiiuMutex *m)    { pthread_mutex_lock(&m->m); }
bool wiiu_mutex_trylock(WiiuMutex *m) { return pthread_mutex_trylock(&m->m) == 0; }
void wiiu_mutex_unlock(WiiuMutex *m)  { pthread_mutex_unlock(&m->m); }

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(WiiuCond));
    assert(cv != NULL);
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_destroy(WiiuCond *cv)  { pthread_cond_destroy(&cv->c); free(cv); }

void wiiu_cond_broadcast(WiiuCond *cv) {
    if (cv != NULL && cv == __atomic_load_n(&s_tracked_done_cv, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&s_done_cv_bcast_calls, 1u, __ATOMIC_RELAXED);
    }
    pthread_cond_broadcast(&cv->c);
}

void wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    __atomic_fetch_add(&s_cond_wait_calls, 1u, __ATOMIC_RELAXED);
    pthread_cond_wait(&cv->c, &m->m);
}

bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    if (cv != NULL && cv == __atomic_load_n(&s_tracked_done_cv, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&s_done_cv_wait_calls, 1u, __ATOMIC_RELAXED);
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    int rc = pthread_cond_timedwait(&cv->c, &m->m, &ts);
    return rc != ETIMEDOUT;
}

WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity) {
    (void)name; (void)stack_size; (void)priority;
    WiiuThread *t = (WiiuThread *)calloc(1, sizeof(WiiuThread));
    assert(t != NULL);
    t->fn   = fn;
    t->arg  = arg;
    t->core = core_affinity;
    int rc = pthread_create(&t->pt, NULL, s_thread_trampoline, t);
    assert(rc == 0);
    return t;
}
void wiiu_thread_join(WiiuThread *t) { pthread_join(t->pt, NULL); free(t); }
void wiiu_thread_yield(void)         { sched_yield(); }
void wiiu_sleep_ns(uint64_t ns) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    nanosleep(&ts, NULL);
}
int wiiu_current_core(void) {
    pthread_once(&s_core_key_once, s_init_core_key);
    intptr_t v = (intptr_t)pthread_getspecific(s_core_key);
    return v ? (int)(v - 1) : WIIU_CORE_MAIN;
}

static pthread_mutex_t s_alloc_mu   = PTHREAD_MUTEX_INITIALIZER;
static uint32_t        s_bump_va    = 0x01000000u;
static uint32_t        s_next_hnd   = 0x100u;

uint64_t hle_try_alloc_guest(uint64_t size, uint64_t min_reserve) {
    (void)min_reserve;
    pthread_mutex_lock(&s_alloc_mu);
    uint32_t a = (s_bump_va + 63u) & ~63u;
    s_bump_va  = a + (uint32_t)size;
    pthread_mutex_unlock(&s_alloc_mu);
    return (uint64_t)a;
}

uint32_t kernel_new_handle(KObject *o) {
    (void)o;
    return __atomic_fetch_add(&s_next_hnd, 1u, __ATOMIC_SEQ_CST);
}

uint64_t ldx32(Cpu *c, uint64_t addr) {
    uint32_t v = __atomic_load_n((volatile uint32_t *)(c->mem + (uint32_t)addr), __ATOMIC_ACQUIRE);
    c->excl_addr = addr;
    c->excl_val  = v;
    return (uint64_t)v;
}

uint32_t stx32(Cpu *c, uint64_t addr, uint64_t val) {
    if (c->excl_addr != addr) return 1u;
    uint32_t expected = (uint32_t)c->excl_val;
    bool ok = __atomic_compare_exchange_n(
        (volatile uint32_t *)(c->mem + (uint32_t)addr),
        &expected, (uint32_t)val, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    c->excl_addr = 0;
    return ok ? 0u : 1u;
}

// Forward-declare rt_dispatch hook implemented below for ActiveList DL recording
static void s_sim_dispatch(Cpu *c);
void rt_dispatch(Cpu *c) { s_sim_dispatch(c); }

// Include the REAL production t22_render_smp.c implementation directly so every
// static helper (t22_wait_helper_done, claimers, Stage-9 mask, ring sort) and
// real helper thread loop runs under TSan and ASan+UBSan!
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../../runtime/hle/game_hot_hle_t22_render_smp.c"
#pragma GCC diagnostic pop

// ============================================================================
// Guest Arena Layout & ActiveList DisplayList Simulator
// ============================================================================
#define SAN_ARENA_SIZE    (96u * 1024u * 1024u)
#define SAN_TLS_SLOT_VA   0x00100800u
#define SAN_TLS_SLOT_IDX  3u
#define SAN_TLS_VA        0x00100000u
#define SAN_TP_VA         0x00101000u
#define SAN_POOL_VA       0x00200000u
#define SAN_DISPLAY_VA    0x00202000u
#define SAN_DL_ARR_VA     0x00203000u
#define SAN_DRAW_CTX_VA   0x00204000u
#define SAN_LAYER_VA      0x00205000u
#define SAN_DL_NAME_VA    0x00205400u
#define SAN_STEP_NAME_VA  0x00205440u
#define SAN_DL_OBJS_VA    0x00300000u
#define SAN_CMD_ARENA_0   0x00400000u
#define SAN_CMD_ARENA_1   0x00500000u
#define SAN_CMD_ARENA_2   0x00600000u
#define SAN_WMGR_VA       0x00700000u
#define SAN_RENDERER_VA   0x00710000u
#define SAN_WORKER1_VA    0x00720000u
#define SAN_W1_RING_VA    0x00721000u
#define SAN_JQ_S11_VA     0x00730000u
#define SAN_JQ_CB8_VA     0x00731000u
#define SAN_JOB_S11_VA    0x00732000u
#define SAN_JOB_CB8_VA    0x00733000u
#define SAN_VT_S11_VA     0x00734000u
#define SAN_VT_CB8_VA     0x00735000u
#define SAN_JARR_S11_VA   0x00736000u
#define SAN_JARR_CB8_VA   0x00737000u
#define SAN_NVN_CALL_PC   0x00810068u

static volatile uint32_t s_dl_alloc_seq          = 0u;
static volatile uint32_t s_arena_in_use[3]       = { 0u, 0u, 0u };
static volatile uint32_t s_arena_collisions      = 0u;
static volatile uint32_t s_al_core_items[3]      = { 0u, 0u, 0u };
static volatile uint32_t s_md_core_items[3]      = { 0u, 0u, 0u };

static uint32_t san_sead_core(const Cpu *c) {
    uint32_t tp = le_ld32(c->mem + (uint32_t)c->tpidrro + 0x1F8u);
    uint64_t v  = le_ld64(c->mem + tp + 0x80u + (SAN_TLS_SLOT_IDX << 3));
    assert(v >= 1ull && v <= 3ull);
    return (uint32_t)(v - 1ull);
}

static void s_sim_dispatch(Cpu *c) {
    uint32_t pc = (uint32_t)c->pc;
    if (pc == 0x02A29B80u) { // beginDisplayList
        uint32_t cid  = san_sead_core(c);
        uint32_t pool = (uint32_t)c->x[0];
        uint32_t dctx = (uint32_t)c->x[1];
        uint32_t key  = (uint32_t)c->x[4];
        if (__atomic_fetch_add(&s_arena_in_use[cid], 1u, __ATOMIC_ACQ_REL) != 0u) {
            __atomic_fetch_add(&s_arena_collisions, 1u, __ATOMIC_SEQ_CST);
        }
        uint32_t slot = __atomic_fetch_add(&s_dl_alloc_seq, 1u, __ATOMIC_ACQ_REL);
        uint32_t dl   = SAN_DL_OBJS_VA + slot * 0x300u;
        memset(c->mem + dl, 0, 0x300u);
        le_st32(c->mem + dl + 0x25Cu, key);
        le_st32(c->mem + dl + 0x04u, cid);
        uint32_t base = (cid == 0u) ? SAN_CMD_ARENA_0
                      : ((cid == 1u) ? SAN_CMD_ARENA_1 : SAN_CMD_ARENA_2);
        uint32_t pos = le_ld32(c->mem + pool + cid * 0x28u + 0x98u);
        le_st32(c->mem + dl + 0x08u, base + pos);
        le_st32(c->mem + dl + 0x0Cu, 0u);
        le_st8(c->mem + dl + 0x258u, 0u);
        le_st64(c->mem + dctx + 0x10u, (uint64_t)dl);
        le_st64(c->mem + dctx + 0xC0u, (uint64_t)(dctx + 0x110u));
        le_st64(c->mem + dctx + 0xF0u, (uint64_t)dl);
        le_st32(c->mem + dctx + 0x110u, dl);
        c->x[0] = (uint64_t)slot;
        return;
    }
    if (pc == 0x02A29D10u) { // endDisplayList
        uint32_t cid    = san_sead_core(c);
        uint32_t pool   = (uint32_t)c->x[0];
        uint32_t slot   = (uint32_t)c->x[1];
        uint32_t dl     = SAN_DL_OBJS_VA + slot * 0x300u;
        uint32_t nwords = le_ld32(c->mem + dl + 0x0Cu);
        le_st32(c->mem + dl + 0x24u, nwords * 64u);
        if ((le_ld8(c->mem + dl + 0x258u) & 1u) != 0u) {
            le_st64(c->mem + dl + 0x250u, 0x80000000ull | (uint64_t)dl);
        } else {
            le_st64(c->mem + dl + 0x250u, 0ull);
        }
        uint32_t pos = le_ld32(c->mem + pool + cid * 0x28u + 0x98u);
        uint32_t nxt = (pos + (nwords + 4u) * 4u + 3u) & ~3u;
        le_st32(c->mem + pool + cid * 0x28u + 0x98u, nxt);
        if (__atomic_fetch_sub(&s_arena_in_use[cid], 1u, __ATOMIC_ACQ_REL) != 1u) {
            __atomic_fetch_add(&s_arena_collisions, 1u, __ATOMIC_SEQ_CST);
        }
        c->x[0] = (uint64_t)dl;
        return;
    }
    if (pc == SAN_NVN_CALL_PC) { // nvnCommandBufferCallCommands
        uint32_t cmdbuf_va  = (uint32_t)c->x[0];
        uint32_t num_h      = (uint32_t)c->x[1];
        uint32_t handles_va = (uint32_t)c->x[2];
        uint32_t dst_dl     = le_ld32(c->mem + cmdbuf_va);
        assert(dst_dl != 0u);
        uint32_t dst_buf = le_ld32(c->mem + dst_dl + 0x08u);
        uint32_t dst_n   = le_ld32(c->mem + dst_dl + 0x0Cu);
        for (uint32_t i = 0u; i < num_h; i++) {
            uint64_t h = le_ld64(c->mem + handles_va + i * 8u);
            assert((h & 0x80000000ull) != 0ull);
            uint32_t src_dl  = (uint32_t)(h & 0x7FFFFFFFull);
            uint32_t src_buf = le_ld32(c->mem + src_dl + 0x08u);
            uint32_t src_n   = le_ld32(c->mem + src_dl + 0x0Cu);
            for (uint32_t w = 0u; w < src_n; w++) {
                le_st32(c->mem + dst_buf + dst_n * 4u, le_ld32(c->mem + src_buf + w * 4u));
                dst_n++;
            }
        }
        le_st32(c->mem + dst_dl + 0x0Cu, dst_n);
        if (dst_n > 0u) {
            le_st8(c->mem + dst_dl + 0x258u, 1u);
        }
        return;
    }
    if (pc == 0x029A28E0u) { // sead::MessageQueue::push (wake dormant worker stub)
        c->x[0] = 1ull;
        return;
    }
    if (pc == 0x029B6B90u) { // sead::WorkerMgr::pushJobQueue (capture effective core mask)
        __atomic_store_n(&s_last_push_jq_mask, (uint32_t)c->x[3], __ATOMIC_RELEASE);
        return;
    }
    if (pc == 0x02ADC100u) { // applyRenderMode (no-op in sanitizer mock)
        return;
    }
    if (pc == 0x02AE7B10u) { // ModelUnit::draw (records model VA into current DL)
        uint32_t cid    = san_sead_core(c);
        uint32_t model  = (uint32_t)c->x[0];
        uint32_t ctx_va = (uint32_t)c->x[1];
        uint32_t dctx   = le_ld32(c->mem + ctx_va + 0x18u);
        uint32_t cur_dl = le_ld32(c->mem + dctx + 0x10u);
        uint32_t buf    = le_ld32(c->mem + cur_dl + 0x08u);
        uint32_t n      = le_ld32(c->mem + cur_dl + 0x0Cu);
        le_st32(c->mem + buf + n * 4u, model);
        le_st32(c->mem + cur_dl + 0x0Cu, n + 1u);
        le_st8(c->mem + cur_dl + 0x258u, 1u);
        __atomic_fetch_add(&s_md_core_items[cid], 1u, __ATOMIC_RELAXED);
        return;
    }
    assert(0 && "Unexpected rt_dispatch PC in test_t22_render_smp");
}

static void san_init_guest_env(uint8_t *m, Cpu *cpu) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->mem     = m;
    cpu->tpidrro = (uint64_t)SAN_TLS_VA;
    cpu->sp      = 0x00900000ull;
    // Register sead::CoreId TLS slot pointer at 0x042d2198 and caller core = 0 (encoded as 0+1 = 1)
    le_st64(m + 0x042d2198u, (uint64_t)SAN_TLS_SLOT_VA);
    le_st32(m + SAN_TLS_SLOT_VA, SAN_TLS_SLOT_IDX);
    le_st32(m + SAN_TLS_VA + 0x1F8u, SAN_TP_VA);
    le_st64(m + SAN_TP_VA + 0x80u + (SAN_TLS_SLOT_IDX << 3), 1ull);
    // NVN CallCommands GOT pointer
    le_st64(m + 0x045f84f8u, (uint64_t)SAN_NVN_CALL_PC);
    // DisplayListPool rooms (256 KiB per core) & display DL array
    le_st8(m + SAN_LAYER_VA + 0x89u, 4u); // enable committed DL append to display+0xc30
    le_st32(m + SAN_DISPLAY_VA + 0xC28u, 0u);
    le_st32(m + SAN_DISPLAY_VA + 0xC2Cu, 256u);
    le_st64(m + SAN_DISPLAY_VA + 0xC30u, (uint64_t)SAN_DL_ARR_VA);
    le_st32(m + SAN_POOL_VA + 0x80u, 0u);
    le_st32(m + SAN_POOL_VA + 0x100u, 256u);
    for (uint32_t cid = 0u; cid < 3u; cid++) {
        le_st32(m + SAN_POOL_VA + cid * 0x28u + 0x98u, 0u);
        le_st32(m + SAN_POOL_VA + cid * 0x28u + 0x9Cu, 0x40000u);
    }
}

// ============================================================================
// Subtest 1: Win #2A done_cv sleep/wake + Win #4 untimed wiiu_cond_wait + stop
// ============================================================================
typedef struct DoneCvJobCtx {
    uint64_t          sleep_ns;
    uint32_t          expected_val;
    uint32_t          written_val; // non-atomic payload proven race-free by done_gen acq/rel!
    volatile uint32_t block_until_stop;
    volatile uint32_t helper_entered;
    volatile uint32_t helper_release;
} DoneCvJobCtx;

static void san_done_cv_job_fn(Cpu *c, void *arg) {
    (void)c;
    DoneCvJobCtx *ctx = (DoneCvJobCtx *)arg;
    __atomic_store_n(&ctx->helper_entered, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&ctx->block_until_stop, __ATOMIC_ACQUIRE) != 0u) {
        while (__atomic_load_n(&ctx->helper_release, __ATOMIC_ACQUIRE) == 0u) {
            wiiu_sleep_ns(200000ull);
        }
        return;
    }
    if (ctx->sleep_ns != 0ull) {
        wiiu_sleep_ns(ctx->sleep_ns);
    }
    ctx->written_val = ctx->expected_val;
}

typedef struct StopperArg {
    T22HelperSlot *h;
    DoneCvJobCtx  *job;
} StopperArg;

static void *san_stopper_thread(void *p) {
    StopperArg *sa = (StopperArg *)p;
    // Wait until the waiter has entered done_cv sleep (waiter_sleeping == 1)
    while (t22_host_load_acq32(&sa->h->waiter_sleeping) == 0u) {
        wiiu_sleep_ns(100000ull);
    }
    // Signal stop -> must immediately wake waiter blocked in wiiu_cond_timedwait_ns(done_cv)!
    game_hot_hle_t22_render_smp_signal_stop();
    return NULL;
}

static inline void san_wake_helper(T22HelperSlot *h, uint32_t want) {
    t22_wake_helper(h, want);
}

static void test_subtest1_done_cv_and_shutdown(uint8_t *m, Cpu *cpu) {
    assert(t22_pool_ensure_init(cpu) != 0);
    T22RenderSmpPool *p = &s_t22_pool;
    T22HelperSlot    *h = &p->helpers[2]; // sw_core = 2 (Core 2)

    __atomic_store_n(&s_tracked_done_cv, h->done_cv, __ATOMIC_RELEASE);
    __atomic_store_n(&s_done_cv_wait_calls, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_done_cv_bcast_calls, 0u, __ATOMIC_RELEASE);

    // Phase 1A: 240 iterations mixing fast-path (0 ns), medium-delay (300 us),
    // slow-delay (1.2 ms), and AudRen-preempted short-spin (250 us).
    // Note: Keep in_layer_fanout == 0 so helper exercises untimed wiiu_cond_wait(h->cv) between waves!
    t22_host_store_rel32(&p->in_layer_fanout, 0u);
    uint64_t saved_timeout = g_t22_helper_timeout_ns;
    g_t22_helper_timeout_ns = 500000000ull; // 500 ms ceiling

    for (uint32_t iter = 0u; iter < 240u; iter++) {
        DoneCvJobCtx job;
        memset(&job, 0, sizeof(job));
        job.expected_val = 0x5A000000u | iter;
        uint32_t kind = iter % 6u;
        if (kind == 0u || kind == 1u) {
            job.sleep_ns = 0ull;       // fast completion (spin path)
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        } else if (kind == 2u) {
            job.sleep_ns = 150000ull;  // boundary race window (~150 us)
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        } else if (kind == 3u) {
            job.sleep_ns = 400000ull;  // enters done_cv sleep (~400 us)
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        } else if (kind == 4u) {
            job.sleep_ns = 300000ull;  // AudRen preempted (short spin -> done_cv)
            __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
        } else {
            job.sleep_ns = 1200000ull; // reliably sleeps on done_cv (~1.2 ms)
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        }

        p->mem            = m;
        p->fpcr           = 0ull;
        p->caller_tp_va   = SAN_TP_VA;
        p->sead_core_slot = SAN_TLS_SLOT_IDX;
        p->job_mode       = T22_JOB_STAGE0_C2;
        p->s0_fn          = san_done_cv_job_fn;
        p->s0_arg         = &job;
        p->s0_ran         = 0u;

        uint32_t want = t22_host_load_acq32(&h->work_gen) + 1u;
        san_wake_helper(h, want);

        int ok = t22_wait_helper_done(p, h, want);
        assert(ok == 1);
        assert(p->s0_ran == 1u);
        assert(job.written_val == job.expected_val);
    }

    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    uint32_t wait_cnt  = __atomic_load_n(&s_done_cv_wait_calls, __ATOMIC_ACQUIRE);
    uint32_t bcast_cnt = __atomic_load_n(&s_done_cv_bcast_calls, __ATOMIC_ACQUIRE);
    uint32_t cw_cnt    = __atomic_load_n(&s_cond_wait_calls, __ATOMIC_ACQUIRE);
    assert(wait_cnt >= 20u);
    assert(bcast_cnt >= 20u);
    assert(cw_cnt > 0u);

    // Phase 1B: Clean signal_stop() wake while caller is sleeping in done_cv,
    // followed by clean shutdown() joining all 3 untimed wiiu_cond_wait helper threads!
    DoneCvJobCtx stop_job;
    memset(&stop_job, 0, sizeof(stop_job));
    stop_job.block_until_stop = 1u;

    p->mem            = m;
    p->fpcr           = 0ull;
    p->caller_tp_va   = SAN_TP_VA;
    p->sead_core_slot = SAN_TLS_SLOT_IDX;
    p->job_mode       = T22_JOB_STAGE0_C2;
    p->s0_fn          = san_done_cv_job_fn;
    p->s0_arg         = &stop_job;
    p->s0_ran         = 0u;

    g_t22_helper_timeout_ns = 5000000000ull; // 5 s — MUST wake immediately on signal_stop, NOT timeout!
    uint32_t want_stop = t22_host_load_acq32(&h->work_gen) + 1u;
    san_wake_helper(h, want_stop);
    while (__atomic_load_n(&stop_job.helper_entered, __ATOMIC_ACQUIRE) == 0u) {
        wiiu_sleep_ns(100000ull);
    }

    StopperArg sa = { h, &stop_job };
    pthread_t stopper;
    assert(pthread_create(&stopper, NULL, san_stopper_thread, &sa) == 0);

    uint64_t t0 = wiiu_time_ns();
    int stop_ok = t22_wait_helper_done(p, h, want_stop);
    uint64_t dt_ns = wiiu_time_ns() - t0;
    assert(stop_ok == 0);
    assert(dt_ns < 500000000ull); // woke promptly via signal_stop broadcast, not 5 s timeout!

    pthread_join(stopper, NULL);
    __atomic_store_n(&stop_job.helper_release, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_tracked_done_cv, NULL, __ATOMIC_RELEASE);

    game_hot_hle_t22_render_smp_shutdown();
    assert(t22_host_load_acq32(&p->init_state) == 0u);
    g_t22_helper_timeout_ns = saved_timeout;

    printf("  [PASS] Subtest 1 (done_cv sleep/wake=%u/%u, cond_wait=%u, stop_wake=%.2fms)\n",
           (unsigned)wait_cnt, (unsigned)bcast_cnt, (unsigned)cw_cnt,
           (double)dt_ns / 1e6);
}

// ============================================================================
// Subtest 2: Win #2B AudRen fallback to sw_core=1 + Win #2C chunked ActiveList
// ============================================================================
static void san_al_exec_slice(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                              const uint32_t *nodes, uint32_t lo, uint32_t hi,
                              uint32_t pass_idx) {
    (void)self_va; (void)pass_idx;
    uint32_t cid    = san_sead_core(c);
    uint8_t *m      = c->mem;
    uint32_t cur_dl = le_ld32(m + draw_ctx_va + 0x10u);
    uint32_t buf    = le_ld32(m + cur_dl + 0x08u);
    uint32_t n      = le_ld32(m + cur_dl + 0x0Cu);
    uint64_t dt     = le_ld64(m + draw_ctx_va + 0x108u);
    for (uint32_t i = lo; i < hi; i++) {
        uint32_t idx = nodes[i];
        le_st32(m + buf + n * 4u, 0xB2000000u | idx);
        n++;
        dt |= (1ull << (idx & 63u));
        volatile uint32_t sink = idx;
        for (uint32_t k = 0u; k < 250u; k++) sink = sink * 1664525u + 1013904223u;
        (void)sink;
    }
    le_st32(m + cur_dl + 0x0Cu, n);
    if (n > 0u) le_st8(m + cur_dl + 0x258u, 1u);
    le_st64(m + draw_ctx_va + 0x108u, dt);
    __atomic_fetch_add(&s_al_core_items[cid], hi - lo, __ATOMIC_RELAXED);
}

static void test_subtest2_audren_fallback_and_c0_chunks(uint8_t *m, Cpu *cpu) {
    assert(t22_pool_ensure_init(cpu) != 0);
    T22RenderSmpPool *p = &s_t22_pool;

    // Reset pool claim state
    t22_host_store_rel32(&p->in_draw_wave, 0u);
    t22_host_store_rel32(&p->core_active_mask, 0x1u); // caller is Core 1 (sw_core=0)
    t22_host_store_rel32(&p->quarantined_mask, 0u);

    // 2A: With g_t22_skip_c1_helper=1 & g_t22_audren_allow_c2_coarse=1 (Wii U production defaults):
    //     - sw_core==0 (Core 1 / AcnhMain) is ALWAYS skipped by all 4 claimers (even from caller_cid=2!)
    //     - With g_audren_active=1 and GX2 idle:
    //         * 2-way (want=1) prefers un-preempted sw_core=1 (Core 0) first!
    //         * 3-way (want=2) unlocks BOTH sw_core=1 (Core 0) AND sw_core=2 (Core 2)!
    //         * t22_try_claim_second_md_helper(..., 1u) claims sw_core=2 (Core 2)!
    uint32_t saved_skip_c1   = g_t22_skip_c1_helper;
    uint32_t saved_aud_c2    = g_t22_audren_allow_c2_coarse;
    g_t22_skip_c1_helper         = 1u;
    g_t22_audren_allow_c2_coarse = 1u;

    // 2A-0: Verify sw_core==0 (Core 1) is NEVER claimed when caller is Core 2 (caller_cid=2)
    {
        t22_host_store_rel32(&p->core_active_mask, 0x4u); // caller is Core 2 (sw_core=2)
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE); // Core 0 busy -> ONLY sw_core=0 free!
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        assert(t22_claim_idle_helpers(m, 2u) == 0u);
        uint32_t cids[2] = { 99u, 99u };
        assert(t22_claim_coarse_helpers(m, 2u, SAN_POOL_VA, 2u, cids, false) == 0u);
        assert(t22_try_claim_md_helpers(m, 2u, SAN_POOL_VA, 2u, cids) == 0u);
        assert(t22_try_claim_second_md_helper(m, 2u, SAN_POOL_VA, 1u) == 0xffffffffu);
        t22_host_store_rel32(&p->core_active_mask, 0x1u); // restore caller = Core 1
    }

    for (int real_wiiu = 0; real_wiiu <= 1; real_wiiu++) {
        g_gx2_is_real_wiiu = (real_wiiu != 0);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);

        // 1. t22_claim_idle_helpers (SubDraw bit12=1 keeps Core 0 priority under AudRen)
        uint32_t claimed = t22_claim_idle_helpers(m, 0u);
        assert(claimed == 0x2u);
        t22_host_fetch_and32(&p->core_active_mask, ~claimed);

        // 2. t22_claim_coarse_helpers: want=1 prefers sw_core=1; want=2 claims {1, 2}!
        uint32_t cids[2] = { 99u, 99u };
        uint32_t n_coarse1 = t22_claim_coarse_helpers(m, 0u, SAN_POOL_VA, 1u, cids, false);
        assert(n_coarse1 == 1u && cids[0] == 1u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cids[0]));

        cids[0] = 99u; cids[1] = 99u;
        uint32_t n_coarse2 = t22_claim_coarse_helpers(m, 0u, SAN_POOL_VA, 2u, cids, false);
        assert(n_coarse2 == 2u && cids[0] == 1u && cids[1] == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~((1u << cids[0]) | (1u << cids[1])));

        // 3. t22_try_claim_md_helpers: want=1 prefers sw_core=1; second helper claims sw_core=2!
        cids[0] = 99u; cids[1] = 99u;
        uint32_t n_md1 = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 1u, cids);
        assert(n_md1 == 1u && cids[0] == 1u);
        uint32_t extra = t22_try_claim_second_md_helper(m, 0u, SAN_POOL_VA, cids[0]);
        assert(extra == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~((1u << cids[0]) | (1u << extra)));
        t22_host_store_rel32(&p->fanout_lock, 0u);

        // 4. t22_try_claim_md_helpers (want=2 -> gets BOTH sw_core=1 and sw_core=2!)
        cids[0] = 99u; cids[1] = 99u;
        uint32_t n_md2 = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 2u, cids);
        assert(n_md2 == 2u && cids[0] == 1u && cids[1] == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~((1u << cids[0]) | (1u << cids[1])));
        t22_host_store_rel32(&p->fanout_lock, 0u);
    }

    // 2B: On Real Wii U (Wave W.7), when BOTH g_audren_active=1 AND g_gx2_replaying=1,
    //     Core 0 (sw_core=1) is busy in GX2, so Core 2 (sw_core=2) IS un-collapsed and
    //     claimed as a bounded SMP helper instead of collapsing 100% to Core 1!
    g_gx2_is_real_wiiu = true;
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    {
        uint32_t cids[2] = { 99u, 99u };
        uint32_t mask_2b = t22_claim_idle_helpers(m, 0u);
        assert(mask_2b == (1u << 2));
        t22_host_fetch_and32(&p->core_active_mask, ~mask_2b);

        uint32_t n_coarse = t22_claim_coarse_helpers(m, 0u, SAN_POOL_VA, 2u, cids, false);
        assert(n_coarse == 1u && cids[0] == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cids[0]));

        cids[0] = 99u; cids[1] = 99u;
        uint32_t n_md = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 2u, cids);
        assert(n_md == 1u && cids[0] == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cids[0]));
        t22_host_store_rel32(&p->fanout_lock, 0u);

        uint32_t extra = t22_try_claim_second_md_helper(m, 0u, SAN_POOL_VA, 1u);
        assert(extra == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << extra));
    }

    // 2C: With g_audren_active=0 and GX2 idle, claimer gets BOTH sw_core=2 and sw_core=1!
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    {
        uint32_t cids[2] = { 99u, 99u };
        uint32_t n_md = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 2u, cids);
        assert(n_md == 2u && cids[0] == 2u && cids[1] == 1u);
        t22_host_fetch_and32(&p->core_active_mask, ~((1u << cids[0]) | (1u << cids[1])));
        t22_host_store_rel32(&p->fanout_lock, 0u);
    }

    // 2D: Real multi-threaded ActiveList SMP fanout with g_audren_active=1 on Real Wii U:
    //     proves sw_core=1 (Core 0) runs Win #2C chunked work-stealing mode with
    //     0 Core-2 activity, 0 arena collisions, and 100% bit-identical command output!
    g_gx2_is_real_wiiu = true;
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    g_t22_model_draw_smp_enable = 1u;

    // Install active coarse context on sw_core=0 so t22_try_active_list_smp is enabled
    uint32_t io_dl_all      = 0xffffffffu;
    uint32_t io_sort_key    = 0x1000u;
    uint32_t io_caller_slot = 0u;
    uint32_t io_helper_slot = 0u;
    uint32_t io_prev_sz     = 0u;
    T22ActiveCoarseCtx *act = &p->active_coarse[0];
    memset(act, 0, sizeof(*act));
    act->owner_cpu      = (uintptr_t)cpu;
    act->md_active      = 0u;
    act->display        = SAN_DISPLAY_VA;
    act->draw_ctx       = SAN_DRAW_CTX_VA;
    act->layer          = SAN_LAYER_VA;
    act->dl_pool_va     = SAN_POOL_VA;
    act->dl_name_va     = SAN_DL_NAME_VA;
    act->step_name_va   = SAN_STEP_NAME_VA;
    act->max_sort_key   = 0x10FFu;
    act->io_dl_all      = &io_dl_all;
    act->io_sort_key    = &io_sort_key;
    act->io_caller_slot = &io_caller_slot;
    act->io_helper_slot = &io_helper_slot;
    act->io_prev_sz     = &io_prev_sz;

    uint32_t nodes[64];
    for (uint32_t i = 0u; i < 64u; i++) nodes[i] = i + 1u;

    __atomic_store_n(&s_arena_collisions, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[0], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[1], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[2], 0u, __ATOMIC_RELEASE);

    uint32_t chunk_mode_hits = 0u;
    for (uint32_t iter = 0u; iter < 24u; iter++) {
        // Reset per-core DL bump pointers and display committed DL list
        __atomic_store_n(&s_dl_alloc_seq, 0u, __ATOMIC_RELEASE);
        le_st32(m + SAN_DISPLAY_VA + 0xC28u, 0u);
        le_st32(m + SAN_POOL_VA + 0x80u, 0u);
        for (uint32_t cid = 0u; cid < 3u; cid++) {
            le_st32(m + SAN_POOL_VA + cid * 0x28u + 0x98u, 0u);
        }
        io_sort_key    = 0x1000u;
        io_caller_slot = 1u;
        io_helper_slot = 0u;
        io_prev_sz     = 0u;
        memset(m + SAN_DRAW_CTX_VA, 0, 0x1B0u);
        // Open caller's initial DL via simulated beginDisplayList (slot 0)
        cpu->x[0] = (uint64_t)SAN_POOL_VA;
        cpu->x[1] = (uint64_t)SAN_DRAW_CTX_VA;
        cpu->x[2] = (uint64_t)SAN_DL_NAME_VA;
        cpu->x[3] = (uint64_t)SAN_STEP_NAME_VA;
        cpu->x[4] = (uint64_t)io_sort_key;
        cpu->pc   = 0x02A29B80ull;
        s_sim_dispatch(cpu);
        io_dl_all = (uint32_t)cpu->x[0];
        assert(io_dl_all != 0xffffffffu);

        int ran_smp = t22_try_active_list_smp(cpu, 0x00800000u, SAN_DRAW_CTX_VA,
                                              nodes, 64u, 0u, san_al_exec_slice);
        assert(ran_smp == 1);
        if (p->job_mode == T22_JOB_ACTIVE_LIST_CHUNKS) {
            chunk_mode_hits++;
        }
        // Close the re-opened (or still-open) caller DL and commit if non-empty
        if (io_dl_all != 0xffffffffu) {
            cpu->x[0] = (uint64_t)SAN_POOL_VA;
            cpu->x[1] = (uint64_t)io_dl_all;
            cpu->pc   = 0x02A29D10ull;
            s_sim_dispatch(cpu);
            uint64_t rem_dl = cpu->x[0];
            if (rem_dl != 0ull && (le_ld8(m + (uint32_t)rem_dl + 0x258u) & 1u) != 0u) {
                t22_commit_dl_ordered(cpu, SAN_DISPLAY_VA, SAN_LAYER_VA, rem_dl);
            }
            io_dl_all = 0xffffffffu;
        }

        // Verify exact bit-identical command stream [0xB2000001 .. 0xB2000040] across committed DLs
        uint32_t n_dls     = le_ld32(m + SAN_DISPLAY_VA + 0xC28u);
        uint32_t total_got = 0u;
        uint32_t prev_key  = 0u;
        for (uint32_t di = 0u; di < n_dls; di++) {
            uint32_t dl  = le_ld32(m + SAN_DL_ARR_VA + (di << 3));
            uint32_t key = le_ld32(m + dl + 0x25Cu);
            assert(key > prev_key);
            prev_key = key;
            uint32_t buf = le_ld32(m + dl + 0x08u);
            uint32_t nw  = le_ld32(m + dl + 0x0Cu);
            for (uint32_t w = 0u; w < nw; w++) {
                uint32_t word = le_ld32(m + buf + w * 4u);
                assert(word == (0xB2000000u | (total_got + 1u)));
                total_got++;
            }
        }
        assert(total_got == 64u);
        assert(le_ld64(m + SAN_DRAW_CTX_VA + 0x108u) == ~0ull);
    }

    memset(act, 0, sizeof(*act));
    t22_host_store_rel32(&p->core_active_mask, 0u);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    g_t22_skip_c1_helper         = saved_skip_c1;
    g_t22_audren_allow_c2_coarse = saved_aud_c2;

    uint32_t c0_items = __atomic_load_n(&s_al_core_items[1], __ATOMIC_ACQUIRE);
    uint32_t c2_items = __atomic_load_n(&s_al_core_items[2], __ATOMIC_ACQUIRE);
    assert(__atomic_load_n(&s_arena_collisions, __ATOMIC_ACQUIRE) == 0u);
    assert(chunk_mode_hits == 24u); // Dynamic chunked mode active on all 24 waves!
    assert(c0_items > 0u);          // Core 0 (sw_core=1) actively ran stolen chunks!
    assert(c2_items > 0u);          // Core 2 (sw_core=2) ALSO participates 3-way during AudRen!

    // Join helper threads before Subtest 3 mutates boot-constant g_gx2_is_real_wiiu (TSan-clean!)
    game_hot_hle_t22_render_smp_shutdown();
    assert(t22_host_load_acq32(&p->init_state) == 0u);

    printf("  [PASS] Subtest 2 (Skip-C1 + AudRen 3-way unlocked, c0_items=%u, c2_items=%u, chunks=%u/24)\n",
           (unsigned)c0_items, (unsigned)c2_items, (unsigned)chunk_mode_hits);
}

// ============================================================================
// Subtest 3: Win #3 Stage-9 Middle 0x3u mask + w1 ring order [Middle->S11->Small->cb8]
// ============================================================================
static void test_subtest3_stage9_middle_mask_and_ring(uint8_t *m) {
    // Configure guest WorkerMgr + Renderer + w1 ring
    memset(m + SAN_WMGR_VA, 0, 0x100u);
    le_st32(m + SAN_WMGR_VA + 0x68u, 3u); // num_workers >= 3
    le_st8(m + SAN_WMGR_VA + 0x8Cu, 0u);
    le_st8(m + SAN_WMGR_VA + 0x8Du, 0u);

    g_t22_render_smp_enable        = 1u;
    g_t22_defer_c0_middle          = 1u;
    g_t22_stage8_coarse_layers     = 0u;
    g_t22_stage8_isolate_min_draws = 48u;
    g_nvn_last_frame_draws         = 600u;

    // 3A: Real Wii U + GX2 idle -> BOTH Middle (is_small=0) AND Small (is_small=1) stay deferred
    //     to 0x1u (0x5u when stage8_nj < 2u) so Core 0 (w1) stays 100% dormant during Steps 0..5!
    g_gx2_is_real_wiiu = true;
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0) == 0x1u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 1u, 0) == 0x5u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 1) == 0x1u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 1u, 1) == 0x5u);

    // 3B: Real Wii U + GX2 busy (replaying OR fifo_pending) -> strictly 0x1u!
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0) == 0x1u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 1) == 0x1u);
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0) == 0x1u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 1) == 0x1u);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    // 3C: Host/Cemu (!rt_is_real_wiiu()) + defer_c0_middle=1 -> preserves 0x1u!
    g_gx2_is_real_wiiu = false;
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0) == 0x1u);

    // 3D: w1 ring ordering (mode=2) MUST order [Middle -> Stage 11 -> Small -> cb8 -> Large #1]!
    uint32_t jq_large1 = SAN_RENDERER_VA + 0x1A8u;
    uint32_t jq_middle = SAN_RENDERER_VA + 0x270u;
    uint32_t jq_small  = SAN_RENDERER_VA + 0x338u;

    // Build Stage 11 JQ (job vtbl[+0x10] == 0x02af3540)
    le_st64(m + SAN_VT_S11_VA + 0x10u, 0x02af3540ull);
    le_st64(m + SAN_JOB_S11_VA, (uint64_t)SAN_VT_S11_VA);
    le_st64(m + SAN_JARR_S11_VA, (uint64_t)SAN_JOB_S11_VA);
    le_st32(m + SAN_JQ_S11_VA + 0xB0u, 4u);
    le_st64(m + SAN_JQ_S11_VA + 0xB8u, (uint64_t)SAN_JARR_S11_VA);
    le_st32(m + SAN_JQ_S11_VA + 0xC0u, 1u);
    le_st32(m + SAN_JQ_S11_VA + 0xC4u, 0u);

    // Build cb8 JQ (job vtbl[+0x10] == 0x02c6fea0)
    le_st64(m + SAN_VT_CB8_VA + 0x10u, 0x02c6fea0ull);
    le_st64(m + SAN_JOB_CB8_VA, (uint64_t)SAN_VT_CB8_VA);
    le_st64(m + SAN_JARR_CB8_VA, (uint64_t)SAN_JOB_CB8_VA);
    le_st32(m + SAN_JQ_CB8_VA + 0xB0u, 4u);
    le_st64(m + SAN_JQ_CB8_VA + 0xB8u, (uint64_t)SAN_JARR_CB8_VA);
    le_st32(m + SAN_JQ_CB8_VA + 0xC0u, 1u);
    le_st32(m + SAN_JQ_CB8_VA + 0xC4u, 0u);

    // Populate w1 ring buffer (with wrap-around head=5, cap=8) in scrambled order:
    // [cb8, Large #1, Small, Stage 11, Middle]
    const uint32_t cap  = 8u;
    const uint32_t head = 5u;
    const uint64_t input_ring[5] = {
        (uint64_t)SAN_JQ_CB8_VA,
        (uint64_t)jq_large1,
        (uint64_t)jq_small,
        (uint64_t)SAN_JQ_S11_VA,
        (uint64_t)jq_middle,
    };
    const uint64_t expected_ring[5] = {
        (uint64_t)jq_middle,     // rank 0: Middle (eui::Draw)
        (uint64_t)SAN_JQ_S11_VA, // rank 1: Stage 11
        (uint64_t)jq_small,      // rank 2: Small
        (uint64_t)SAN_JQ_CB8_VA, // rank 3: cb8
        (uint64_t)jq_large1,     // rank 4: Large #1
    };

    memset(m + SAN_WORKER1_VA, 0, 0x160u);
    le_st64(m + SAN_WORKER1_VA + 0x118u, (uint64_t)SAN_W1_RING_VA);
    le_st32(m + SAN_WORKER1_VA + 0x120u, cap);
    le_st32(m + SAN_WORKER1_VA + 0x124u, head);
    le_st32(m + SAN_WORKER1_VA + 0x128u, 5u);
    for (uint32_t k = 0u; k < 5u; k++) {
        uint32_t idx = (head + k) % cap;
        le_st64(m + SAN_W1_RING_VA + (idx << 3), input_ring[k]);
    }

    t22_stage8_order_worker_ring(m, SAN_WORKER1_VA, SAN_RENDERER_VA, 2);

    for (uint32_t k = 0u; k < 5u; k++) {
        uint32_t idx = (head + k) % cap;
        uint64_t got = le_ld64(m + SAN_W1_RING_VA + (idx << 3));
        assert(got == expected_ring[k]);
    }

    printf("  [PASS] Subtest 3 (Stage-9/10 defer_reserve=0x1u/0x5u, w1 ring=[Middle->S11->Small->cb8->L1])\n");
}

// ============================================================================
// Subtest 4: E7 Demote-Not-Strip jq8/jq9/jq10 + FieldMap/WorldField vis weight
// ============================================================================
static void test_subtest4_demote_not_strip_and_field_weight(uint8_t *m, Cpu *cpu) {
    // 4A: Verify t22_unlock_c2_tail_steal DEMOTES (does NOT strip!) jq8/jq9/jq10 to w0 tail!
    uint32_t base      = 0x00780000u;
    uint32_t wmgr      = base + 0x0000u;
    uint32_t renderer  = base + 0x0400u;
    uint32_t jq_vt     = base + 0x1000u;
    uint32_t w_vt      = base + 0x1100u;
    uint32_t w0        = base + 0x1200u;
    uint32_t w1        = base + 0x1400u;
    uint32_t w2        = base + 0x1600u;
    uint32_t w0_ring   = base + 0x1800u;
    uint32_t w1_ring   = base + 0x1900u;
    uint32_t w2_ring   = base + 0x1A00u;
    uint32_t wm_jqs    = base + 0x1B00u;
    uint32_t jq8       = renderer + 0x1A8u;
    uint32_t jq9       = renderer + 0x270u;
    uint32_t jq10      = renderer + 0x338u;
    uint32_t jq_cb8    = base + 0x2000u;
    uint32_t jq_s11    = base + 0x2200u;
    uint32_t jarr_cb8  = base + 0x2400u;
    uint32_t jarr_s11  = base + 0x2440u;
    uint32_t job_cb8   = base + 0x2480u;
    uint32_t job_s11   = base + 0x24C0u;
    uint32_t vt_cb8    = base + 0x2500u;
    uint32_t vt_s11    = base + 0x2540u;
    memset(m + base, 0, 0x3000u);

    le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
    le_st64(m + vt_cb8 + 0x10u, 0x02C6FEA0ull);
    le_st64(m + vt_s11 + 0x10u, 0x02AF3540ull);
    le_st64(m + job_cb8, vt_cb8);
    le_st64(m + job_s11, vt_s11);
    le_st64(m + jarr_cb8, job_cb8);
    le_st64(m + jarr_s11, job_s11);

    uint32_t all_jqs[5] = { jq8, jq9, jq10, jq_cb8, jq_s11 };
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t q = all_jqs[i];
        le_st64(m + q, jq_vt);
        le_st32(m + q + 0x18u, 0u);
        le_st32(m + q + 0x20u, 0x1u); // Core 1 only at t=0
        le_st32(m + q + 0x60u, 1u);
        le_st32(m + q + 0x64u, 1u);
        le_st32(m + q + 0x68u, 0u);
        le_st32(m + q + 0x6Cu, 0u);
        le_st32(m + q + 0xC0u, 2u);
        le_st32(m + q + 0xC4u, 0u);
        le_st64(m + wm_jqs + (i << 3), (uint64_t)q);
        le_st64(m + w0_ring + (i << 3), (uint64_t)q);
    }
    le_st32(m + jq_cb8 + 0xB0u, 2u); le_st64(m + jq_cb8 + 0xB8u, jarr_cb8);
    le_st32(m + jq_s11 + 0xB0u, 2u); le_st64(m + jq_s11 + 0xB8u, jarr_s11);

    le_st64(m + w_vt + 0x18u, 0x029A3A00ull);
    le_st64(m + w_vt + 0x88u, 0x029B7330ull);
    le_st64(m + w_vt + 0x98u, 0x029B7460ull);
    le_st64(m + w0, w_vt); le_st32(m + w0 + 0x104u, 0u);
    le_st64(m + w0 + 0x118u, w0_ring); le_st32(m + w0 + 0x120u, 8u);
    le_st32(m + w0 + 0x124u, 0u); le_st32(m + w0 + 0x128u, 5u);
    le_st64(m + w1, w_vt); le_st32(m + w1 + 0x104u, 1u);
    le_st64(m + w1 + 0x118u, w1_ring); le_st32(m + w1 + 0x120u, 8u);
    le_st32(m + w1 + 0x158u + 0x20u, 2u);
    le_st64(m + w2, w_vt); le_st32(m + w2 + 0x104u, 2u);
    le_st64(m + w2 + 0x118u, w2_ring); le_st32(m + w2 + 0x120u, 8u);
    le_st32(m + w2 + 0x158u + 0x20u, 2u);

    le_st32(m + wmgr + 0x78u, 8u);
    le_st64(m + wmgr + 0x80u, wm_jqs);
    le_st32(m + wmgr + 0x88u, 5u);

    // Run t22_unlock_c2_tail_steal with handoff enabled (0x029A28E0 stubbed in s_sim_dispatch)
    uint32_t saved_handoff = g_t22_tail_steal_c2_eui_handoff;
    g_t22_tail_steal_c2_eui_handoff = 1u;
    t22_host_store_rel32(&s_t22_pool.core_active_mask, 0x1u);
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    t22_unlock_c2_tail_steal(cpu, wmgr, w0, w1, w2, jq8, renderer);

    g_t22_tail_steal_c2_eui_handoff = saved_handoff;
    t22_host_store_rel32(&s_t22_pool.core_active_mask, 0u);

    // w0 MUST still contain ALL 5 JQs, ordered [cb8, Stage 11, jq8, jq9, jq10]!
    assert(le_ld32(m + w0 + 0x128u) == 5u);
    assert(le_ld32(m + w0 + 0x124u) == 0u);
    assert(le_ld64(m + w0_ring + 0x00u) == (uint64_t)jq_cb8);
    assert(le_ld64(m + w0_ring + 0x08u) == (uint64_t)jq_s11);
    assert(le_ld64(m + w0_ring + 0x10u) == (uint64_t)jq8);
    assert(le_ld64(m + w0_ring + 0x18u) == (uint64_t)jq9);
    assert(le_ld64(m + w0_ring + 0x20u) == (uint64_t)jq10);
    // jq8, jq9, jq10 MUST keep core_mask |= 0x5u (actually 0x7u since w1 also pushed) AND +0x64u == 1u!
    assert((le_ld32(m + jq8  + 0x20u) & 0x7u) == 0x7u && le_ld32(m + jq8  + 0x64u) == 1u);
    assert((le_ld32(m + jq9  + 0x20u) & 0x7u) == 0x7u && le_ld32(m + jq9  + 0x64u) == 1u);
    assert((le_ld32(m + jq10 + 0x20u) & 0x7u) == 0x7u && le_ld32(m + jq10 + 0x64u) == 1u);
    // w2 ring MUST prioritize [Large #1 (jq8), Middle (jq9), cb8, Small (jq10), Stage 11]!
    assert(le_ld32(m + w2 + 0x128u) == 5u);
    assert(le_ld64(m + w2_ring + 0x00u) == (uint64_t)jq8);
    assert(le_ld64(m + w2_ring + 0x08u) == (uint64_t)jq9);

    // 4B: Verify t22_model_item_parallel_weight for FieldMap (0x01667700) & WorldField (0x01760550)
    //     counts visible nodes (bit6 0x40) instead of shattering runs[] at raw mCount > 64!
    uint32_t fw_base   = 0x04000000u; // strictly >= GUEST_LO (0x03200000) inside SAN_ARENA_SIZE
    uint32_t model_va  = fw_base + 0x0000u;
    uint32_t vt_va     = fw_base + 0x0300u;
    uint32_t cb_base   = fw_base + 0x0400u;
    uint32_t cb_vt     = fw_base + 0x0A00u;
    uint32_t obj_va    = fw_base + 0x0B00u;
    uint32_t res_va    = fw_base + 0x0C00u;
    uint32_t x21_va    = fw_base + 0x1000u;
    uint32_t nodes_va  = fw_base + 0x2000u;
    memset(m + fw_base, 0, 0x20000u);

    le_st64(m + model_va + 0x00u, vt_va);
    le_st64(m + vt_va + 0x68u, 0x02ADBA50ull);
    le_st64(m + model_va + 0x08u, obj_va);
    le_st64(m + obj_va + 0x70u, res_va);
    le_st32(m + res_va + 0x04u, 0u);
    le_st64(m + model_va + 0x278u, cb_base);
    uint32_t cb_obj = cb_base + 8u;
    le_st64(m + cb_obj, cb_vt);

    // FieldMap (0x01667700): 200 raw nodes, 20 visible (bit6 at node+0x18), link_off=0x00
    le_st64(m + cb_vt, 0x01667700ull);
    le_st32(m + cb_obj + 0x488u, 1u);
    le_st64(m + cb_obj + 0x490u, x21_va);
    for (uint32_t li = 0u; li < 3u; li++) {
        uint32_t lv = x21_va + 0x20u + li * 0x18u;
        le_st64(m + lv + 0x08u, lv); // empty sentinel
    }
    {
        uint32_t lv = x21_va + 0x20u;
        le_st32(m + lv + 0x10u, 200u);
        le_st32(m + lv + 0x14u, 0u); // link_off = 0
        le_st64(m + lv + 0x08u, nodes_va);
        for (uint32_t i = 0u; i < 200u; i++) {
            uint32_t n = nodes_va + i * 0x40u;
            uint64_t nxt = (i + 1u < 200u) ? (uint64_t)(nodes_va + (i + 1u) * 0x40u) : (uint64_t)lv;
            le_st64(m + n + 0x08u, nxt);
            le_st8(m + n + 0x18u, (i < 20u) ? 0x40u : 0x00u);
        }
        assert(t22_model_item_parallel_weight(m, model_va, 0u) == (1u + (20u >> 2)));
        // Mark 140 visible (> 128) -> returns 0u so huge bucket runs standalone ActiveList SMP!
        for (uint32_t i = 0u; i < 140u; i++) {
            le_st8(m + nodes_va + i * 0x40u + 0x18u, 0x40u);
        }
        assert(t22_model_item_parallel_weight(m, model_va, 0u) == 0u);
    }

    // WorldField (0x01760550): 180 raw nodes, 24 visible (bit6 at node+0x28), link_off=0x10
    le_st64(m + cb_vt, 0x01760550ull);
    le_st32(m + cb_obj + 0x10u, 1u);
    le_st64(m + cb_obj + 0x18u, x21_va);
    {
        uint32_t lv = x21_va + 0x20u;
        le_st32(m + lv + 0x10u, 180u);
        le_st32(m + lv + 0x14u, 0x10u); // link_off = 0x10
        le_st64(m + lv + 0x08u, nodes_va + 0x10u);
        for (uint32_t i = 0u; i < 180u; i++) {
            uint32_t n = nodes_va + i * 0x40u;
            uint64_t nxt = (i + 1u < 180u) ? (uint64_t)(nodes_va + (i + 1u) * 0x40u + 0x10u) : (uint64_t)lv;
            le_st64(m + n + 0x18u, nxt);
            le_st8(m + n + 0x28u, (i < 24u) ? 0x40u : 0x00u);
        }
        assert(t22_model_item_parallel_weight(m, model_va, 0u) == (1u + (24u >> 2)));
        // Pass 6 (non-bit6): raw 100 <= 128 returns non-zero; raw 180 > 128 returns 0!
        assert(t22_model_item_parallel_weight(m, model_va, 6u) == 0u);
        le_st32(m + lv + 0x10u, 100u);
        assert(t22_model_item_parallel_weight(m, model_va, 6u) == (1u + (100u >> 2)));
    }

    printf("  [PASS] Subtest 4 (Demote-Not-Strip jq8/9/10 + FieldMap/WorldField visible-node weights)\n");
}

// ============================================================================
// Subtest 5: GX2-busy Core-0 yield + Real Wii U md_min=6 / md_3way=12 (W.9)
// ============================================================================
static void test_subtest5_gx2_busy_c0_yield_and_md_recal(uint8_t *m, Cpu *cpu) {
    assert(t22_pool_ensure_init(cpu) != 0);
    T22RenderSmpPool *p = &s_t22_pool;

    uint32_t saved_skip_c1   = g_t22_skip_c1_helper;
    uint32_t saved_aud_c2    = g_t22_audren_allow_c2_coarse;
    uint32_t saved_md_min    = g_t22_md_min_shapes;
    uint32_t saved_3way_min  = g_t22_coarse_3way_min_draws;
    uint32_t saved_draws     = g_nvn_last_frame_draws;

    g_t22_skip_c1_helper         = 1u;
    g_t22_audren_allow_c2_coarse = 1u;
    g_t22_render_smp_enable      = 1u;
    g_t22_model_draw_smp_enable  = 1u;
    g_gx2_is_real_wiiu           = true;

    t22_host_store_rel32(&p->in_draw_wave, 0u);
    t22_host_store_rel32(&p->core_active_mask, 0x1u); // caller is Core 1 (sw_core=0)
    t22_host_store_rel32(&p->quarantined_mask, 0u);
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);

    // 5A-1: Baseline (gx2=0): t22_gx2_busy()==0, both Core 2 & Core 0 claimed, queue mask 0x7u
    assert(t22_gx2_busy() == 0u);
    assert(t22_render_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x6u) == 0x7u);
    assert(t22_e9a0_queue_core_mask(m, SAN_WMGR_VA, 0x7u) == 0x7u);
    {
        uint32_t cids[2] = { 99u, 99u };
        uint32_t n = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 2u, cids);
        assert(n == 2u && cids[0] == 2u && cids[1] == 1u);
        t22_host_fetch_and32(&p->core_active_mask, ~((1u << cids[0]) | (1u << cids[1])));
        t22_host_store_rel32(&p->fanout_lock, 0u);
    }

    // 5A-2: Active GX2 replay (g_gx2_replaying=1):
    //   - t22_gx2_busy() != 0u
    //   - ALL 4 claimers yield Core 0 (sw_core=1) while STILL claiming Core 2 (sw_core=2)
    //     both when audren=0 and when audren=1!
    //   - WorkerMgr masks return 0x5u (Core 1 + Core 2 ONLY, masking Core 0 bit 0x2u).
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    assert(t22_gx2_busy() != 0u);
    assert(t22_render_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x6u) == 0x5u);
    assert(t22_e9a0_queue_core_mask(m, SAN_WMGR_VA, 0x7u) == 0x5u);
    for (uint32_t aud = 0u; aud <= 1u; aud++) {
        __atomic_store_n(&g_audren_active, aud, __ATOMIC_RELEASE);

        uint32_t mask = t22_claim_idle_helpers(m, 0u);
        assert(mask == (1u << 2));
        t22_host_fetch_and32(&p->core_active_mask, ~mask);

        uint32_t cids[2] = { 99u, 99u };
        uint32_t nc = t22_claim_coarse_helpers(m, 0u, SAN_POOL_VA, 2u, cids, false);
        assert(nc == 1u && cids[0] == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cids[0]));

        cids[0] = 99u; cids[1] = 99u;
        uint32_t nm = t22_try_claim_md_helpers(m, 0u, SAN_POOL_VA, 2u, cids);
        assert(nm == 1u && cids[0] == 2u);
        assert(t22_try_claim_second_md_helper(m, 0u, SAN_POOL_VA, 2u) == 0xffffffffu);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << cids[0]));
        t22_host_store_rel32(&p->fanout_lock, 0u);

        uint32_t ex = t22_try_claim_second_md_helper(m, 0u, SAN_POOL_VA, 1u);
        assert(ex == 2u);
        t22_host_fetch_and32(&p->core_active_mask, ~(1u << ex));
    }
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);

    // 5A-3: Real multi-threaded ActiveList fanout under g_gx2_replaying=1:
    //       Core 1 + Core 2 execute 100% of items bit-identically with ZERO Core 0 activity!
    uint32_t io_dl_all      = 0xffffffffu;
    uint32_t io_sort_key    = 0x1000u;
    uint32_t io_caller_slot = 0u;
    uint32_t io_helper_slot = 0u;
    uint32_t io_prev_sz     = 0u;
    T22ActiveCoarseCtx *act = &p->active_coarse[0];
    memset(act, 0, sizeof(*act));
    act->owner_cpu      = (uintptr_t)cpu;
    act->md_active      = 0u;
    act->display        = SAN_DISPLAY_VA;
    act->draw_ctx       = SAN_DRAW_CTX_VA;
    act->layer          = SAN_LAYER_VA;
    act->dl_pool_va     = SAN_POOL_VA;
    act->dl_name_va     = SAN_DL_NAME_VA;
    act->step_name_va   = SAN_STEP_NAME_VA;
    act->max_sort_key   = 0x10FFu;
    act->io_dl_all      = &io_dl_all;
    act->io_sort_key    = &io_sort_key;
    act->io_caller_slot = &io_caller_slot;
    act->io_helper_slot = &io_helper_slot;
    act->io_prev_sz     = &io_prev_sz;

    uint32_t nodes[64];
    for (uint32_t i = 0u; i < 64u; i++) nodes[i] = i + 1u;

    __atomic_store_n(&s_arena_collisions, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[0], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[1], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_al_core_items[2], 0u, __ATOMIC_RELEASE);

    for (uint32_t iter = 0u; iter < 16u; iter++) {
        __atomic_store_n(&s_dl_alloc_seq, 0u, __ATOMIC_RELEASE);
        le_st32(m + SAN_DISPLAY_VA + 0xC28u, 0u);
        le_st32(m + SAN_POOL_VA + 0x80u, 0u);
        for (uint32_t cid = 0u; cid < 3u; cid++) {
            le_st32(m + SAN_POOL_VA + cid * 0x28u + 0x98u, 0u);
        }
        io_sort_key    = 0x1000u;
        io_caller_slot = 1u;
        io_helper_slot = 0u;
        io_prev_sz     = 0u;
        memset(m + SAN_DRAW_CTX_VA, 0, 0x1B0u);
        cpu->x[0] = (uint64_t)SAN_POOL_VA;
        cpu->x[1] = (uint64_t)SAN_DRAW_CTX_VA;
        cpu->x[2] = (uint64_t)SAN_DL_NAME_VA;
        cpu->x[3] = (uint64_t)SAN_STEP_NAME_VA;
        cpu->x[4] = (uint64_t)io_sort_key;
        cpu->pc   = 0x02A29B80ull;
        s_sim_dispatch(cpu);
        io_dl_all = (uint32_t)cpu->x[0];
        assert(io_dl_all != 0xffffffffu);

        int ran_smp = t22_try_active_list_smp(cpu, 0x00800000u, SAN_DRAW_CTX_VA,
                                              nodes, 64u, 0u, san_al_exec_slice);
        assert(ran_smp == 1);

        if (io_dl_all != 0xffffffffu) {
            cpu->x[0] = (uint64_t)SAN_POOL_VA;
            cpu->x[1] = (uint64_t)io_dl_all;
            cpu->pc   = 0x02A29D10ull;
            s_sim_dispatch(cpu);
            uint64_t rem_dl = cpu->x[0];
            if (rem_dl != 0ull && (le_ld8(m + (uint32_t)rem_dl + 0x258u) & 1u) != 0u) {
                t22_commit_dl_ordered(cpu, SAN_DISPLAY_VA, SAN_LAYER_VA, rem_dl);
            }
            io_dl_all = 0xffffffffu;
        }
        uint32_t n_dls = le_ld32(m + SAN_DISPLAY_VA + 0xC28u);
        uint32_t total_got = 0u;
        for (uint32_t di = 0u; di < n_dls; di++) {
            uint32_t dl  = le_ld32(m + SAN_DL_ARR_VA + (di << 3));
            uint32_t buf = le_ld32(m + dl + 0x08u);
            uint32_t nw  = le_ld32(m + dl + 0x0Cu);
            for (uint32_t w = 0u; w < nw; w++) {
                assert(le_ld32(m + buf + w * 4u) == (0xB2000000u | (total_got + 1u)));
                total_got++;
            }
        }
        assert(total_got == 64u);
    }
    uint32_t busy_c0 = __atomic_load_n(&s_al_core_items[1], __ATOMIC_ACQUIRE);
    uint32_t busy_c2 = __atomic_load_n(&s_al_core_items[2], __ATOMIC_ACQUIRE);
    assert(__atomic_load_n(&s_arena_collisions, __ATOMIC_ACQUIRE) == 0u);
    assert(busy_c0 == 0u); // Core 0 MUST stay 100% yielded while GX2 is replaying!
    assert(busy_c2 > 0u);  // Core 2 MUST cover draws seamlessly with Core 1!

    // 5A-4: Clearing g_gx2_replaying immediately restores Core 0!
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    assert(t22_gx2_busy() == 0u);

    // 5B: Real Wii U md_min=6u / md_3way_min=12u (W.9) via t22_try_parallel_model_draw()!
    uint32_t md_base   = 0x00A00000u;
    uint32_t scene_va  = md_base + 0x0000u;
    uint32_t view_va   = md_base + 0x0800u;
    uint32_t sc_vt     = md_base + 0x1000u;
    uint32_t cb_vt     = md_base + 0x1040u;
    uint32_t arg_va    = md_base + 0x1100u;
    uint32_t list_va   = md_base + 0x1200u;
    uint32_t ring_got  = md_base + 0x1300u;
    uint32_t ring_obj  = md_base + 0x1400u;
    uint32_t empty_ptr = md_base + 0x1500u;
    uint32_t empty_str = md_base + 0x1540u;
    uint32_t ss_vt_src = md_base + 0x1580u;
    uint32_t items_va  = md_base + 0x2000u;
    uint32_t item_pool = md_base + 0x3000u;
    uint32_t mod_vt    = md_base + 0x4000u;
    uint32_t mod_pool  = md_base + 0x5000u;
    memset(m + md_base, 0, 0x10000u);

    le_st64(m + 0x0431a7b0u, (uint64_t)ring_got);
    le_st64(m + ring_got,    (uint64_t)ring_obj);
    le_st64(m + 0x042d07a8u, (uint64_t)empty_ptr);
    le_st64(m + empty_ptr + 0x08u, (uint64_t)empty_str);
    le_st64(m + 0x042d0668u, (uint64_t)ss_vt_src);
    le_st64(m + 0x04318850u, 0ull);
    le_st64(m + 0x04318848u, 0ull);

    le_st32(m + scene_va + 0x10u, 1u);
    le_st64(m + scene_va + 0x18u, (uint64_t)view_va);
    le_st64(m + scene_va + 0x360u, (uint64_t)sc_vt);
    le_st64(m + sc_vt    + 0x10u,  0x02AE3C20ull); // fast-path no-op callback
    le_st64(m + arg_va   + 0x10u,  (uint64_t)list_va);
    le_st32(m + arg_va   + 0x18u,  1u);            // w3 mask
    le_st32(m + arg_va   + 0x2cu,  0xffffu);       // no submesh filter
    le_st64(m + arg_va   + 0x48u,  (uint64_t)cb_vt);
    le_st64(m + cb_vt    + 0x10u,  0x02AE3C20ull); // fast-path no-op callback
    le_st32(m + list_va  + 0x1cu,  1u);            // list mask matches w3
    le_st64(m + list_va  + 0x28u,  (uint64_t)items_va);
    le_st64(m + mod_vt   + 0x68u,  0x02AE7B10ull); // ModelUnit::draw (parallel weight = 1u)

    for (uint32_t i = 0u; i < 24u; i++) {
        uint32_t item = item_pool + i * 0x40u;
        uint32_t mod  = mod_pool  + i * 0x40u;
        le_st64(m + mod, (uint64_t)mod_vt);
        le_st64(m + item + 0x00u, (uint64_t)mod);
        le_st32(m + item + 0x08u, 1u);    // mask matches w3
        le_st8(m  + item + 0x14u, 0xffu); // skip applyMaterialState
        le_st8(m  + item + 0x15u, 0u);    // render_mode = 0
        le_st64(m + items_va + (i << 3), (uint64_t)item);
    }

    g_t22_md_min_shapes          = 12u;
    g_t22_coarse_3way_min_draws  = 120u;
    g_nvn_last_frame_draws       = 600u;
    __atomic_store_n(&s_md_core_items[0], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_md_core_items[1], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_md_core_items[2], 0u, __ATOMIC_RELEASE);

    const uint32_t test_counts[4]     = { 5u, 6u, 11u, 12u };
    const int      expect_split[4]    = { 0,  1,  1,   1   };
    const uint32_t expect_3way_inc[4] = { 0u, 0u, 0u,  1u  };

    for (uint32_t ti = 0u; ti < 4u; ti++) {
        uint32_t cnt = test_counts[ti];
        t22_host_store_rel32(&p->r2_frame_extra_dls, 0u);
        __atomic_store_n(&s_dl_alloc_seq, 0u, __ATOMIC_RELEASE);
        le_st32(m + SAN_DISPLAY_VA + 0xC28u, 0u);
        le_st32(m + SAN_POOL_VA + 0x80u, 0u);
        for (uint32_t cid = 0u; cid < 3u; cid++) {
            le_st32(m + SAN_POOL_VA + cid * 0x28u + 0x98u, 0u);
        }
        io_sort_key    = 0x1000u;
        io_caller_slot = 1u;
        io_helper_slot = 0u;
        io_prev_sz     = 0u;
        memset(m + SAN_DRAW_CTX_VA, 0, 0x1B0u);
        cpu->x[0] = (uint64_t)SAN_POOL_VA;
        cpu->x[1] = (uint64_t)SAN_DRAW_CTX_VA;
        cpu->x[2] = (uint64_t)SAN_DL_NAME_VA;
        cpu->x[3] = (uint64_t)SAN_STEP_NAME_VA;
        cpu->x[4] = (uint64_t)io_sort_key;
        cpu->pc   = 0x02A29B80ull;
        s_sim_dispatch(cpu);
        io_dl_all = (uint32_t)cpu->x[0];
        assert(io_dl_all != 0xffffffffu);

        le_st32(m + list_va + 0x3cu, cnt);
        uint32_t splits_before = p->stat_md_splits;
        uint32_t w3_before     = p->stat_md_3way_splits;

        int ran = t22_try_parallel_model_draw(cpu, scene_va, SAN_DRAW_CTX_VA, arg_va);
        assert(ran == expect_split[ti]);

        if (io_dl_all != 0xffffffffu) {
            cpu->x[0] = (uint64_t)SAN_POOL_VA;
            cpu->x[1] = (uint64_t)io_dl_all;
            cpu->pc   = 0x02A29D10ull;
            s_sim_dispatch(cpu);
            uint64_t rem_dl = cpu->x[0];
            if (rem_dl != 0ull && (le_ld8(m + (uint32_t)rem_dl + 0x258u) & 1u) != 0u) {
                t22_commit_dl_ordered(cpu, SAN_DISPLAY_VA, SAN_LAYER_VA, rem_dl);
            }
            io_dl_all = 0xffffffffu;
        }

        if (expect_split[ti] != 0) {
            assert(p->stat_md_splits == splits_before + 1u);
            assert(p->stat_md_3way_splits == w3_before + expect_3way_inc[ti]);
            // Verify exact ordered model draw output across committed DLs
            uint32_t n_dls = le_ld32(m + SAN_DISPLAY_VA + 0xC28u);
            uint32_t got   = 0u;
            for (uint32_t di = 0u; di < n_dls; di++) {
                uint32_t dl  = le_ld32(m + SAN_DL_ARR_VA + (di << 3));
                uint32_t buf = le_ld32(m + dl + 0x08u);
                uint32_t nw  = le_ld32(m + dl + 0x0Cu);
                for (uint32_t w = 0u; w < nw; w++) {
                    assert(le_ld32(m + buf + w * 4u) == (mod_pool + got * 0x40u));
                    got++;
                }
            }
            assert(got == cnt);
        } else {
            assert(p->stat_md_splits == splits_before);
            assert(p->stat_md_3way_splits == w3_before);
        }
    }

    memset(act, 0, sizeof(*act));
    t22_host_store_rel32(&p->core_active_mask, 0u);
    g_t22_skip_c1_helper         = saved_skip_c1;
    g_t22_audren_allow_c2_coarse = saved_aud_c2;
    g_t22_md_min_shapes          = saved_md_min;
    g_t22_coarse_3way_min_draws  = saved_3way_min;
    g_nvn_last_frame_draws       = saved_draws;

    game_hot_hle_t22_render_smp_shutdown();
    assert(t22_host_load_acq32(&p->init_state) == 0u);

    printf("  [PASS] Subtest 5 (GX2-busy C0 yield [c0=%u,c2=%u] + Real Wii U md_min=6/md_3way=12)\n",
           (unsigned)busy_c0, (unsigned)busy_c2);
}

// ============================================================================
// Subtest 6: Quarantine / Busy-Helper Core Routing Hard Invariant (Tent-exit
//            draws=25 < 48 deadlock fix), Clean Quarantine Reap (done_gen /
//            exited), Unwind-Safe Arena Acquire, & Self-Healing Wakeup Nudge
// ============================================================================
static void test_subtest6_quarantine_routing_and_reap(uint8_t *m, Cpu *cpu) {
    T22RenderSmpPool *p = &s_t22_pool;
    // Helper threads are joined after Subtest 5, so mutating boot-constant g_gx2_is_real_wiiu
    // during 6A is 100% TSan-disjoint from helper threads!
    assert(t22_host_load_acq32(&p->init_state) == 0u);

    // Ensure guest WorkerMgr + sead::CoreInfo::sCoreIdMask ([0x04319908]) are valid
    const uint32_t core_mask_slot_va = 0x00718000u;
    memset(m + SAN_WMGR_VA, 0, 0x100u);
    le_st32(m + SAN_WMGR_VA + 0x68u, 3u); // num_workers >= 3
    le_st8(m + SAN_WMGR_VA + 0x8Cu, 0u);
    le_st8(m + SAN_WMGR_VA + 0x8Du, 0u);
    le_st64(m + 0x04319908u, (uint64_t)core_mask_slot_va);
    le_st32(m + core_mask_slot_va, 0x7u);

    uint32_t saved_smp      = g_t22_render_smp_enable;
    uint32_t saved_defer    = g_t22_defer_c0_middle;
    uint32_t saved_coarse   = g_t22_stage8_coarse_layers;
    uint32_t saved_min_d    = g_t22_stage8_isolate_min_draws;
    uint32_t saved_draws    = g_nvn_last_frame_draws;
    uint64_t saved_timeout  = g_t22_helper_timeout_ns;

    g_t22_render_smp_enable        = 1u;
    g_t22_defer_c0_middle          = 1u;
    g_t22_stage8_coarse_layers     = 0u;
    g_t22_stage8_isolate_min_draws = 48u;
    g_nvn_last_frame_draws         = 25u; // Tent-exit low-draw frame (< 48!)
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    // 6A: Quarantine helper 1 (sw_core=1, bit 0x2) AND set core_active_mask bit 0x2
    //     at draws=25 (< 48) on BOTH Cemu (!real_wiiu) and Real Wii U (real_wiiu).
    //     Verify EVERY WorkerMgr render-queue router NEVER returns bit 0x2!
    T22HelperSlot *h1 = &p->helpers[1];
    T22HelperSlot *h2 = &p->helpers[2];
    h1->helper_idx = 1u;
    t22_host_store_rel32(&h1->exited, 0u);
    t22_host_store_rel32(&h1->sleeping, 0u);
    t22_host_store_rel32(&h1->done_gen, 10u);
    uint32_t fake_want = 110u;

    t22_host_store_rel32(&p->core_active_mask, 0x2u);
    t22_quarantine_helper(p, h1, fake_want);
    assert((t22_host_load_acq32(&p->quarantined_mask) & 0x2u) == 0x2u);

    for (int rw = 0; rw <= 1; rw++) {
        g_gx2_is_real_wiiu = (rw != 0);

        // 1. t22_render_queue_core_mask (normal widened AND stock_mask fallback)
        uint32_t m_q = t22_render_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x6u);
        assert((m_q & 0x2u) == 0u && m_q == 0x5u);

        g_t22_render_smp_enable = 0u; // forces fallback to stock_mask=0x2u -> MUST clamp to 0x1u!
        uint32_t m_fb = t22_render_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x2u);
        assert((m_fb & 0x2u) == 0u && m_fb == 0x1u);
        g_t22_render_smp_enable = 1u;

        // 2. t22_render_large_queue_core_mask at draws=25 (< 48)
        uint32_t m_lg = t22_render_large_queue_core_mask(
            m, SAN_WMGR_VA, 0x7u, 0x6u, SAN_RENDERER_VA + 0x1A8u, 2u);
        assert((m_lg & 0x2u) == 0u && m_lg == 0x5u);

        // 3. t22_render_middle_queue_core_mask (Middle & Small) at draws=25 (< 48)
        uint32_t m_mid = t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0);
        uint32_t m_sml = t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 1);
        assert((m_mid & 0x2u) == 0u && m_mid == 0x5u);
        assert((m_sml & 0x2u) == 0u && m_sml == 0x5u);

        // 4. t22_e9a0_queue_core_mask
        uint32_t m_e9 = t22_e9a0_queue_core_mask(m, SAN_WMGR_VA, 0x7u);
        assert((m_e9 & 0x2u) == 0u && m_e9 == 0x5u);

        // 5. t22_push_job_queue (x3=0x7u -> 0x5u, x3=0x2u -> 0x1u)
        cpu->x[3] = 0x7ull;
        t22_push_job_queue(cpu, 0x02b4d42cull);
        assert(__atomic_load_n(&s_last_push_jq_mask, __ATOMIC_ACQUIRE) == 0x5u);
        cpu->x[3] = 0x2ull;
        t22_push_job_queue(cpu, 0x02b4d42cull);
        assert(__atomic_load_n(&s_last_push_jq_mask, __ATOMIC_ACQUIRE) == 0x1u);

        // 6. t22_stage11_mask_global_begin at draws=25 (< 48) masks [0x04319908] AND push_override!
        T22Gx2MaskGuard guard;
        le_st32(m + core_mask_slot_va, 0x7u);
        __atomic_store_n(&s_mock_jq_push_override, 0u, __ATOMIC_RELEASE);
        t22_stage11_mask_global_begin(m, SAN_WMGR_VA, 2u, &guard);
        assert((le_ld32(m + core_mask_slot_va) & 0x2u) == 0u);
        assert(le_ld32(m + core_mask_slot_va) == 0x5u);
        assert(__atomic_load_n(&s_mock_jq_push_override, __ATOMIC_ACQUIRE) == 0x5u);
        t22_gx2_mask_global_end(m, &guard);
        assert(le_ld32(m + core_mask_slot_va) == 0x7u);
        assert(__atomic_load_n(&s_mock_jq_push_override, __ATOMIC_ACQUIRE) == 0u);
    }

    // Both helper 1 (0x2) AND helper 2 (0x4) busy -> MUST clamp cleanly to 0x1u (never 0x0)!
    t22_host_fetch_or32(&p->core_active_mask, 0x4u);
    assert(t22_render_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x6u) == 0x1u);
    assert(t22_render_large_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x6u, SAN_RENDERER_VA + 0x1A8u, 2u) == 0x1u);
    assert(t22_render_middle_queue_core_mask(m, SAN_WMGR_VA, 0x7u, 0x1u, 2u, 0) == 0x1u);
    t22_host_fetch_and32(&p->core_active_mask, ~0x4u);

    // 6B-1: Direct reap when done_gen reaches in_flight_gen clears BOTH quarantined_mask & core_active_mask!
    t22_host_store_rel32(&h1->done_gen, fake_want);
    assert(t22_reap_quarantined_helpers_slow(p) == 0u);
    assert(t22_host_load_acq32(&p->quarantined_mask) == 0u);
    assert((t22_host_load_acq32(&p->core_active_mask) & 0x2u) == 0u);
    assert(t22_host_load_acq32(&h1->in_flight) == 0u);

    // Start live helper pool with stable g_gx2_is_real_wiiu = false for 6D self-healing nudge tests!
    g_gx2_is_real_wiiu = false;
    assert(t22_pool_ensure_init(cpu) != 0);

    // 6D-1: Live self-healing wakeup nudge in t22_wait_helper_done_slow (simulated missed wakeup!)
    t22_host_store_rel32(&p->in_layer_fanout, 0u);
    g_t22_helper_timeout_ns = 500000000ull; // 500 ms ceiling
    while (t22_host_load_acq32(&h1->sleeping) == 0u) {
        wiiu_sleep_ns(100000ull);
    }
    {
        DoneCvJobCtx nudge_job;
        memset(&nudge_job, 0, sizeof(nudge_job));
        nudge_job.expected_val = 0xCAFEBABEu;
        p->mem            = m;
        p->fpcr           = 0ull;
        p->caller_tp_va   = SAN_TP_VA;
        p->sead_core_slot = SAN_TLS_SLOT_IDX;
        p->job_mode       = T22_JOB_STAGE0_C2;
        p->s0_fn          = san_done_cv_job_fn;
        p->s0_arg         = &nudge_job;
        p->s0_ran         = 0u;

        uint32_t want = t22_host_load_acq32(&h1->work_gen) + 1u;
        // Deliberately publish work_gen WITHOUT broadcasting h1->cv -> t22_wait_helper_done_slow MUST self-heal!
        (void)t22_host_xchg32(&h1->work_gen, want);
        int ok = t22_wait_helper_done(p, h1, want);
        assert(ok == 1);
        assert(nudge_job.written_val == 0xCAFEBABEu);
    }

    // 6D-2: Live self-healing wakeup nudge in t22_reap_quarantined_helpers_slow!
    while (t22_host_load_acq32(&h1->sleeping) == 0u) {
        wiiu_sleep_ns(100000ull);
    }
    {
        DoneCvJobCtx reap_job;
        memset(&reap_job, 0, sizeof(reap_job));
        reap_job.expected_val = 0x12345678u;
        p->mem            = m;
        p->fpcr           = 0ull;
        p->caller_tp_va   = SAN_TP_VA;
        p->sead_core_slot = SAN_TLS_SLOT_IDX;
        p->job_mode       = T22_JOB_STAGE0_C2;
        p->s0_fn          = san_done_cv_job_fn;
        p->s0_arg         = &reap_job;
        p->s0_ran         = 0u;

        uint32_t want = t22_host_load_acq32(&h1->work_gen) + 1u;
        // Deliberately publish work_gen WITHOUT waking h1->cv and quarantine h1!
        (void)t22_host_xchg32(&h1->work_gen, want);
        t22_host_fetch_or32(&p->core_active_mask, 0x2u);
        t22_quarantine_helper(p, h1, want);
        assert((t22_host_load_acq32(&p->quarantined_mask) & 0x2u) == 0x2u);

        // Poll t22_reap_quarantined_helpers_slow: first nudges sleeping h1->cv via trylock,
        // then once done_gen == in_flight_gen clears BOTH quarantined_mask and core_active_mask!
        uint32_t rem = 0x2u;
        for (uint32_t tries = 0u; tries < 500u && rem != 0u; tries++) {
            rem = t22_reap_quarantined_helpers_slow(p);
            if (rem != 0u) {
                wiiu_sleep_ns(1000000ull); // 1 ms
            }
        }
        assert(rem == 0u);
        assert(t22_host_load_acq32(&p->quarantined_mask) == 0u);
        assert((t22_host_load_acq32(&p->core_active_mask) & 0x2u) == 0u);
        assert(t22_host_load_acq32(&h1->in_flight) == 0u);
        assert(reap_job.written_val == 0x12345678u);
    }

    // Shutdown live helpers so h2->exited == 1u and we can verify clean exited-helper quarantine reap!
    game_hot_hle_t22_render_smp_shutdown();
    assert(t22_host_load_acq32(&p->init_state) == 0u);
    assert(t22_host_load_acq32(&h2->exited) != 0u);

    // 6B-2: Quarantine exited helper h2 with done_gen != in_flight_gen -> reap MUST clear both masks!
    {
        uint32_t stale_want = t22_host_load_acq32(&h2->done_gen) + 77u;
        t22_host_store_rel32(&p->core_active_mask, 0x4u);
        t22_quarantine_helper(p, h2, stale_want);
        assert(t22_host_load_acq32(&p->quarantined_mask) == 0x4u);
        uint32_t rem = t22_reap_quarantined_helpers_slow(p);
        assert(rem == 0u);
        assert(t22_host_load_acq32(&p->quarantined_mask) == 0u);
        assert((t22_host_load_acq32(&p->core_active_mask) & 0x4u) == 0u);
        assert(t22_host_load_acq32(&h2->in_flight) == 0u);
    }

    // 6C: t22_core_arena_acquire MUST exit immediately when g_rt_unwind != 0 (no shutdown stall!)
    {
        t22_host_store_rel32(&p->core_active_mask, 0x2u);
        p->core_owner_cpu[1]   = 0u;
        p->core_owner_depth[1] = 0u;
        __atomic_store_n(&g_rt_unwind, 1, __ATOMIC_RELEASE);
        t22_core_arena_acquire(cpu, 1u);
        assert(p->core_owner_depth[1] == 0u);
        t22_core_arena_release(1u); // depth==0 -> must NOT clear another owner's bit
        assert((t22_host_load_acq32(&p->core_active_mask) & 0x2u) == 0x2u);
        __atomic_store_n(&g_rt_unwind, 0, __ATOMIC_RELEASE);
        t22_host_store_rel32(&p->core_active_mask, 0u);
    }

    g_t22_render_smp_enable        = saved_smp;
    g_t22_defer_c0_middle          = saved_defer;
    g_t22_stage8_coarse_layers     = saved_coarse;
    g_t22_stage8_isolate_min_draws = saved_min_d;
    g_nvn_last_frame_draws         = saved_draws;
    g_t22_helper_timeout_ns        = saved_timeout;
    g_gx2_is_real_wiiu             = false;

    printf("  [PASS] Subtest 6 (Quarantine draws=25 routing invariant + done/exit reap + self-heal nudge + unwind exit)\n");
}

int main(void) {
    uint8_t *m = (uint8_t *)calloc(1, SAN_ARENA_SIZE);
    assert(m != NULL);
    g_guest_base       = m;
    g_guest_arena      = m;
    g_guest_arena_size = SAN_ARENA_SIZE;

    Cpu cpu;
    san_init_guest_env(m, &cpu);

    printf("test_t22_render_smp (Wave W.6 + W.10 + Cemu Dekker/Quarantine TSan/ASan/UBSan suite):\n");
    test_subtest1_done_cv_and_shutdown(m, &cpu);
    test_subtest2_audren_fallback_and_c0_chunks(m, &cpu);
    test_subtest3_stage9_middle_mask_and_ring(m);
    test_subtest4_demote_not_strip_and_field_weight(m, &cpu);
    test_subtest5_gx2_busy_c0_yield_and_md_recal(m, &cpu);
    test_subtest6_quarantine_routing_and_reap(m, &cpu);

    game_hot_hle_t22_render_smp_shutdown();
    assert(t22_host_load_acq32(&s_t22_pool.init_state) == 0u);
    free(m);

    printf("PASS: test_t22_render_smp (all 6 subtests clean)\n");
    return 0;
}
