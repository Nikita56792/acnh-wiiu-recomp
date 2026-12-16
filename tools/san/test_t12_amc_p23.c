// Wave W.6 TSan / ASan / UBSan Multi-Threaded Concurrency Verification for t12_sys.c:
//   - Win #4: Untimed wiiu_cond_wait() + game_hot_hle_t12_sys_signal_stop() clean unwind (0 hangs)
//   - Win #5: Strict 2-way Core-0 fallback (c0_micro_gate) for t12_amc_try_fanout_cloth_insts()
//             strictly under in_sz1_grp!=0 when Core 2 is preempted by AudRen (g_audren_active=1),
//             refusing c0_micro_gate when in_sz1_grp==0 to enforce t17_cloth.c's 2-slot scratch
//             invariant (max <= 2 concurrent threads), plus wseq-bumping c2_p23_gate abort-reopen,
//             instant GX2 bailout, and Havok TLS distinctness checks
//   - Win #6: Real Wii U Phase-1 Core-0 light-before-heavy ordering (mutex-free back-- first)
#define _POSIX_C_SOURCE 200809L
#define T12_SYS_HOST_HAS_STRONG_SYNC 1
#define ACNH_PERF_HOOKS_TEST 1

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cpu.h"
#include "guest_mem.h"
#include "kernel.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"

// ---- Real POSIX pthread platform backend (exercises untimed wiiu_cond_wait directly!) ----
struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(WiiuMutex));
    assert(m != NULL);
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_lock(WiiuMutex *m)    { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m)  { pthread_mutex_unlock(&m->m); }
bool wiiu_mutex_trylock(WiiuMutex *m) { return pthread_mutex_trylock(&m->m) == 0; }

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(WiiuCond));
    assert(cv != NULL);
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_signal(WiiuCond *cv)    { pthread_cond_signal(&cv->c); }
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
void wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    pthread_cond_wait(&cv->c, &m->m);
}
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

static _Thread_local int s_sim_core = 1;
void wiiu_thread_yield(void) { sched_yield(); }
uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }
int wiiu_current_core(void) { return s_sim_core; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return (uint32_t)s_sim_core; }
uint64_t rt_ticks(void) { return wiiu_time_ns(); }
KThread *kernel_current_thread(void) { return NULL; }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) {
    (void)pc; (void)fn; (void)name;
}

static pthread_mutex_t s_atomic_locks[64];
static pthread_once_t  s_atomic_once = PTHREAD_ONCE_INIT;
static void init_atomic_locks(void) {
    for (int i = 0; i < 64; i++) {
        pthread_mutex_init(&s_atomic_locks[i], NULL);
    }
}
void wiiu_atomic_lock(uint32_t bucket) {
    pthread_once(&s_atomic_once, init_atomic_locks);
    pthread_mutex_lock(&s_atomic_locks[bucket & 63u]);
}
void wiiu_atomic_unlock(uint32_t bucket) {
    pthread_mutex_unlock(&s_atomic_locks[bucket & 63u]);
}

// ---- Shared runtime globals & stubs required by game_hot_hle_t12_sys.c ----
uint8_t *g_guest_base = NULL;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying    = 0u;
volatile uint32_t g_audren_active    = 0u;
bool              g_gx2_is_real_wiiu = false;
volatile int      g_rt_unwind        = 0;

static volatile uint32_t s_unwind_hits = 0u;
void rt_unwind_point(void) {
    __atomic_fetch_add(&s_unwind_hits, 1u, __ATOMIC_RELAXED);
}

uint64_t ldx32(Cpu *c, uint64_t a) { return (uint64_t)le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    wiiu_atomic_unlock(b);
    return 0u;
}
uint64_t lda8(Cpu *c, uint64_t a) {
    return (uint64_t)__atomic_load_n(c->mem + (uint32_t)a, __ATOMIC_ACQUIRE);
}
uint64_t lda32(Cpu *c, uint64_t a) { return (uint64_t)le_ld32(c->mem + (uint32_t)a); }
void     stl32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); }
void hle_nn_os_wait_light_event(Cpu *c)   { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c) { (void)c; }
void hle_nn_os_clear_light_event(Cpu *c)  { (void)c; }
void hle_sead_cs_lock(Cpu *c)             { (void)c; }
void hle_sead_cs_unlock(Cpu *c)           { (void)c; }
void hle_sead_event_wait_timed(Cpu *c)    { (void)c; }
void hle_sead_mq_push(Cpu *c)             { (void)c; }
uint64_t smulh64(uint64_t a, uint64_t b)  { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }
void acnh_p1_prof_begin(const Cpu *c)     { (void)c; }
void acnh_p1_prof_end(uint64_t ns)        { (void)ns; }
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) { (void)worker_va; return 0u; }
void hle_game_0104a1d0_stub(Cpu *c)       { (void)c; }
void hle_game_029b7460(Cpu *c)            { (void)c; }
void hle_game_029b6550(Cpu *c)            { (void)c; }
void hle_game_029b64d0(Cpu *c)            { (void)c; }
void hle_game_029b6420(Cpu *c)            { (void)c; }
void hle_game_0152c0e0(Cpu *c)            { (void)c; }
void hle_game_031ff0e0(Cpu *c)            { (void)c; }
void hle_game_019f2ad0(Cpu *c)            { (void)c; }
void hle_game_01ef8150(Cpu *c)            { (void)c; }

// ---- Mock Actor::executePhase (0x01028cb0) for Test 4 & Test 6 ----
static volatile uint32_t s_c2_actor_entered = 0u;
static volatile uint32_t s_c2_actor_release = 0u;
static volatile uint32_t s_c0_p1_steal_order[32];
static volatile uint32_t s_c0_p1_steal_cnt  = 0u;
static volatile uint32_t s_p23_c0_actors    = 0u;
static volatile uint32_t s_p23_c2_actors    = 0u;

void hle_game_01028cb0(Cpu *c) {
    uint32_t actor = (uint32_t)c->x[0];
    uint32_t phase = (uint32_t)c->x[1];
    if (phase == 1u && s_sim_core == 0) {
        uint32_t pos = __atomic_fetch_add(&s_c0_p1_steal_cnt, 1u, __ATOMIC_ACQ_REL);
        if (pos < 32u) {
            __atomic_store_n(&s_c0_p1_steal_order[pos], actor, __ATOMIC_RELEASE);
        }
        return;
    }
    if (phase == 2u && s_sim_core == 2) {
        __atomic_fetch_add(&s_p23_c2_actors, 1u, __ATOMIC_RELAXED);
        if (actor == 0x05003000u) {
            // Simulate a heavy Villager holding Core 2 BUSY while Core 1 tests Core-0 fallback!
            __atomic_store_n(&s_c2_actor_entered, 1u, __ATOMIC_RELEASE);
            while (__atomic_load_n(&s_c2_actor_release, __ATOMIC_ACQUIRE) == 0u) {
                sched_yield();
            }
        }
        return;
    }
    if (phase == 2u && s_sim_core == 0) {
        __atomic_fetch_add(&s_p23_c0_actors, 1u, __ATOMIC_RELAXED);
        return;
    }
}

void rt_dispatch(Cpu *c) {
    if (c->pc == 0x01028cb0ull) {
        hle_game_01028cb0(c);
        return;
    }
    assert(0 && "unexpected rt_dispatch target in test_t12_amc_p23");
}

// Include the REAL production TU so TSan/ASan verify the exact live code!
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#include "../../runtime/hle/game_hot_hle_t12_sys.c"
#pragma clang diagnostic pop

// ---- Test arena & Havok TLS helper ----
#define TEST_ARENA_SIZE (96u * 1024u * 1024u)
static uint8_t *s_arena = NULL;

static void setup_havok_tls(uint32_t tpidrro, uint32_t tp_va, uint32_t arr_va, uint64_t router_va) {
    le_st32(s_arena + tpidrro + 0x1f8u, tp_va);
    le_st32(s_arena + tp_va + 0x80u, arr_va); // hk_slot == 0 (at 0x04aa4094)
    le_st64(s_arena + arr_va + 0u, router_va); // hk_key == 0
}

static void init_test_arena(void) {
    s_arena = (uint8_t *)calloc(1, TEST_ARENA_SIZE);
    assert(s_arena != NULL);
    g_guest_base       = s_arena;
    g_guest_arena_size = TEST_ARENA_SIZE - GUEST_LO;

    // Havok TLS global slot & key pointer (read by t12_amc_havok_tls_ready)
    le_st32(s_arena + 0x04aa4094u, 0u);          // hk_slot = 0
    le_st32(s_arena + 0x043276f8u, 0x05000100u); // hk_key_ptr
    le_st16(s_arena + 0x05000100u, 0u);          // hk_key = 0

    // Distinct Havok TLS blocks & routers for Core 1 (Main), Core 2 (Sub0), Core 0 (Sub1)
    setup_havok_tls(0x05001000u, 0x05001200u, 0x05001400u, 0x05010001ull);
    setup_havok_tls(0x05001800u, 0x05001a00u, 0x05001c00u, 0x05020002ull);
    setup_havok_tls(0x05002000u, 0x05002200u, 0x05002400u, 0x05030003ull);
}

static void sleep_us(uint64_t us) {
    struct timespec req;
    req.tv_sec  = (time_t)(us / 1000000ull);
    req.tv_nsec = (long)((us % 1000000ull) * 1000ull);
    nanosleep(&req, NULL);
}

// ---- Micro-fanout callback proving strict 2-slot invariant (t17_cloth.c:2927) ----
typedef struct MicroBatchCtx {
    uint32_t          count;
    uint32_t          item_hits[16];     // strictly 1 writer per idx (atomic cursor -> TSan verifies!)
    volatile uint32_t active_threads;    // must NEVER exceed 2!
    volatile uint32_t max_concurrent;    // observed peak concurrency
    volatile uint32_t c1_hits;
    volatile uint32_t c2_hits;
    volatile uint32_t c0_hits;
    volatile uint32_t spin_iters;
    // Simulated 2-slot scratch array (mirrors t17_cloth.c world+0xe0 uint64_t[2] / used[2])
    volatile uint32_t slot_in_use[2];
    uint64_t          slot_buf[2];
    volatile uint32_t gx2_pulse_at_idx;  // if non-zero, Core 1 pulses GX2 mid-wave
} MicroBatchCtx;

static void micro_test_cb(Cpu *c, uint32_t idx, void *user) {
    (void)c;
    MicroBatchCtx *ctx = (MicroBatchCtx *)user;
    assert(idx < ctx->count && idx < 16u);

    uint32_t cur = __atomic_fetch_add(&ctx->active_threads, 1u, __ATOMIC_ACQ_REL) + 1u;
    assert(cur <= 2u && "CRITICAL VIOLATION: >2 threads simultaneously inside 2-slot micro-fanout!");
    uint32_t prev_max = __atomic_load_n(&ctx->max_concurrent, __ATOMIC_RELAXED);
    while (cur > prev_max &&
           !__atomic_compare_exchange_n(&ctx->max_concurrent, &prev_max, cur, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }

    // Claim one of the 2 scratch slots (must ALWAYS succeed because active_threads <= 2!)
    uint32_t my_slot = 0xffffffffu;
    for (uint32_t s = 0u; s < 2u; s++) {
        uint32_t z = 0u;
        if (__atomic_compare_exchange_n(&ctx->slot_in_use[s], &z, 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            my_slot = s;
            break;
        }
    }
    assert(my_slot < 2u && "2-slot scratch array exhausted!");

    // Write/read non-atomic scratch slot (TSan catches any 3-way race immediately!)
    ctx->slot_buf[my_slot] = ((uint64_t)idx << 32) | (uint64_t)(uint32_t)s_sim_core;
    uint32_t spins = __atomic_load_n(&ctx->spin_iters, __ATOMIC_RELAXED);
    for (uint32_t k = 0u; k < spins; k++) {
        __asm__ __volatile__("" ::: "memory");
    }
    assert(ctx->slot_buf[my_slot] == (((uint64_t)idx << 32) | (uint64_t)(uint32_t)s_sim_core));

    // Each idx is owned by a single thread via atomic c2_micro_next fetch-add (non-atomic write!)
    ctx->item_hits[idx] += 1u;

    if (s_sim_core == 1) {
        __atomic_fetch_add(&ctx->c1_hits, 1u, __ATOMIC_RELAXED);
        uint32_t pulse = __atomic_load_n(&ctx->gx2_pulse_at_idx, __ATOMIC_RELAXED);
        if (pulse != 0u && idx == pulse) {
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        }
    } else if (s_sim_core == 2) {
        __atomic_fetch_add(&ctx->c2_hits, 1u, __ATOMIC_RELAXED);
    } else if (s_sim_core == 0) {
        __atomic_fetch_add(&ctx->c0_hits, 1u, __ATOMIC_RELAXED);
    }

    __atomic_store_n(&ctx->slot_in_use[my_slot], 0u, __ATOMIC_RELEASE);
    __atomic_fetch_sub(&ctx->active_threads, 1u, __ATOMIC_ACQ_REL);
}

// ---- Persistent Worker Threads for Core 2 and Core 0 ----
typedef struct WorkerArgs {
    int               sim_core;
    uint32_t          tpidrro;
    uint32_t          frame_id;
    volatile uint32_t ready;
} WorkerArgs;

static void *p23_worker_thread(void *arg) {
    WorkerArgs *wa = (WorkerArgs *)arg;
    s_sim_core = wa->sim_core;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem     = s_arena;
    cpu.tpidrro = (uint64_t)wa->tpidrro;

    if (wa->sim_core == 2) {
        s_amc.c2_helper_tpidrro = wa->tpidrro;
        t12_host_store_rel32(&s_amc.c2_helper_active, 1u);
    } else {
        s_amc.c0_helper_tpidrro = wa->tpidrro;
        t12_host_store_rel32(&s_amc.c0_helper_active, 1u);
    }
    __atomic_store_n(&wa->ready, 1u, __ATOMIC_RELEASE);

    if (wa->sim_core == 2) {
        t12_amc_c2_work_steal_p23(&cpu, wa->frame_id);
    } else {
        t12_amc_c0_work_steal_p23(&cpu, wa->frame_id, 0u);
    }
    return NULL;
}

static void reset_amc_frame(uint32_t f_id, uint32_t in_sz1) {
    t12_amc_ensure_go_init();
    __atomic_store_n(&g_rt_unwind, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    g_gx2_last_rep_ms = 0.0f;
    g_gx2_is_real_wiiu = false;

    s_amc.frame_id              = f_id;
    s_amc.c0_wave_frame         = f_id;
    s_amc.use_groups            = 1u;
    s_amc.use_lpt               = 1u;
    s_amc.c0_dynamic_p23        = 1u;
    s_amc.c2_micro_in_progress  = 0u;
    s_amc.p23_cur_rangep        = NULL;
    s_amc.p23_cur_h_end         = 0u;
    s_amc.p23_cur_sz            = 0u;
    t12_host_store_rel32(&s_amc.c0_frame_work_ticks, 0u);
    t12_host_store_rel32(&s_amc.c0_lag_us, 0u);
    t12_host_store_rel32(&s_amc.c2_lag_us, 0u);
    t12_host_store_rel32(&s_amc.c2_helper_active, 0u);
    t12_host_store_rel32(&s_amc.c0_helper_active, 0u);
    t12_host_store_rel32(&s_amc.c0_gate, 0u);
    t12_host_store_rel32(&s_amc.c2_p23_gate, 0u);
    t12_host_store_rel32(&s_amc.c2_p23_seen_wseq, 0u);
    t12_host_store_rel32(&s_amc.c2_micro_gate, 0u);
    t12_host_store_rel32(&s_amc.c0_micro_gate, 0u);
    t12_host_store_rel32(&s_amc.c0_in_cloth_actor, 0u);
    t12_host_store_rel32(&s_amc.c2_micro_want_slot0, 0u);
    t12_host_store_rel32(&s_amc.in_sz1_grp, in_sz1);
    t12_host_store_rel32(&s_amc.p23_prelaunch_active, 0u);
    t12_host_store_rel32(&s_amc.c0_p23_done, f_id - 1u);
    t12_host_store_rel32(&s_amc.c2_p23_done, f_id - 1u);
}

static void start_p23_workers(pthread_t *th_c2, pthread_t *th_c0,
                              WorkerArgs *wa_c2, WorkerArgs *wa_c0, uint32_t f_id) {
    memset(wa_c2, 0, sizeof(*wa_c2));
    memset(wa_c0, 0, sizeof(*wa_c0));
    wa_c2->sim_core = 2; wa_c2->tpidrro = 0x05001800u; wa_c2->frame_id = f_id;
    wa_c0->sim_core = 0; wa_c0->tpidrro = 0x05002000u; wa_c0->frame_id = f_id;
    assert(pthread_create(th_c2, NULL, p23_worker_thread, wa_c2) == 0);
    assert(pthread_create(th_c0, NULL, p23_worker_thread, wa_c0) == 0);
    while (__atomic_load_n(&wa_c2->ready, __ATOMIC_ACQUIRE) == 0u ||
           __atomic_load_n(&wa_c0->ready, __ATOMIC_ACQUIRE) == 0u) {
        sched_yield();
    }
}

static void test1_and_2_c2_primary_and_c0_audren_fallback(void) {
    uint32_t f_id = 10u;
    reset_amc_frame(f_id, 1u);

    Cpu c1;
    memset(&c1, 0, sizeof(c1));
    c1.mem     = s_arena;
    c1.tpidrro = 0x05001000ull;
    s_sim_core = 1;
    g_t12_amc_grp_p2_cpu = &c1;

    pthread_t th_c2, th_c0;
    WorkerArgs wa_c2, wa_c0;
    start_p23_workers(&th_c2, &th_c0, &wa_c2, &wa_c0, f_id);

    // ---- Part A: g_audren_active = 0 -> prefers Core 2, Core 0 stays 0 ----
    uint32_t tot_c2 = 0u, tot_c0_a = 0u;
    for (uint32_t iter = 0u; iter < 150u; iter++) {
        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count      = 8u;
        ctx.spin_iters = 200u;

        assert(t12_amc_can_fanout_cloth(&c1) == 1u);
        assert(t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx) == 1u);
        for (uint32_t i = 0u; i < 8u; i++) {
            assert(ctx.item_hits[i] == 1u);
        }
        assert(ctx.max_concurrent <= 2u);
        assert(ctx.c0_hits == 0u);
        tot_c2   += ctx.c2_hits;
        tot_c0_a += ctx.c0_hits;
    }
    assert(tot_c2 > 0u && tot_c0_a == 0u);

    // ---- Part B (WIN #5): g_audren_active = 1 -> strictly 2-way Core 0 fallback! ----
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    uint32_t tot_c0_b = 0u, tot_c2_b = 0u;
    for (uint32_t iter = 0u; iter < 250u; iter++) {
        // Keep Core 0 frame work counter reset so all 250 iterations exercise fallback
        t12_host_store_rel32(&s_amc.c0_frame_work_ticks, 0u);

        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count      = 8u;
        ctx.spin_iters = 400u;

        assert(t12_amc_can_fanout_cloth(&c1) == 1u);
        assert(t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx) == 1u);
        for (uint32_t i = 0u; i < 8u; i++) {
            assert(ctx.item_hits[i] == 1u);
        }
        assert(ctx.max_concurrent <= 2u);
        assert(ctx.c2_hits == 0u);
        tot_c0_b += ctx.c0_hits;
        tot_c2_b += ctx.c2_hits;
    }
    assert(tot_c0_b > 0u && tot_c2_b == 0u);

    // ---- Part C: Mid-wave GX2 preemption bailout on Core 0 fallback ----
    for (uint32_t iter = 0u; iter < 150u; iter++) {
        t12_host_store_rel32(&s_amc.c0_frame_work_ticks, 0u);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        t12_amc_notify_gx2_idle();

        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count            = 8u;
        ctx.spin_iters       = 250u;
        ctx.gx2_pulse_at_idx = (iter & 3u) + 1u;

        uint32_t ok = t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx);
        assert(ok == 1u);
        for (uint32_t i = 0u; i < 8u; i++) {
            assert(ctx.item_hits[i] == 1u);
        }
        assert(ctx.max_concurrent <= 2u);
        assert(ctx.c2_hits == 0u);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        t12_amc_notify_gx2_idle();
    }

    // ---- Part D: Missing Core-0 Havok TLS must cleanly refuse Core-0 fallback ----
    le_st64(s_arena + 0x05002400u, 0ull); // clear Core 0's Havok TLS router
    assert(t12_amc_can_fanout_cloth(&c1) == 0u);
    {
        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count = 4u;
        assert(t12_amc_try_fanout_cloth_insts(&c1, 4u, micro_test_cb, &ctx) == 0u);
    }
    le_st64(s_arena + 0x05002400u, 0x05030003ull); // restore

    g_t12_amc_grp_p2_cpu = NULL;
    t12_amc_finish_p23(f_id);
    pthread_join(th_c2, NULL);
    pthread_join(th_c0, NULL);

    printf("  [PASS] Test 1+2+3+5: C2 primary=%u, C0 AudRen-fallback=%u (0 C2 overlap, <=2 slots, GX2 bail & TLS check OK)\n",
           tot_c2, tot_c0_b);
}

static void test4_sz2_refuse_c0_and_c2_abort_reopen_wseq(void) {
    uint32_t f_id = 20u;
    reset_amc_frame(f_id, 0u); // in_sz1_grp == 0 (inside sz>=2 group!)
    __atomic_store_n(&s_c2_actor_entered, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_c2_actor_release, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_p23_c0_actors, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_p23_c2_actors, 0u, __ATOMIC_RELEASE);

    // Build a synthetic sz>=2 group (10 actors):
    //   [0] = Core 1 pre-claimed actor
    //   [1] = 0x05003000 (heavy actor that holds Core 2 BUSY!)
    //   [2..9] = light actors
    s_amc.num_groups      = 1u;
    s_amc.groups[0].start = 0u;
    s_amc.groups[0].end   = 10u;
    s_amc.heavy_end_p2[0] = 2u;
    s_amc.med5_end_p2[0]  = 2u;
    s_amc.med_start_p2[0] = 10u;
    s_amc.order_p2[0]     = 0x05003008u;
    s_amc.order_p2[1]     = 0x05003000u; // triggers s_c2_actor_entered on Core 2!
    for (uint32_t i = 2u; i < 10u; i++) {
        s_amc.order_p2[i] = 0x05003100u + (i << 4);
    }
    // f = 1 (Core 1 pre-claimed 0), b = 10
    t12_host_store_rel32(&s_amc.range_p2[0], (1u << 16) | 10u);
    s_amc.p23_cur_rangep        = &s_amc.range_p2[0];
    s_amc.p23_cur_h_end         = 2u;
    s_amc.p23_cur_sz            = 10u;
    s_amc.p23_cur_n_heavy       = 2u;
    s_amc.p23_cur_has_non_heavy = 1;

    Cpu c1;
    memset(&c1, 0, sizeof(c1));
    c1.mem     = s_arena;
    c1.tpidrro = 0x05001000ull;
    s_sim_core = 1;
    g_t12_amc_grp_p2_cpu = &c1;

    pthread_t th_c2, th_c0;
    WorkerArgs wa_c2, wa_c0;
    start_p23_workers(&th_c2, &th_c0, &wa_c2, &wa_c0, f_id);

    // Hold GX2 busy momentarily while Core 2 deterministically claims heavy actor [1] (0x05003000)
    // so Core 0 cannot shrink (b - f) below Core 2's host heavy threshold (8) before Core 2 wakes.
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);

    // Open P2 wave so Core 2 claims actor [1] and blocks BUSY
    int c0_opened = t12_amc_p23_open_wave(2u, 0u, 10u, 1, 2u);
    assert(c0_opened == 1);

    while (__atomic_load_n(&s_c2_actor_entered, __ATOMIC_ACQUIRE) == 0u) {
        sched_yield();
    }

    // Bug 2 check: transient c2_p23_gate pause-abort while Core 2 is BUSY and has_rem==1 MUST
    // preserve BUSY, restore OPEN, and increment wseq (never falling back to c0_micro_gate)!
    uint32_t g_before = t12_host_load_acq32(&s_amc.c2_p23_gate);
    assert((g_before & (T12_C2_P23_OPEN | T12_C2_P23_BUSY)) == (T12_C2_P23_OPEN | T12_C2_P23_BUSY));
    assert(t12_amc_run_micro_fanout(&c1, 2u, 8u, 2u) == 0u);
    uint32_t g_after = t12_host_load_acq32(&s_amc.c2_p23_gate);
    assert((g_after & (T12_C2_P23_OPEN | T12_C2_P23_BUSY)) == (T12_C2_P23_OPEN | T12_C2_P23_BUSY));
    assert((g_after >> 2) != (g_before >> 2));

    // Now release GX2 so Core 0 wakes, drains back lights on c0_gate, and drops c0_gate BUSY
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    t12_amc_notify_gx2_idle();

    for (int t = 0; t < 200; t++) {
        if (__atomic_load_n(&s_p23_c0_actors, __ATOMIC_RELAXED) > 0u &&
            (t12_host_load_acq32(&s_amc.c0_gate) & T12_C0_GATE_BUSY) == 0u) {
            break;
        }
        sleep_us(200);
    }

    // Bug 1 check: While in_sz1_grp == 0 (sz>=2) and Core 2 is BUSY on 0x05003000, Core 1 MUST
    // cleanly REFUSE c0_micro_gate (even when Core 0 is idle & TLS-ready) to prevent 3-way cloth races!
    assert(t12_amc_can_fanout_cloth(&c1) == 0u);
    for (uint32_t iter = 0u; iter < 20u; iter++) {
        t12_host_store_rel32(&s_amc.c0_frame_work_ticks, 0u);
        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count      = 8u;
        ctx.spin_iters = 200u;

        assert(t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx) == 0u);
        assert(ctx.c0_hits == 0u && ctx.c2_hits == 0u);
    }

    // Release Core 2 heavy actor & drain both gates cleanly
    __atomic_store_n(&s_c2_actor_release, 1u, __ATOMIC_RELEASE);
    t12_amc_p23_close_and_drain(c0_opened, 10u);

    // Even after Core 2 is idle with AudRen active, in_sz1_grp == 0 MUST still refuse c0_micro_gate!
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    assert(t12_amc_can_fanout_cloth(&c1) == 0u);
    {
        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count = 8u;
        assert(t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx) == 0u);
        assert(ctx.c0_hits == 0u && ctx.c2_hits == 0u);
    }

    // Transition to in_sz1_grp == 1 (sz==1 group): c0_micro_gate MUST now succeed cleanly (strict 2-way)!
    t12_host_store_rel32(&s_amc.in_sz1_grp, 1u);
    uint32_t tot_c0 = 0u;
    for (uint32_t iter = 0u; iter < 50u; iter++) {
        t12_host_store_rel32(&s_amc.c0_frame_work_ticks, 0u);
        MicroBatchCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.count      = 8u;
        ctx.spin_iters = 400u;

        assert(t12_amc_can_fanout_cloth(&c1) == 1u);
        assert(t12_amc_try_fanout_cloth_insts(&c1, 8u, micro_test_cb, &ctx) == 1u);
        for (uint32_t i = 0u; i < 8u; i++) {
            assert(ctx.item_hits[i] == 1u);
        }
        assert(ctx.max_concurrent <= 2u);
        assert(ctx.c2_hits == 0u);
        tot_c0 += ctx.c0_hits;
    }
    assert(tot_c0 > 0u);

    g_t12_amc_grp_p2_cpu = NULL;
    t12_amc_finish_p23(f_id);

    pthread_join(th_c2, NULL);
    pthread_join(th_c0, NULL);
    printf("  [PASS] Test 4: sz>=2 refused C0 + C2 abort-reopen bumped wseq; sz==1 C0 fallback=%u (<=2 slots)\n", tot_c0);
}

typedef struct P1WorkerArgs {
    uint32_t stop_target;
    uint32_t seen_seq;
} P1WorkerArgs;

static void *p1_c0_worker_thread(void *arg) {
    P1WorkerArgs *wa = (P1WorkerArgs *)arg;
    s_sim_core = 0;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem     = s_arena;
    cpu.tpidrro = 0x05002000ull;
    t12_amc_c0_service_p1_until(&cpu, &wa->seen_seq, &s_amc.go_gen, wa->stop_target);
    return NULL;
}

static void test6_win6_p1_c0_light_before_heavy_on_wiiu(void) {
    uint32_t f_id = 30u;
    reset_amc_frame(f_id, 0u);
    g_gx2_is_real_wiiu = true;
    __atomic_store_n(&s_c0_p1_steal_cnt, 0u, __ATOMIC_RELEASE);

    // 4 heavy Villagers [0..3] (VAs 0x05004000..0x05004030) + 8 light props [4..11] (VAs 0x05005000..0x05005070)
    for (uint32_t i = 0u; i < 4u; i++) {
        s_amc.p1_par_actors[i] = 0x05004000u + (i << 4);
    }
    for (uint32_t i = 0u; i < 8u; i++) {
        s_amc.p1_par_actors[4u + i] = 0x05005000u + (i << 4);
    }

    t12_host_store_rel32(&s_amc.go_gen, f_id - 1u);
    P1WorkerArgs wa = { .stop_target = f_id, .seen_seq = s_amc.p1_seq };
    pthread_t th_c0;
    assert(pthread_create(&th_c0, NULL, p1_c0_worker_thread, &wa) == 0);

    int open_c0 = 0;
    uint32_t seq = t12_amc_start_c2_wave(1u, 12u, 4ull, &open_c0);
    assert(open_c0 == 1);

    // Let Core 0 drain the wave on its own (until tail_guard=2 stops it at 10 items)
    for (int t = 0; t < 200; t++) {
        if (__atomic_load_n(&s_c0_p1_steal_cnt, __ATOMIC_ACQUIRE) >= 10u) {
            break;
        }
        sleep_us(200);
    }
    t12_amc_finish_c2_wave(seq, open_c0);
    t12_amc_signal_phase2_go(f_id);
    pthread_join(th_c0, NULL);

    uint32_t n = __atomic_load_n(&s_c0_p1_steal_cnt, __ATOMIC_ACQUIRE);
    assert(n >= 8u);
    // All 8 light props (0x050050xx) MUST be stolen strictly BEFORE any heavy Villager (0x050040xx)!
    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t a = __atomic_load_n(&s_c0_p1_steal_order[i], __ATOMIC_ACQUIRE);
        assert((a & 0xfffff000u) == 0x05005000u && "Win #6 failed: heavy Villager stolen before light props!");
    }
    printf("  [PASS] Test 6: Win #6 Real Wii U P1 Core-0 stole all 8 light props BEFORE any heavy Villager (total=%u)\n", n);
}

static void *unwind_c0_drain_waiter(void *arg) {
    (void)arg;
    s_sim_core = 1;
    t12_amc_close_c0_micro_wave();
    return NULL;
}

static void test7_win4_untimed_cond_wait_stop_wakeup(void) {
    uint32_t f_id = 40u;
    reset_amc_frame(f_id, 1u);
    __atomic_store_n(&s_unwind_hits, 0u, __ATOMIC_RELEASE);

    // Park Core 2 inside t12_amc_c2_work_steal_p23() untimed wiiu_cond_wait(go_cv, go_mtx)
    pthread_t th_c2;
    WorkerArgs wa_c2;
    memset(&wa_c2, 0, sizeof(wa_c2));
    wa_c2.sim_core = 2; wa_c2.tpidrro = 0x05001800u; wa_c2.frame_id = f_id;
    assert(pthread_create(&th_c2, NULL, p23_worker_thread, &wa_c2) == 0);

    // Park a Core-1 drain waiter inside t12_amc_close_c0_micro_wave() untimed wiiu_cond_wait(c2_drain_cv, c2_drain_mtx)
    t12_host_store_rel32(&s_amc.c0_micro_gate, (1u << 2) | T12_C0_MICRO_OPEN | T12_C0_MICRO_BUSY);
    pthread_t th_c1_wait;
    assert(pthread_create(&th_c1_wait, NULL, unwind_c0_drain_waiter, NULL) == 0);

    // Wait until BOTH threads have entered their untimed wiiu_cond_wait() loops!
    for (int t = 0; t < 200; t++) {
        if (t12_host_load_acq32(&s_amc.c2_p23_waiters) != 0u &&
            t12_host_load_acq32(&s_amc.c0_micro_waiters) != 0u) {
            break;
        }
        sleep_us(500);
    }
    assert(t12_host_load_acq32(&s_amc.c2_p23_waiters) != 0u);
    assert(t12_host_load_acq32(&s_amc.c0_micro_waiters) != 0u);

    // Trigger unwind + stop broadcast (must wake BOTH untimed waiters immediately!)
    __atomic_store_n(&g_rt_unwind, 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    game_hot_hle_t12_sys_signal_stop();

    pthread_join(th_c2, NULL);
    pthread_join(th_c1_wait, NULL);
    assert(__atomic_load_n(&s_unwind_hits, __ATOMIC_RELAXED) >= 2u);
    printf("  [PASS] Test 7: Win #4 untimed wiiu_cond_wait() woke immediately on signal_stop (unwind_hits=%u)\n",
           __atomic_load_n(&s_unwind_hits, __ATOMIC_RELAXED));
}

int main(void) {
    alarm(15);
    init_test_arena();
    printf("Running Wave W.6 TSan/ASan t12_amc_p23 verification...\n");
    test1_and_2_c2_primary_and_c0_audren_fallback();
    test4_sz2_refuse_c0_and_c2_abort_reopen_wseq();
    test6_win6_p1_c0_light_before_heavy_on_wiiu();
    test7_win4_untimed_cond_wait_stop_wakeup();
    free(s_arena);
    printf("ALL test_t12_amc_p23 TESTS PASSED!\n");
    return 0;
}
