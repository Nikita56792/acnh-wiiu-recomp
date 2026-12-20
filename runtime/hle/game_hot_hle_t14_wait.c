// Native C HLE implementations of Tier-14 (Wave 19) Wait-Wall Terminator ACNH v1.0.0 hotspots:
//   - Site 1: 0x031fe930 (mc::JobPool::waitAll), 0x031ff560 (dequeue),
//             0x031fedf0 (updateDoneEvents), 0x03200b70 (mc::Job::request)
//   - Site 4: 0x015397c0 (Field RenderCache Pass 1), 0x01539890 (Field RenderCache Pass 2)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// ZERO raw lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t14_wait.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t9.h"
#include "game_hot_hle_t11_wk.h"
#include "game_hot_hle_t12_sys.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "wiiu_platform.h"
#if defined(__APPLE__) && defined(ACNH_HOT)
#undef ACNH_HOT
#define ACNH_HOT
#endif
#ifdef __WIIU__
#include <coreinit/thread.h>
#include "kernel.h"
#endif
extern volatile uint32_t g_nvn_last_frame_draws;
extern volatile uint32_t g_audren_active;
extern volatile uint32_t g_gx2_replaying;
extern bool t12_c0_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1);
extern void t12_c0_mainscene_join(void);
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
#ifdef __WIIU__
extern volatile int      g_rt_unwind;
extern void              rt_unwind_point(void);
static inline int t14_rt_unwinding(void) {
    return __builtin_expect(__atomic_load_n(&g_rt_unwind, __ATOMIC_RELAXED) != 0, 0);
}
static inline void t14_rt_unwind_point(void) {
    rt_unwind_point();
}
#else
static inline int t14_rt_unwinding(void) { return 0; }
static inline void t14_rt_unwind_point(void) {}
#endif
// Wave N Eng 4 cross-TU direct bridges (strictly non-weak extern on __WIIU__, static fallback on host harness)
#ifdef __WIIU__
extern void hle_game_0103fe00(Cpu *c);
extern void hle_game_01565070(Cpu *c);
extern void game_hot_hle_t11_frc_prep_blk_bitmap(const uint8_t *m, uint32_t self_va);
extern void game_hot_hle_t11_frc_finish_c2_handoff(Cpu *c, uint32_t self_va);
extern void game_hot_hle_t11_frc_clear_blk_bitmap(void);
extern void hle_game_0152c0e0(Cpu *c);
extern volatile uint32_t g_gx2_fifo_pending;
extern volatile uint32_t g_audren_last_end_tb32;
static inline uint32_t t14_gx2_fifo_pending(void) {
    return __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_RELAXED);
}
static inline bool t14_opaque_2d_overlay_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
}
// Wave W.8.2: Guard FRC Pass 2 Core-2 submit against active or imminent 5 ms prio-8
// ACNHAudrenC2 ticks (~310,781 ticks @ 62.15625 MHz), matching t28_audren_busy_or_near().
// Routes cleanly to idle Core 0 (want_c0) instead of stalling Core 1 in t12_c2_mainscene_join().
static inline bool t14_audren_busy_or_near(void) {
    if (__atomic_load_n(&g_audren_active, __ATOMIC_RELAXED) != 0u) {
        return true;
    }
    uint32_t last = __atomic_load_n(&g_audren_last_end_tb32, __ATOMIC_RELAXED);
    if (last == 0u) {
        return false;
    }
    uint32_t elapsed_tb = (uint32_t)(wiiu_tb32() - last);
    const uint32_t near_tb = rt_is_real_wiiu() ? 285000u : 248600u;
    return (elapsed_tb > near_tb && elapsed_tb < 350000u);
}
#else
static inline uint32_t t14_gx2_fifo_pending(void) {
    return 0u;
}
static inline bool t14_audren_busy_or_near(void) {
    return (__atomic_load_n(&g_audren_active, __ATOMIC_RELAXED) != 0u);
}
static inline void hle_game_0103fe00(Cpu *c) {
    c->pc = 0x0103fe00ull;
    rt_dispatch(c);
}
static inline void hle_game_01565070(Cpu *c) {
    c->pc = 0x01565070ull;
    rt_dispatch(c);
}
static inline void game_hot_hle_t11_frc_prep_blk_bitmap(const uint8_t *m, uint32_t self_va) {
    (void)m;
    (void)self_va;
}
static inline void game_hot_hle_t11_frc_finish_c2_handoff(Cpu *c, uint32_t self_va) {
    (void)c;
    (void)self_va;
}
static inline void game_hot_hle_t11_frc_clear_blk_bitmap(void) {}
static inline bool t14_opaque_2d_overlay_active(void) {
    return false;
}
#ifdef GAME_HOT_HLE_STANDALONE
static inline void       wiiu_atomic_lock(uint32_t bucket) { (void)bucket; }
static inline void       wiiu_atomic_unlock(uint32_t bucket) { (void)bucket; }
static inline WiiuMutex *wiiu_mutex_create(void) { return NULL; }
static inline void       wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
static inline void       wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
static inline WiiuCond  *wiiu_cond_create(void) { return NULL; }
static inline bool       wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) {
    (void)cv; (void)m; (void)ns;
    return false;
}
static inline void       wiiu_cond_broadcast(WiiuCond *cv) { (void)cv; }
#endif
#endif

// Exact guest arena bounds helper: enforces [GUEST_LO, GUEST_LO + g_guest_arena_size)
// (clamped by GUEST_HI) so unmapped .text (< GUEST_LO) can NEVER be dereferenced on Wii U.
static inline uint64_t t14_arena_hi(void) {
    uint64_t hi = (g_guest_arena_size > 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return (hi < (uint64_t)GUEST_HI) ? hi : (uint64_t)GUEST_HI;
}

static inline int t14_va_in_arena(uint64_t va, uint64_t sz) {
    uint64_t hi = t14_arena_hi();
    return (va >= (uint64_t)GUEST_LO && va <= hi && sz <= hi - va) ? 1 : 0;
}

// Active Core-1 work-stealing tracker: prevents worker dequeue/updateDoneEvents from
// prematurely signaling pool+0x38 (or per-bucket done events) while stolen jobs are in flight.
#define T14_STOLEN_MAX 16u
typedef struct T14StolenJob {
    uint32_t pool_va;
    uint8_t  prio;
    uint8_t  active;
} T14StolenJob;

static T14StolenJob      s_t14_stolen[T14_STOLEN_MAX];
static uint32_t          s_t14_stolen_overflow = 0u;
static volatile uint32_t s_t14_stolen_total    = 0u;

static int t14_stolen_begin(uint32_t pool, uint8_t prio) {
    wiiu_atomic_lock(60u);
    int slot = -1;
    for (uint32_t i = 0u; i < T14_STOLEN_MAX; i++) {
        if (s_t14_stolen[i].active == 0u) {
            s_t14_stolen[i].pool_va = pool;
            s_t14_stolen[i].prio    = prio;
            s_t14_stolen[i].active  = 1u;
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        s_t14_stolen_overflow++;
    }
    uint32_t tot = __atomic_load_n(&s_t14_stolen_total, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&s_t14_stolen_total, tot, __ATOMIC_RELEASE);
    wiiu_atomic_unlock(60u);
    return slot;
}

static void t14_stolen_end(int slot) {
    wiiu_atomic_lock(60u);
    if (slot >= 0 && (uint32_t)slot < T14_STOLEN_MAX) {
        s_t14_stolen[slot].active  = 0u;
        s_t14_stolen[slot].pool_va = 0u;
    } else if (s_t14_stolen_overflow > 0u) {
        s_t14_stolen_overflow--;
    }
    uint32_t tot = __atomic_load_n(&s_t14_stolen_total, __ATOMIC_RELAXED);
    if (tot > 0u) {
        __atomic_store_n(&s_t14_stolen_total, tot - 1u, __ATOMIC_RELEASE);
    }
    wiiu_atomic_unlock(60u);
}

static inline uint32_t t14_pool_has_stolen(uint32_t pool) {
    if (__builtin_expect(__atomic_load_n(&s_t14_stolen_total, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return 0u;
    }
    wiiu_atomic_lock(60u);
    uint32_t found = (s_t14_stolen_overflow != 0u) ? 1u : 0u;
    if (found == 0u) {
        for (uint32_t i = 0u; i < T14_STOLEN_MAX; i++) {
            if (s_t14_stolen[i].active != 0u && s_t14_stolen[i].pool_va == pool) {
                found = 1u;
                break;
            }
        }
    }
    wiiu_atomic_unlock(60u);
    return found;
}

static inline uint32_t t14_pool_has_stolen_prio(uint32_t pool, uint8_t prio) {
    if (__builtin_expect(__atomic_load_n(&s_t14_stolen_total, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return 0u;
    }
    wiiu_atomic_lock(60u);
    uint32_t found = (s_t14_stolen_overflow != 0u) ? 1u : 0u;
    if (found == 0u) {
        for (uint32_t i = 0u; i < T14_STOLEN_MAX; i++) {
            if (s_t14_stolen[i].active != 0u &&
                s_t14_stolen[i].pool_va == pool &&
                s_t14_stolen[i].prio == prio) {
                found = 1u;
                break;
            }
        }
    }
    wiiu_atomic_unlock(60u);
    return found;
}

// Host-side worker completion notifier (strict leaf lock order: pool_lock -> s_t14_done_mtx).
// Eliminates UAF on non_sound_job+0x58 after dropping pool lock!
static WiiuMutex        *s_t14_done_mtx     = NULL;
static WiiuCond         *s_t14_done_cv      = NULL;
static volatile uint32_t s_t14_done_seq     = 0u;
static volatile uint32_t s_t14_done_waiters = 0u;

static inline void t14_notify_pool_job_done(void) {
    if (__builtin_expect(__atomic_load_n(&s_t14_done_waiters, __ATOMIC_ACQUIRE) != 0u, 0)) {
        WiiuMutex *mtx = s_t14_done_mtx;
        WiiuCond  *cv  = s_t14_done_cv;
        if (mtx != NULL && cv != NULL) {
            wiiu_mutex_lock(mtx);
            uint32_t next_seq = __atomic_load_n(&s_t14_done_seq, __ATOMIC_RELAXED) + 1u;
            __atomic_store_n(&s_t14_done_seq, next_seq, __ATOMIC_RELEASE);
            wiiu_cond_broadcast(cv);
            wiiu_mutex_unlock(mtx);
        }
    }
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, dispatch, and synchronization helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

ACNH_ALWAYS_INLINE int32_t t14_fcvtzs_i32(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof(u));
    if ((u & 0x7fffffffu) > 0x7f800000u) return 0;
    if (x >= 2147483648.0f) return (int32_t)0x7fffffff;
    if (x <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)x;
}

ACNH_ALWAYS_INLINE int32_t t14_half_floor(int32_t v) {
    float f = (float)v * 0.5f;
    int32_t t = t14_fcvtzs_i32(f);
    if (f != (float)t && f < 0.0f) {
        t -= 1;
    }
    return t;
}

ACNH_ALWAYS_INLINE void t14_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
    c->x[30] = saved_lr;
}

static inline uint8_t t14_lda8(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    return m_ld8(c->mem, a);
#else
    return (uint8_t)lda8(c, (uint64_t)a);
#endif
}

static inline void t14_sead_event_wait(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a27d0ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_wait_light_event(c);
#endif
}

static inline void t14_sead_event_signal(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a2810ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_signal_light_event(c);
#endif
}

static inline void t14_sead_event_clear(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a2820ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_clear_light_event(c);
#endif
}

// Fast-path mc::JobPool virtual lock/unlock: standard vtable 0x042ce160 locks/unlocks
// sead::CriticalSection at pool+0x80 directly via hle_sead_cs_lock/unlock.
static inline void t14_pool_lock(Cpu *c, uint32_t pool, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vtbl    = m_ld64(m, pool);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vtbl == 0x042ce160ull, 1)) {
        (void)ret_lr;
        c->x[0] = (uint64_t)pool + 0x80ull;
        hle_sead_cs_lock(c);
        return;
    }
#endif
    uint64_t fn = m_ld64(m, (uint32_t)vtbl + 0x20u);
    c->x[0] = (uint64_t)pool;
    t14_call(c, fn, ret_lr);
}

static inline void t14_pool_unlock(Cpu *c, uint32_t pool, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vtbl    = m_ld64(m, pool);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vtbl == 0x042ce160ull, 1)) {
        (void)ret_lr;
        c->x[0] = (uint64_t)pool + 0x80ull;
        hle_sead_cs_unlock(c);
        return;
    }
#endif
    uint64_t fn = m_ld64(m, (uint32_t)vtbl + 0x28u);
    c->x[0] = (uint64_t)pool;
    t14_call(c, fn, ret_lr);
}

static inline uint32_t t14_worker_is_running(Cpu *c, uint64_t worker, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = worker;
    t14_call(c, 0x031fff40ull, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
#else
    (void)ret_lr;
    return ((m_ld8(c->mem, (uint32_t)worker + 0x104u) & 0x80u) != 0u) ? 1u : 0u;
#endif
}

static inline uint32_t t14_worker_is_paused(Cpu *c, uint64_t worker, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = worker;
    t14_call(c, 0x031ffdc0ull, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
#else
    (void)ret_lr;
    return ((m_ld8(c->mem, (uint32_t)worker + 0x104u) >> 3) & 1u);
#endif
}

static inline uint8_t t14_job_get_prio(Cpu *c, uint64_t job, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = job;
    t14_call(c, 0x03200f70ull, ret_lr);
    return (uint8_t)(c->x[0] & 0xffull);
#else
    (void)ret_lr;
    return m_ld8(c->mem, (uint32_t)job + 8u);
#endif
}

static inline void t14_list_erase(Cpu *c, uint64_t node_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = node_va;
    t14_call(c, 0x02967c60ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m = c->mem;
    uint32_t n = (uint32_t)node_va;
    uint64_t prev = m_ld64(m, n + 0u);
    uint64_t next = m_ld64(m, n + 8u);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, next);
    }
    if (next != 0ull) {
        m_st64(m, (uint32_t)next + 0u, prev);
    }
    m_st64(m, n + 0u, 0ull);
    m_st64(m, n + 8u, 0ull);
#endif
}

static inline uint32_t t14_any_worker_running(Cpu *c, uint32_t pool, int outer_fast_locked,
                                              uint64_t lr_lock, uint64_t lr_chk, uint64_t lr_unlock) {
    const uint8_t *m = c->mem;
    int need_inner   = ((m_ld8(m, pool + 8u) & 1u) != 0u) && !outer_fast_locked;
    if (need_inner) {
        t14_pool_lock(c, pool, lr_lock);
    }
    uint32_t running  = 0u;
    int32_t  nworkers = (int32_t)m_ld32(m, pool + 0x68u);
    if (nworkers != 0) {
        uint32_t warr = m_ldp32(m, pool + 0x70u);
        for (int32_t i = 0; i < nworkers; i++) {
            uint64_t w = m_ld64(m, warr + ((uint32_t)i << 3));
            if (t14_worker_is_running(c, w, lr_chk) != 0u) {
                running = 1u;
                break;
            }
        }
    }
    if (need_inner) {
        t14_pool_unlock(c, pool, lr_unlock);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (running == 0u && t14_pool_has_stolen(pool) != 0u) {
        running = 1u;
    }
#endif
    return running;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Called while holding pool lock; releases pool lock and waits for any worker
// completion event (notified by hle_game_031fedf0) without touching any job pointer
// after dropping the pool lock (eliminates non_sound_job+0x58 UAF!).
static void t14_wait_pool_job_done_unlock(Cpu *c, uint32_t pool) {
    if (t14_rt_unwinding()) {
        t14_pool_unlock(c, pool, 0x031fe9ecull);
        t14_rt_unwind_point();
        return;
    }
    WiiuMutex *mtx = s_t14_done_mtx;
    WiiuCond  *cv  = s_t14_done_cv;
    if (__builtin_expect(mtx == NULL || cv == NULL, 0)) {
        t14_pool_unlock(c, pool, 0x031fe9ecull);
        if (t14_rt_unwinding()) {
            t14_rt_unwind_point();
            return;
        }
        wiiu_sleep_ns(100000ull);
        if (t14_rt_unwinding()) {
            t14_rt_unwind_point();
        }
        return;
    }
    wiiu_mutex_lock(mtx);
    uint32_t wait_seq = __atomic_load_n(&s_t14_done_seq, __ATOMIC_RELAXED);
    uint32_t nwait    = __atomic_load_n(&s_t14_done_waiters, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&s_t14_done_waiters, nwait, __ATOMIC_RELEASE);
    wiiu_mutex_unlock(mtx);

    t14_pool_unlock(c, pool, 0x031fe9ecull);

    wiiu_mutex_lock(mtx);
    if (__atomic_load_n(&s_t14_done_seq, __ATOMIC_RELAXED) == wait_seq && !t14_rt_unwinding()) {
        (void)wiiu_cond_timedwait_ns(cv, mtx, 4000000ull);
    }
    uint32_t nwait_after = __atomic_load_n(&s_t14_done_waiters, __ATOMIC_RELAXED) - 1u;
    __atomic_store_n(&s_t14_done_waiters, nwait_after, __ATOMIC_RELEASE);
    wiiu_mutex_unlock(mtx);
    if (t14_rt_unwinding()) {
        t14_rt_unwind_point();
    }
}
#endif

// ============================================================================
// Wave 20/22 + Core-1 L2 isolation: Pin AppJobMgr Workers strictly to
// Core 0|2 (0x6u, CafeOS prio 16 via kernel_pin_appjob_worker) +
// Priority-17 Floor for AsysParalellExecutor
// ============================================================================

#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
static OSThread         *s_t14_boosted_workers[8];
static volatile uint32_t s_t14_boosted_count = 0u;

static inline void t14_maybe_boost_worker_prio(const uint8_t *m, uint32_t pool) {
    OSThread *cur = OSGetCurrentThread();
    uint32_t n    = __atomic_load_n(&s_t14_boosted_count, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0u; i < n && i < 8u; i++) {
        if (__builtin_expect(s_t14_boosted_workers[i] == cur, 1)) {
            return;
        }
    }

    uint64_t app_jm    = m_ld64(m, 0x04366478u);
    uint64_t app_pool  = t14_va_in_arena(app_jm, 0x10ull) ? m_ld64(m, (uint32_t)app_jm + 8u) : 0ull;
    uint32_t exec_slot = m_ldp32(m, 0x042d3d68u);
    uint64_t exec      = t14_va_in_arena((uint64_t)exec_slot, 8ull) ? m_ld64(m, exec_slot) : 0ull;
    uint64_t exec_pool = t14_va_in_arena(exec, 0x28ull) ? m_ld64(m, (uint32_t)exec + 0x20u) : 0ull;

    int is_app_pool  = (app_pool != 0ull && (uint64_t)pool == app_pool) ? 1 : 0;
    int is_exec_pool = (exec_pool != 0ull && (uint64_t)pool == exec_pool) ? 1 : 0;
    if (!is_app_pool && !is_exec_pool) {
        return;
    }

    KThread *kt = kernel_current_thread();
    int      do_pin_appjob = 0;
    int      seen          = 0;

    wiiu_atomic_lock(61u);
    uint32_t cnt = __atomic_load_n(&s_t14_boosted_count, __ATOMIC_RELAXED);
    for (uint32_t i = 0u; i < cnt && i < 8u; i++) {
        if (s_t14_boosted_workers[i] == cur) {
            seen = 1;
            break;
        }
    }
    if (!seen) {
        if (is_app_pool && kt != NULL && !kt->is_main) {
            do_pin_appjob = 1;
        }
        if (cnt < 8u) {
            s_t14_boosted_workers[cnt] = cur;
            __atomic_store_n(&s_t14_boosted_count, cnt + 1u, __ATOMIC_RELEASE);
        }
    }
    wiiu_atomic_unlock(61u);

    if (seen) {
        return;
    }

    if (do_pin_appjob) {
        // Pin AppJobMgr workers to Core 0 | Core 2 ONLY (sw_mask = 0x6u) at CafeOS prio 16:
        // never preempts SeadWorkerC2 (14) or ActorCalcSub0/1 / SeadWorker1 / UIJob (15),
        // never migrates onto Core 1 to evict Core 1's 2 MiB L2 (t14_drain_light_app_jobs() /
        // AppJobMgr::waitAll already executes remaining jobs directly on Core 1 when needed),
        // and still strictly beats Doubutsugo (17) and unpinned frame-critical workers (18).
        uint32_t sw_mask  = 0x6u;
        int      wiiu_pri = 16;
        kernel_pin_appjob_worker(kt, sw_mask, wiiu_pri);
    } else if (kt == NULL || !kt->is_main) {
        // Only boost lower-priority workers (numerically > 17, e.g. prio 19 or 22) up to 17;
        // NEVER demote AcnhMain (14), aal (12), Audio (8-9), or GX2 (10)!
        if (OSGetThreadPriority(cur) > 17) {
            OSSetThreadPriority(cur, 17);
        }
    }
}
#endif

// ============================================================================
// 1. 0x031ff560: mc::JobPool::dequeue(JobPool *pool, Job **out_job)
// ============================================================================

ACNH_HOT void hle_game_031ff560(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t pool    = (uint32_t)c->x[0];
    uint32_t out_job = (uint32_t)c->x[1];

#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
    t14_maybe_boost_worker_prio(m, pool);
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    int fast_lock = (m_ld64(m, pool) == 0x042ce160ull) ? 1 : 0;
#else
    int fast_lock = 0;
#endif

    t14_pool_lock(c, pool, 0x031ff594ull);

    if (m_ld32(m, pool + 0x20u) == 0u) {
        if (t14_any_worker_running(c, pool, fast_lock, 0x031ff5b4ull, 0x031ff5ccull, 0x031ff5f4ull) == 0u) {
            t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031ff748ull);
            m_st64(m, out_job, 0ull);
            t14_pool_unlock(c, pool, c->x[30]);
            return;
        }
    }

    uint64_t chosen   = 0ull;
    int32_t  nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets != 0) {
        uint32_t buckets  = m_ldp32(m, pool + 0x30u);
        uint64_t saved_sp = c->sp;
        int      has_sp   = 0;
        uint32_t sp_va    = 0u;

        for (int32_t b = nbuckets - 1; b >= 0; b--) {
            uint32_t b_va = buckets + ((uint32_t)b << 6);
            if (m_ld8(m, b_va) != 0u) {
                continue;
            }
            uint64_t head = m_ld64(m, b_va + 8u);
            if (head == 0ull) {
                continue;
            }
            uint64_t sorter = m_ld64(m, pool + 0x78u);
            if (sorter == 0ull) {
                chosen = head;
                break;
            }

            // Custom sorter path: build begin/end iterators on guest stack
            if (!has_sp) {
                sp_va  = (uint32_t)(saved_sp - 0xa0ull);
                c->sp  = (uint64_t)sp_va;
                has_sp = 1;
            }
            uint32_t list_off_u = m_ld32(m, pool + 0x24u);
            m_st64(m, sp_va + 0x30u, head);
            m_st64(m, sp_va + 0x38u, (uint64_t)list_off_u);

            uint64_t end_job = 0ull;
            if (b > 0) {
                for (int32_t k = b - 1; k >= 0; k--) {
                    uint64_t kh = m_ld64(m, buckets + ((uint32_t)k << 6) + 8u);
                    if (kh != 0ull) {
                        end_job = kh;
                        break;
                    }
                }
            }
            if (end_job == 0ull) {
                int64_t neg_off = -(int64_t)(int32_t)list_off_u;
                end_job = (uint64_t)pool + 0x10ull + (uint64_t)neg_off;
            }
            m_st64(m, sp_va + 0x20u, end_job);
            m_st64(m, sp_va + 0x28u, (uint64_t)list_off_u);

            uint8_t prio = t14_job_get_prio(c, m_ld64(m, b_va + 8u), 0x031ff69cull);
            m_st8(m,  sp_va + 0x08u, prio);
            m_st64(m, sp_va + 0x10u, (uint64_t)(sp_va + 0x30u));
            m_st64(m, sp_va + 0x18u, (uint64_t)(sp_va + 0x20u));

            uint64_t s_obj = m_ld64(m, pool + 0x78u);
            uint64_t s_fn  = m_ld64(m, m_ldp32(m, (uint32_t)s_obj));
            c->x[0] = s_obj;
            c->x[1] = (uint64_t)(sp_va + 0x08u);
            t14_call(c, s_fn, 0x031ff6b8ull);
            if (c->x[0] != 0ull) {
                chosen = c->x[0];
                break;
            }
        }

        if (has_sp) {
            c->sp = saved_sp;
        }
    }

    if (m_ld32(m, pool + 0x20u) == 0u) {
        if (t14_any_worker_running(c, pool, fast_lock, 0x031ff6ecull, 0x031ff704ull, 0x031ff72cull) == 0u) {
            t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031ff738ull);
            m_st64(m, out_job, 0ull);
            t14_pool_unlock(c, pool, 0x031ff884ull);
            return;
        }
    }

    if (chosen == 0ull) {
        m_st64(m, out_job, 0ull);
        t14_pool_unlock(c, pool, 0x031ff884ull);
        return;
    }

    // Advance bucket head if chosen is the head of its priority bucket
    uint32_t nb    = m_ld32(m, pool + 0x28u);
    uint32_t k_cnt = nb & 0xffu;
    if (k_cnt != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t rem = k_cnt; rem > 0u; rem--) {
            uint32_t k    = (rem - 1u) & 0xffu;
            uint32_t b_va = (nb > k) ? (buckets + (k << 6)) : buckets;
            if (m_ld64(m, b_va + 8u) == chosen) {
                int64_t  list_off  = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
                uint64_t next_node = m_ld64(m, (uint32_t)(chosen + (uint64_t)list_off) + 8u);
                uint64_t sent      = (uint64_t)pool + 0x10ull;
                uint64_t new_head  = 0ull;
                if (next_node != sent) {
                    uint64_t next_job = next_node - (uint64_t)list_off;
                    if (next_job != 0ull) {
                        uint8_t p1 = t14_job_get_prio(c, chosen, 0x031ff804ull);
                        uint8_t p2 = t14_job_get_prio(c, next_job, 0x031ff810ull);
                        if (p1 == p2) {
                            new_head = next_job;
                        }
                    }
                }
                uint32_t nb2      = m_ld32(m, pool + 0x28u);
                uint32_t buckets2 = m_ldp32(m, pool + 0x30u);
                uint32_t b_va2    = (nb2 > k) ? (buckets2 + (k << 6)) : buckets2;
                m_st64(m, b_va2 + 8u, new_head);
                break;
            }
        }
    }

    int64_t list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    t14_list_erase(c, chosen + (uint64_t)list_off, 0x031ff85cull);
    m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = chosen;
    t14_call(c, 0x032012e0ull, 0x031ff870ull);
#else
    m_st32(m, (uint32_t)chosen + 0x40u, 3u);
#endif

    m_st64(m, out_job, chosen);
    t14_pool_unlock(c, pool, 0x031ff884ull);
}

// ============================================================================
// 2. 0x031fedf0: mc::JobPool::updateDoneEvents(JobPool *pool)
//    Eliminates redundant doubly-nested recursive CriticalSection locks per bucket on Wii U.
// ============================================================================

ACNH_HOT void hle_game_031fedf0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pool = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    int fast_lock = (m_ld64(m, pool) == 0x042ce160ull) ? 1 : 0;
#else
    int fast_lock = 0;
#endif

    t14_pool_lock(c, pool, 0x031fee14ull);

    uint32_t running = t14_any_worker_running(c, pool, fast_lock,
                                              0x031fee2cull, 0x031fee44ull, 0x031fee6cull);
    if (running == 0u && m_ld32(m, pool + 0x20u) == 0u) {
        t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031fee88ull);
    }

    uint32_t nbuckets = m_ld32(m, pool + 0x28u);
    if (nbuckets != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t b = 0u; b < nbuckets; b++) {
            int need_extra = ((m_ld8(m, pool + 8u) & 1u) != 0u) && !fast_lock;
            if (need_extra) {
                t14_pool_lock(c, pool, 0x031feeb0ull);
            }
            if (!fast_lock) {
                t14_pool_lock(c, pool, 0x031feec0ull);
            }

            uint32_t in_flight = 0u;
            int32_t  nworkers  = (int32_t)m_ld32(m, pool + 0x68u);
            if (nworkers != 0) {
                uint32_t warr = m_ldp32(m, pool + 0x70u);
                for (int32_t i = 0; i < nworkers; i++) {
                    uint32_t w   = m_ldp32(m, warr + ((uint32_t)i << 3));
                    uint64_t job = m_ld64(m, w + 0x108u);
                    if (job != 0ull) {
                        uint8_t p = t14_job_get_prio(c, job, 0x031feee0ull);
                        if (p == (uint8_t)(b & 0xffu)) {
                            in_flight = 1u;
                            break;
                        }
                    }
                }
            }

            if (!fast_lock) {
                t14_pool_unlock(c, pool, 0x031fef14ull);
            }
            if (need_extra) {
                t14_pool_unlock(c, pool, 0x031fef2cull);
            }

#ifndef GAME_HOT_HLE_STANDALONE
            if (in_flight == 0u && t14_pool_has_stolen_prio(pool, (uint8_t)(b & 0xffu)) != 0u) {
                in_flight = 1u;
            }
#endif
            if (in_flight == 0u) {
                uint32_t b_va = buckets + (b << 6);
                if (m_ld64(m, b_va + 8u) == 0ull) {
                    t14_sead_event_signal(c, (uint64_t)b_va + 0x10ull, 0x031fef54ull);
                }
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    t14_notify_pool_job_done();
#endif
    t14_pool_unlock(c, pool, c->x[30]);
}

// ============================================================================
// 3. 0x031fe930: mc::JobPool::waitAll(JobPool *pool)
//    Wave 20/21:
//      - Actively steal & execute non-SoundUpdate queued jobs on Core 1's 2 MiB L2.
//      - When called from AppSys::PostGSys (LR == 0x01096e58), or when SoundUpdate is
//        already deferred at AppSys::PostCtrlMgrCalc (0x01096724), DO NOT steal
//        SoundUpdate (0x020512f0), drain/wait all non-SoundUpdate jobs, and return
//        immediately with ZERO wait once only SoundUpdate remains!
//      - At AppSys::PreCalc (LR == 0x01096808), defer_sound is 0 so Frame N's SoundUpdate
//        (which unconditionally wipes unlocked BGMMgr+0xd8 at 0x0204a440 -> 0x02046fa0!)
//        ALWAYS finishes BEFORE Frame N+1's SoundMgr::preCalc / XLink::preCalc /
//        ActorMgr::calc (prevents lost-update wiping one-shot tent CompFanfareState=0!).
//      - game_hot_hle_t14_sync_deferred_sound(c) also remains as a defensive barrier at
//        AppSys::PreCalc and next-frame SoundMgr::calc (0x02055e70).
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
static uint32_t s_t14_waitall_sleeps  = 0u;
static uint32_t s_t14_strag_logged    = 0u;
static uint32_t s_deferred_sound_pool = 0u;
static uint32_t s_deferred_sound_job  = 0u;

static inline int t14_is_sound_update_job(const uint8_t *m, uint64_t job) {
    if (!t14_va_in_arena(job, 0x18ull)) {
        return 0;
    }
    uint64_t del = m_ld64(m, (uint32_t)job + 0x10u);
    if (!t14_va_in_arena(del, 0x18ull)) {
        return 0;
    }
    return (m_ld64(m, (uint32_t)del + 0x10u) == 0x020512f0ull) ? 1 : 0;
}

static inline int t14_is_dynamic_light_job(const uint8_t *m, uint64_t job) {
    if (!t14_va_in_arena(job, 0x18ull)) {
        return 0;
    }
    uint64_t del = m_ld64(m, (uint32_t)job + 0x10u);
    if (!t14_va_in_arena(del, 0x18ull)) {
        return 0;
    }
    return (m_ld64(m, (uint32_t)del + 0x10u) == 0x0173d820ull) ? 1 : 0;
}

// Dequeue highest-priority DynamicLightMgr::postCalc (0x0173d820ull) job while holding pool lock.
// Leaves ALL other jobs (FrontFrameCalc 0x01096e70, ItemLayerCacheUpdate, critter spawners,
// SoundUpdate 0x020512f0) untouched for AppJobMgr's worker threads.
static uint64_t t14_dequeue_light_locked(Cpu *c, uint32_t pool) {
    uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0ull;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0ull;
    }
    if (m_ld64(m, pool + 0x78u) != 0ull) {
        // Custom sorter present: don't bypass sorter
        return 0ull;
    }

    uint64_t buckets64 = m_ld64(m, pool + 0x30u);
    if (!t14_va_in_arena(buckets64, (uint64_t)nbuckets << 6)) {
        return 0ull;
    }
    uint32_t buckets  = (uint32_t)buckets64;
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull || !t14_va_in_arena(head, 0x44ull)) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            uint64_t cur_node = cur + (uint64_t)list_off;
            if (!t14_va_in_arena(cur_node, 0x10ull)) {
                break;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)cur_node + 8u);
            uint64_t next_same = 0ull;
            if (next_node != sent) {
                uint64_t nj = next_node - (uint64_t)list_off;
                if (nj != 0ull && t14_va_in_arena(nj, 0x44ull) &&
                    t14_job_get_prio(c, nj, 0x031ff810ull) == b_prio) {
                    next_same = nj;
                }
            }
            if (t14_is_dynamic_light_job(m, cur)) {
                if (cur == head) {
                    m_st64(m, b_va + 8u, next_same);
                }
                t14_list_erase(c, cur_node, 0x031ff85cull);
                m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);
                m_st32(m, (uint32_t)cur + 0x40u, 3u);
                return cur;
            }
            if (next_same == 0ull) {
                break;
            }
            cur = next_same;
        }
    }
    return 0ull;
}

// Scans queued jobs in non-paused buckets while holding pool lock.
// Returns 1 if any DynamicLightMgr::postCalc (0x0173d820ull) job is queued; else 0.
static int t14_scan_queued_light_locked(Cpu *c, uint32_t pool) {
    const uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0;
    }
    uint64_t buckets64 = m_ld64(m, pool + 0x30u);
    if (!t14_va_in_arena(buckets64, (uint64_t)nbuckets << 6)) {
        return 0;
    }
    uint32_t buckets  = (uint32_t)buckets64;
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull || !t14_va_in_arena(head, 0x44ull)) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            if (t14_is_dynamic_light_job(m, cur)) {
                return 1;
            }
            uint64_t cur_node = cur + (uint64_t)list_off;
            if (!t14_va_in_arena(cur_node, 0x10ull)) {
                break;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)cur_node + 8u);
            if (next_node == sent) {
                break;
            }
            uint64_t nj = next_node - (uint64_t)list_off;
            if (nj == 0ull || !t14_va_in_arena(nj, 0x44ull) ||
                t14_job_get_prio(c, nj, 0x031ff810ull) != b_prio) {
                break;
            }
            cur = nj;
        }
    }
    return 0;
}

// Dequeue highest-priority non-SoundUpdate job while holding pool lock.
// Leaves SoundUpdate (0x020512f0) untouched for AppJobMgr's worker threads.
static uint64_t t14_dequeue_non_sound_locked(Cpu *c, uint32_t pool) {
    uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0ull;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0ull;
    }
    if (m_ld64(m, pool + 0x78u) != 0ull) {
        // Custom sorter present: don't bypass sorter
        return 0ull;
    }

    uint32_t buckets  = m_ldp32(m, pool + 0x30u);
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            uint64_t next_node = m_ld64(m, (uint32_t)(cur + (uint64_t)list_off) + 8u);
            uint64_t next_same = 0ull;
            if (next_node != sent) {
                uint64_t nj = next_node - (uint64_t)list_off;
                if (nj != 0ull && t14_job_get_prio(c, nj, 0x031ff810ull) == b_prio) {
                    next_same = nj;
                }
            }
            if (!t14_is_sound_update_job(m, cur)) {
                if (cur == head) {
                    m_st64(m, b_va + 8u, next_same);
                }
                t14_list_erase(c, cur + (uint64_t)list_off, 0x031ff85cull);
                m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);
                m_st32(m, (uint32_t)cur + 0x40u, 3u);
                return cur;
            }
            if (next_same == 0ull) {
                break;
            }
            cur = next_same;
        }
    }
    return 0ull;
}

// Scans queued jobs in non-paused buckets while holding pool lock.
// Returns 1 if any non-SoundUpdate job is queued; otherwise returns 0.
// If out_sound_job != NULL, records the first queued SoundUpdate job VA (or 0 if none).
static int t14_scan_queued_locked(Cpu *c, uint32_t pool, uint64_t *out_sound_job) {
    const uint8_t *m = c->mem;
    if (out_sound_job != NULL) {
        *out_sound_job = 0ull;
    }
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0;
    }
    uint32_t buckets  = m_ldp32(m, pool + 0x30u);
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            if (!t14_is_sound_update_job(m, cur)) {
                return 1;
            }
            if (out_sound_job != NULL && *out_sound_job == 0ull) {
                *out_sound_job = cur;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur + (uint64_t)list_off) + 8u);
            if (next_node == sent) {
                break;
            }
            uint64_t nj = next_node - (uint64_t)list_off;
            if (nj == 0ull || t14_job_get_prio(c, nj, 0x031ff810ull) != b_prio) {
                break;
            }
            cur = nj;
        }
    }
    return 0;
}

// Dequeues one specific queued job from pool while holding pool lock.
// Transitions job state 2 -> 3, clears job->mWorker, updates bucket head & pool count.
// Returns 1 if dequeued, 0 if job was not linked in pool.
static int t14_dequeue_specific_job_locked(Cpu *c, uint32_t pool, uint32_t job) {
    uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u || m_ld64(m, job + 0x20u) != (uint64_t)pool) {
        return 0;
    }
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint32_t node_va  = (uint32_t)((uint64_t)job + (uint64_t)list_off);
    if (m_ld64(m, node_va + 0u) == 0ull && m_ld64(m, node_va + 8u) == 0ull) {
        return 0;
    }

    uint32_t nb    = m_ld32(m, pool + 0x28u);
    uint32_t k_cnt = nb & 0xffu;
    if (k_cnt != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        uint64_t sent    = (uint64_t)pool + 0x10ull;
        for (uint32_t rem = k_cnt; rem > 0u; rem--) {
            uint32_t k    = (rem - 1u) & 0xffu;
            uint32_t b_va = (nb > k) ? (buckets + (k << 6)) : buckets;
            if (m_ld64(m, b_va + 8u) == (uint64_t)job) {
                uint64_t next_node = m_ld64(m, node_va + 8u);
                uint64_t new_head  = 0ull;
                if (next_node != sent) {
                    uint64_t next_job = next_node - (uint64_t)list_off;
                    if (next_job != 0ull) {
                        uint8_t p1 = t14_job_get_prio(c, (uint64_t)job, 0x031ff804ull);
                        uint8_t p2 = t14_job_get_prio(c, next_job, 0x031ff810ull);
                        if (p1 == p2) {
                            new_head = next_job;
                        }
                    }
                }
                m_st64(m, b_va + 8u, new_head);
                break;
            }
        }
    }

    t14_list_erase(c, (uint64_t)node_va, 0x031ff85cull);
    m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);
    m_st32(m, job + 0x40u, 3u);
    m_st64(m, job + 0x28u, 0ull);
    return 1;
}

// Executes the exact 4-step mc::Job lifecycle for a stolen job (called with pool unlocked).
// Clears stolen_slot under pool lock right before updateDoneEvents so pool+0x38 is NEVER
// signaled prematurely while this stolen job is in flight!
static void t14_exec_stolen_job(Cpu *c, uint32_t pool, uint64_t job, int stolen_slot) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;
    uint64_t cb_vtbl  = m_ld64(m, 0x043321b0u) + 0x10ull;

    // Lifecycle Step 1: 0x03200fd0(job) -> job->vtable[+0x30](job); state = 5
    {
        uint64_t vfn30 = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x30u);
        c->x[0] = job;
        if (__builtin_expect(vfn30 == 0x03201100ull, 1)) {
            hle_game_03201100(c);
        } else {
            t14_call(c, vfn30, 0x03200fecull);
        }
        m_st32(m, (uint32_t)job + 0x40u, 5u);
    }

    // Lifecycle Step 2: lock pool; 0x03201000(job) (vtable[+0x38]); unlock pool
    t14_pool_lock(c, pool, 0x031fe95cull);
    {
        uint64_t vfn38 = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x38u);
        c->x[0] = job;
        t14_call(c, vfn38, 0x03200120ull);
    }
    t14_pool_unlock(c, pool, 0x031fe9ecull);

    // Lifecycle Step 3: 0x03201010(job, &cb_ctx)
    m_st64(m, sp_va + 0x10u, cb_vtbl);
    m_st8(m,  sp_va + 0x18u, 0u);
    c->x[0] = job;
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    t14_call(c, 0x03201010ull, 0x03200148ull);

    // Lifecycle Step 4: lock pool; if cb_ctx.flag == 0: 0x03201080(job);
    //                   clear stolen in-flight marker; updateDoneEvents(pool); unlock pool
    t14_pool_lock(c, pool, 0x031fe95cull);
    if (m_ld8(m, sp_va + 0x18u) == 0u) {
        c->x[0] = job;
        t14_call(c, 0x03201080ull, 0x03200174ull);
    }
    t14_stolen_end(stolen_slot);
    c->x[0] = (uint64_t)pool;
    hle_game_031fedf0(c);
    t14_pool_unlock(c, pool, 0x031fe9ecull);

    c->sp = saved_sp;
}

static void t14_log_straggler(const uint8_t *m, uint32_t pool, uint32_t sleeps, uint32_t caller_lr) {
    int32_t  nworkers = (int32_t)m_ld32(m, pool + 0x68u);
    uint32_t warr     = m_ldp32(m, pool + 0x70u);
    for (int32_t i = 0; i < nworkers; i++) {
        uint32_t w = m_ldp32(m, warr + ((uint32_t)i << 3));
        if ((m_ld8(m, w + 0x104u) & 0x80u) == 0u) {
            continue;
        }
        uint64_t job = m_ld64(m, w + 0x108u);
        char name_buf[48];
        name_buf[0] = '\0';
        uint32_t jvt = 0u, jdel = 0u, jfn = 0u;
        if (t14_va_in_arena(job, 0x98ull)) {
            jvt = (uint32_t)m_ld64(m, (uint32_t)job + 0x00u);
            uint64_t jdel64 = m_ld64(m, (uint32_t)job + 0x10u);
            jdel = (uint32_t)jdel64;
            if (t14_va_in_arena(jdel64, 0x18ull))
                jfn = (uint32_t)m_ld64(m, jdel + 0x10u);
            uint64_t name_va = m_ld64(m, (uint32_t)job + 0x90u);
            uint64_t hi      = t14_arena_hi();
            if (name_va >= (uint64_t)GUEST_LO && name_va < hi) {
                uint32_t k = 0u;
                for (; k < sizeof(name_buf) - 1u && (name_va + (uint64_t)k) < hi; k++) {
                    uint8_t ch = m_ld8(m, (uint32_t)name_va + k);
                    if (ch == 0u) {
                        break;
                    }
                    name_buf[k] = (ch >= 0x20u && ch < 0x7fu) ? (char)ch : '?';
                }
                name_buf[k] = '\0';
            }
        }
        wiiu_log("[T14-WAIT] AppJobMgr waitAll #%u lr=0x%08x straggler w[%d]=0x%08x job=0x%08x vt=0x%08x del=0x%08x fn=0x%08x name='%s'\n",
                 sleeps, caller_lr, i, w, (uint32_t)job, jvt, jdel, jfn, name_buf[0] ? name_buf : "<null>");
    }
}
#endif

ACNH_HOT void hle_game_031fe930(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t pool      = (uint32_t)c->x[0];
    uint64_t caller_lr = c->x[30];
    (void)caller_lr;

    // Step 1: Exact paused-worker check (all workers paused -> return immediately)
    if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
        t14_pool_lock(c, pool, 0x031fe95cull);
    }
    uint32_t all_paused = 1u;
    int32_t  nworkers   = (int32_t)m_ld32(m, pool + 0x68u);
    if (nworkers != 0) {
        uint32_t warr = m_ldp32(m, pool + 0x70u);
        for (int32_t i = 0; i < nworkers; i++) {
            uint64_t w = m_ld64(m, warr + ((uint32_t)i << 3));
            if (t14_worker_is_paused(c, w, 0x031fe974ull) == 0u) {
                all_paused = 0u;
                break;
            }
        }
    }
    if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
        t14_pool_unlock(c, pool, 0x031fe9ecull);
    }
    if (all_paused != 0u) {
        return;
    }

    // Step 2: Exact paused-bucket early-return check
    uint32_t nbuckets = m_ld32(m, pool + 0x28u);
    if (nbuckets != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t b = 0u; b < nbuckets; b++) {
            uint32_t b_va = buckets + (b << 6);
            if (m_ld8(m, b_va) != 0u && m_ld64(m, b_va + 8u) != 0ull) {
                return;
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20/21 Site 1: Core-1 work-stealing + full-frame SoundUpdate overlap
    // ONLY for AppJobMgr's 2-worker pool!
    uint64_t app_jm = m_ld64(m, 0x04366478u);
    if (t14_va_in_arena(app_jm, 0x10ull) &&
        (uint64_t)pool == m_ld64(m, (uint32_t)app_jm + 8u) &&
        m_ld32(m, pool + 0x68u) == 2u) {

        // Sync deferred SoundUpdate BEFORE AppSys::PreCalc (LR == 0x01096808) so Frame N's
        // SoundUpdate (0x0204a440 -> 0x02046fa0 wiping unlocked BGMMgr+0xd8) never races
        // Frame N+1's SoundMgr::preCalc / XLink::preCalc / ActorMgr::calc (e.g. one-shot
        // tent placement CompFanfareState=0 at 0x01db38b0)! Still overlaps GPU swap +
        // TaskMgr::beforeCalc + FrontFrameCalc + PostCtrlMgrCalc + PreSceneParalell.
        int defer_sound = (caller_lr == 0x01096e58ull ||
                           (__atomic_load_n(&s_deferred_sound_pool, __ATOMIC_ACQUIRE) == pool &&
                            caller_lr == 0x01096724ull)) ? 1 : 0;

    recheck_app_pool:
        if (t14_rt_unwinding()) {
            t14_rt_unwind_point();
            return;
        }
        if (m_ld32(m, pool + 0x20u) != 0u) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
            c->sp             = (uint64_t)sp_va;

            while (m_ld32(m, pool + 0x20u) != 0u) {
                if (t14_rt_unwinding()) {
                    c->sp = saved_sp;
                    t14_rt_unwind_point();
                    return;
                }
                t14_pool_lock(c, pool, 0x031fe95cull);
                uint64_t job = 0ull;
                if (defer_sound != 0) {
                    // Never steal SoundUpdate (0x020512f0) on Core 1 during PostGSys /
                    // deferred PostCtrlMgrCalc / PreCalc; leave it for AppJobMgr workers!
                    job = t14_dequeue_non_sound_locked(c, pool);
                } else {
                    m_st64(m, sp_va + 0x00u, 0ull);
                    c->x[0] = (uint64_t)pool;
                    c->x[1] = (uint64_t)sp_va;
                    hle_game_031ff560(c);
                    job = m_ld64(m, sp_va + 0x00u);
                }

                if (job == 0ull) {
                    t14_pool_unlock(c, pool, 0x031fe9ecull);
                    break;
                }

                // Clear job->mWorker (0x03200fc0(job, 0)) and register stolen job in-flight
                // WHILE still holding pool lock so no worker can prematurely signal pool+0x38!
                uint8_t stolen_prio = t14_job_get_prio(c, job, 0x031ff804ull);
                int     stolen_slot = t14_stolen_begin(pool, stolen_prio);
                m_st64(m, (uint32_t)job + 0x28u, 0ull);
                t14_pool_unlock(c, pool, 0x031fe9ecull);

                t14_exec_stolen_job(c, pool, job, stolen_slot);
            }

            c->sp = saved_sp;
        }

        // Re-check under pool lock:
        //   - If queued == 0 && zero workers/stolen jobs in flight -> 0 wait!
        //   - If defer_sound and ONLY SoundUpdate (0x020512f0) remains queued and/or in-flight ->
        //     record its specific mc::Job* and defer wait until next-frame SoundMgr::calc (0x02055e70)!
        //   - If defer_sound and any non-SoundUpdate worker is busy -> wait on host-side
        //     s_t14_done_cv (signaled by hle_game_031fedf0), NEVER dereferencing non_sound_job+0x58
        //     after dropping the pool lock (eliminates UAF if job self-deletes in 0x03201010)!
        t14_pool_lock(c, pool, 0x031fe95cull);
        uint32_t queued         = m_ld32(m, pool + 0x20u);
        uint32_t busy           = 0u;
        uint32_t non_sound_busy = 0u;
        uint64_t sound_job      = 0ull;
        int32_t  nw             = (int32_t)m_ld32(m, pool + 0x68u);
        if (nw != 0) {
            uint32_t warr = m_ldp32(m, pool + 0x70u);
            for (int32_t i = 0; i < nw; i++) {
                uint32_t w = m_ldp32(m, warr + ((uint32_t)i << 3));
                if ((m_ld8(m, w + 0x104u) & 0x80u) != 0u) {
                    busy = 1u;
                    uint64_t wjob = m_ld64(m, w + 0x108u);
                    if (t14_is_sound_update_job(m, wjob)) {
                        sound_job = wjob;
                    } else {
                        non_sound_busy = 1u;
                    }
                }
            }
        }
        uint32_t stolen_busy = t14_pool_has_stolen(pool);
        if (queued == 0u && busy == 0u && stolen_busy == 0u) {
            if (__atomic_load_n(&s_deferred_sound_pool, __ATOMIC_ACQUIRE) == pool) {
                __atomic_store_n(&s_deferred_sound_job, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&s_deferred_sound_pool, 0u, __ATOMIC_RELEASE);
            }
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            return;
        }
        if (defer_sound != 0) {
            uint64_t queued_sound_job = 0ull;
            int has_non_sound = (queued != 0u)
                ? t14_scan_queued_locked(c, pool, &queued_sound_job)
                : 0;
            if (has_non_sound != 0 && m_ld64(m, pool + 0x78u) == 0ull) {
                t14_pool_unlock(c, pool, 0x031fe9ecull);
                goto recheck_app_pool;
            }
            if (non_sound_busy == 0u && has_non_sound == 0 && stolen_busy == 0u) {
                uint64_t sj = (sound_job != 0ull) ? sound_job : queued_sound_job;
                if (sj != 0ull) {
                    __atomic_store_n(&s_deferred_sound_job, (uint32_t)sj, __ATOMIC_RELAXED);
                    __atomic_store_n(&s_deferred_sound_pool, pool, __ATOMIC_RELEASE);
                } else if (__atomic_load_n(&s_deferred_sound_pool, __ATOMIC_ACQUIRE) == pool) {
                    __atomic_store_n(&s_deferred_sound_job, 0u, __ATOMIC_RELAXED);
                    __atomic_store_n(&s_deferred_sound_pool, 0u, __ATOMIC_RELEASE);
                }
                t14_pool_unlock(c, pool, 0x031fe9ecull);
                return;
            }
            if (non_sound_busy != 0u || stolen_busy != 0u) {
                t14_wait_pool_job_done_unlock(c, pool);
                if (t14_rt_unwinding()) {
                    t14_rt_unwind_point();
                    return;
                }
                goto recheck_app_pool;
            }
        }
        // Check if remaining queued items are only in paused buckets (avoid deadlocking)
        if (queued != 0u && busy == 0u && stolen_busy == 0u) {
            uint32_t nb = m_ld32(m, pool + 0x28u);
            uint32_t bs = m_ldp32(m, pool + 0x30u);
            for (uint32_t b = 0u; b < nb; b++) {
                uint32_t b_va = bs + (b << 6);
                if (m_ld8(m, b_va) != 0u && m_ld64(m, b_va + 8u) != 0ull) {
                    t14_pool_unlock(c, pool, 0x031fe9ecull);
                    return;
                }
            }
        }
        // Bounded straggler telemetry (max 8 log blocks, sampled every 60 sleeps)
        uint32_t sleeps = ++s_t14_waitall_sleeps;
        if (__builtin_expect(busy != 0u && s_t14_strag_logged < 8u && (sleeps % 60u) == 0u, 0)) {
            s_t14_strag_logged++;
            t14_log_straggler(m, pool, sleeps, (uint32_t)caller_lr);
        }
        t14_pool_unlock(c, pool, 0x031fe9ecull);
        if (t14_rt_unwinding()) {
            t14_rt_unwind_point();
            return;
        }
    }
#endif

    // Wait on pool's completion sead::Event at pool+0x38 (LightEvent at pool+0x58).
    t14_sead_event_wait(c, (uint64_t)pool + 0x38ull, c->x[30]);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__atomic_load_n(&s_deferred_sound_pool, __ATOMIC_ACQUIRE) == pool) {
        __atomic_store_n(&s_deferred_sound_job, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&s_deferred_sound_pool, 0u, __ATOMIC_RELEASE);
    }
#endif
}

void game_hot_hle_t14_sync_deferred_sound(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t pool = __atomic_exchange_n(&s_deferred_sound_pool, 0u, __ATOMIC_ACQ_REL);
    if (pool == 0u) {
        return;
    }
    uint32_t job = __atomic_exchange_n(&s_deferred_sound_job, 0u, __ATOMIC_ACQ_REL);
    if (!t14_va_in_arena((uint64_t)pool, 0x90ull) || !t14_va_in_arena((uint64_t)job, 0x80ull)) {
        return;
    }

    uint64_t saved_x[8];
    for (int i = 0; i < 8; i++) {
        saved_x[i] = c->x[i];
    }
    uint64_t saved_lr = c->x[30];
    uint8_t *m = c->mem;

    for (;;) {
        if (t14_rt_unwinding()) {
            break;
        }
        t14_pool_lock(c, pool, 0x031fe95cull);
        uint32_t st = m_ld32(m, job + 0x40u);
        if (st == 6u || st <= 1u) {
            // SoundUpdate already finished on a worker; pool lock guarantees acquire visibility.
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            break;
        }
        if (st == 2u) {
            // Still queued: dequeue & execute ONLY this single SoundUpdate job without touching
            // any newly-enqueued ItemLayerCacheUpdate jobs in the pool!
            int stolen = t14_dequeue_specific_job_locked(c, pool, job);
            int stolen_slot = -1;
            if (stolen) {
                uint8_t stolen_prio = t14_job_get_prio(c, (uint64_t)job, 0x031ff804ull);
                stolen_slot = t14_stolen_begin(pool, stolen_prio);
            }
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            if (stolen) {
                t14_exec_stolen_job(c, pool, (uint64_t)job, stolen_slot);
                break;
            }
            if (t14_rt_unwinding()) {
                break;
            }
            wiiu_sleep_ns(100000ull);
            continue;
        }
        // Running/finishing on a worker (state 3, 4, or 5): wait on host-side completion condvar
        // without dereferencing job+0x58 after dropping pool lock!
        t14_wait_pool_job_done_unlock(c, pool);
        if (t14_rt_unwinding()) {
            break;
        }
    }

    for (int i = 0; i < 8; i++) {
        c->x[i] = saved_x[i];
    }
    c->x[30] = saved_lr;
    if (t14_rt_unwinding()) {
        t14_rt_unwind_point();
    }
#else
    (void)c;
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
static inline void t14_acquire_fence(void) {
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}
#endif

// Wave W.4 Tent Light Fix 2A: Drain all pending/in-flight non-SoundUpdate jobs from
// AppJobMgr's 2-worker pool (specifically DynamicLightMgr::postCalc 0x0173d820) right
// before ModelScene::calc (0x02b4ced0) Stage 1, NEVER stealing SoundUpdate (0x020512f0).
// Lock-free ~100-200 ns fast path when 0 non-SoundUpdate jobs are pending/running;
// preserves full Cpu register state (x0..x31, sp, pc, nzcv, v0..v31) across the call.
void t14_drain_non_sound_app_jobs(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(c == NULL || c->mem == NULL || t14_rt_unwinding(), 0)) {
        return;
    }
    uint8_t *m = c->mem;
    if (!t14_va_in_arena(0x04366478ull, 8ull)) {
        return;
    }
    uint64_t app_jm = m_ld64(m, 0x04366478u);
    if (!t14_va_in_arena(app_jm, 0x10ull)) {
        return;
    }
    uint64_t pool64 = m_ld64(m, (uint32_t)app_jm + 8u);
    if (!t14_va_in_arena(pool64, 0x90ull)) {
        return;
    }
    uint32_t pool = (uint32_t)pool64;
    if (m_ld32(m, pool + 0x68u) != 2u) {
        return;
    }

    // Lock-free fast path (~100-200 ns, ZERO mutex contention):
    // In mc::JobWorker::calc_ (0x031fff60), bit 0x40 is set BEFORE dequeue decrements
    // pool+0x20 and bit 0x80 is set BEFORE bit 0x40 is cleared (all under pool lock).
    // Reading pool+0x20 == 0 followed by an acquire fence and confirming neither worker
    // has (0x40) or (0x80 && !SoundUpdate) guarantees all non-SoundUpdate jobs finished!
    if (m_ld32(m, pool + 0x20u) == 0u && t14_pool_has_stolen(pool) == 0u) {
        t14_acquire_fence();
        uint64_t warr64 = m_ld64(m, pool + 0x70u);
        if (t14_va_in_arena(warr64, 16ull)) {
            uint32_t warr       = (uint32_t)warr64;
            int      need_drain = 0;
            for (uint32_t i = 0u; i < 2u; i++) {
                uint64_t w64 = m_ld64(m, warr + (i << 3));
                if (!t14_va_in_arena(w64, 0x110ull)) {
                    need_drain = 1;
                    break;
                }
                uint32_t w  = (uint32_t)w64;
                uint8_t  wf = m_ld8(m, w + 0x104u);
                if ((wf & 0x40u) != 0u) {
                    need_drain = 1;
                    break;
                }
                if ((wf & 0x80u) != 0u) {
                    t14_acquire_fence();
                    uint64_t wjob = m_ld64(m, w + 0x108u);
                    t14_acquire_fence();
                    if (!t14_is_sound_update_job(m, wjob) || m_ld8(m, w + 0x104u) != wf) {
                        need_drain = 1;
                        break;
                    }
                }
            }
            if (!need_drain) {
                t14_acquire_fence();
                return;
            }
        }
    }

    // Slow path: save ALL guest CPU state (x0..x31, sp, pc, nzcv, v0..v31) so caller
    // (hle_game_02b4ced0) sees ZERO register corruption across stealing or locking!
    uint64_t saved_x[32];
    V128     saved_v[32];
    memcpy(saved_x, c->x, sizeof(saved_x));
    memcpy(saved_v, c->v, sizeof(saved_v));
    uint64_t saved_sp   = c->sp;
    uint64_t saved_pc   = c->pc;
    uint64_t saved_nzcv = c->nzcv;

    // Paused-worker check: never deadlock if all workers in pool are paused.
    t14_pool_lock(c, pool, 0x031fe95cull);
    uint32_t all_paused = 1u;
    {
        int32_t  nw_p   = (int32_t)m_ld32(m, pool + 0x68u);
        uint64_t warr_p = m_ld64(m, pool + 0x70u);
        if (nw_p > 0 && t14_va_in_arena(warr_p, (uint64_t)nw_p << 3)) {
            for (int32_t i = 0; i < nw_p; i++) {
                uint64_t w = m_ld64(m, (uint32_t)warr_p + ((uint32_t)i << 3));
                if (t14_va_in_arena(w, 0x110ull) &&
                    t14_worker_is_paused(c, w, 0x031fe974ull) == 0u) {
                    all_paused = 0u;
                    break;
                }
            }
        }
    }
    t14_pool_unlock(c, pool, 0x031fe9ecull);
    if (all_paused != 0u) {
        goto restore_and_return;
    }

    for (;;) {
        if (t14_rt_unwinding()) {
            break;
        }
        // Step A: Steal & execute queued non-SoundUpdate jobs on Core 1
        //         (NEVER stealing SoundUpdate 0x020512f0!).
        if (m_ld32(m, pool + 0x20u) != 0u) {
            uint64_t steal_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(steal_sp - 0x40ull);
            c->sp             = (uint64_t)sp_va;

            while (m_ld32(m, pool + 0x20u) != 0u) {
                if (t14_rt_unwinding()) {
                    c->sp = steal_sp;
                    goto restore_and_return;
                }
                t14_pool_lock(c, pool, 0x031fe95cull);
                uint64_t job = t14_dequeue_non_sound_locked(c, pool);
                if (job == 0ull) {
                    t14_pool_unlock(c, pool, 0x031fe9ecull);
                    break;
                }
                uint8_t stolen_prio = t14_job_get_prio(c, job, 0x031ff804ull);
                int     stolen_slot = t14_stolen_begin(pool, stolen_prio);
                m_st64(m, (uint32_t)job + 0x28u, 0ull);
                t14_pool_unlock(c, pool, 0x031fe9ecull);

                t14_exec_stolen_job(c, pool, job, stolen_slot);
            }
            c->sp = steal_sp;
        }

        // Step B: Re-check under pool lock whether any non-SoundUpdate job remains
        //         queued, running on a worker, or stolen in flight.
        t14_pool_lock(c, pool, 0x031fe95cull);
        uint32_t queued         = m_ld32(m, pool + 0x20u);
        uint32_t non_sound_busy = 0u;
        int32_t  nw             = (int32_t)m_ld32(m, pool + 0x68u);
        uint64_t warr64         = m_ld64(m, pool + 0x70u);
        if (nw > 0 && t14_va_in_arena(warr64, (uint64_t)nw << 3)) {
            uint32_t warr = (uint32_t)warr64;
            for (int32_t i = 0; i < nw; i++) {
                uint64_t w64 = m_ld64(m, warr + ((uint32_t)i << 3));
                if (!t14_va_in_arena(w64, 0x110ull)) {
                    continue;
                }
                uint32_t w = (uint32_t)w64;
                if ((m_ld8(m, w + 0x104u) & 0x80u) != 0u) {
                    uint64_t wjob = m_ld64(m, w + 0x108u);
                    if (!t14_is_sound_update_job(m, wjob)) {
                        non_sound_busy = 1u;
                    }
                }
            }
        }
        uint32_t stolen_busy = t14_pool_has_stolen(pool);
        int has_non_sound = (queued != 0u)
            ? t14_scan_queued_locked(c, pool, NULL)
            : 0;
        if (has_non_sound != 0 && m_ld64(m, pool + 0x78u) == 0ull) {
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            continue;
        }
        if (non_sound_busy == 0u && stolen_busy == 0u) {
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            break;
        }
        t14_wait_pool_job_done_unlock(c, pool);
    }

restore_and_return:
    memcpy(c->x, saved_x, sizeof(saved_x));
    memcpy(c->v, saved_v, sizeof(saved_v));
    c->sp   = saved_sp;
    c->pc   = saved_pc;
    c->nzcv = saved_nzcv;
#else
    (void)c;
#endif
}

// Wave W5.9: Scoped light-only Stage-1 drain for AppJobMgr's 2-worker pool.
// Drains/waits STRICTLY on DynamicLightMgr::postCalc (fn == 0x0173d820ull, < 80 us)
// right before ModelScene::calc (0x02b4ced0) Stage 1, leaving heavy non-light jobs
// (FrontFrameCalc 0x01096e70, ItemLayerCacheUpdate, critter spawners, SoundUpdate)
// untouched on AppJobMgr workers to finish asynchronously until end-of-frame waitAll.
// Lock-free ~100-200 ns fast path when 0 jobs are queued and neither worker is running
// DynamicLightMgr::postCalc; preserves full Cpu register state across the call.
void t14_drain_light_app_jobs(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(c == NULL || c->mem == NULL || t14_rt_unwinding(), 0)) {
        return;
    }
    uint8_t *m = c->mem;
    if (!t14_va_in_arena(0x04366478ull, 8ull)) {
        return;
    }
    uint64_t app_jm = m_ld64(m, 0x04366478u);
    if (!t14_va_in_arena(app_jm, 0x10ull)) {
        return;
    }
    uint64_t pool64 = m_ld64(m, (uint32_t)app_jm + 8u);
    if (!t14_va_in_arena(pool64, 0x90ull)) {
        return;
    }
    uint32_t pool = (uint32_t)pool64;
    if (m_ld32(m, pool + 0x68u) != 2u) {
        return;
    }

    // Lock-free fast path (~100-200 ns, ZERO mutex contention):
    // When queue is empty (pool+0x20 == 0), no stolen job is in flight, and neither
    // worker is mid-dequeue (bit 0x40), in post-exec null-wjob teardown (0x80 && wjob==0),
    // or actively running DynamicLightMgr::postCalc (0x80 && fn == 0x0173d820ull),
    // DynamicLightMgr::postCalc is guaranteed finished!
    if (m_ld32(m, pool + 0x20u) == 0u && t14_pool_has_stolen(pool) == 0u) {
        t14_acquire_fence();
        uint64_t warr64 = m_ld64(m, pool + 0x70u);
        if (t14_va_in_arena(warr64, 16ull)) {
            uint32_t warr       = (uint32_t)warr64;
            int      need_drain = 0;
            for (uint32_t i = 0u; i < 2u; i++) {
                uint64_t w64 = m_ld64(m, warr + (i << 3));
                if (!t14_va_in_arena(w64, 0x110ull)) {
                    need_drain = 1;
                    break;
                }
                uint32_t w  = (uint32_t)w64;
                uint8_t  wf = m_ld8(m, w + 0x104u);
                if ((wf & 0x40u) != 0u) {
                    need_drain = 1;
                    break;
                }
                if ((wf & 0x80u) != 0u) {
                    t14_acquire_fence();
                    uint64_t wjob = m_ld64(m, w + 0x108u);
                    t14_acquire_fence();
                    if (wjob == 0ull || t14_is_dynamic_light_job(m, wjob) ||
                        m_ld8(m, w + 0x104u) != wf || m_ld64(m, w + 0x108u) != wjob) {
                        need_drain = 1;
                        break;
                    }
                }
            }
            if (!need_drain) {
                t14_acquire_fence();
                return;
            }
        }
    }

    // Slow path: save ALL guest CPU state (x0..x31, sp, pc, nzcv, v0..v31) so caller
    // (hle_game_02b4ced0) sees ZERO register corruption across stealing or locking!
    uint64_t saved_x[32];
    V128     saved_v[32];
    memcpy(saved_x, c->x, sizeof(saved_x));
    memcpy(saved_v, c->v, sizeof(saved_v));
    uint64_t saved_sp   = c->sp;
    uint64_t saved_pc   = c->pc;
    uint64_t saved_nzcv = c->nzcv;

    for (;;) {
        if (t14_rt_unwinding()) {
            break;
        }
        t14_pool_lock(c, pool, 0x031fe95cull);

        uint32_t light_busy = 0u;
        uint32_t all_paused = 1u;
        int32_t  nw         = (int32_t)m_ld32(m, pool + 0x68u);
        uint64_t warr64     = m_ld64(m, pool + 0x70u);
        if (nw > 0 && t14_va_in_arena(warr64, (uint64_t)nw << 3)) {
            uint32_t warr = (uint32_t)warr64;
            for (int32_t i = 0; i < nw; i++) {
                uint64_t w64 = m_ld64(m, warr + ((uint32_t)i << 3));
                if (!t14_va_in_arena(w64, 0x110ull)) {
                    continue;
                }
                uint32_t w = (uint32_t)w64;
                if (t14_worker_is_paused(c, w64, 0x031fe974ull) == 0u) {
                    all_paused = 0u;
                }
                if ((m_ld8(m, w + 0x104u) & 0x80u) != 0u) {
                    uint64_t wjob = m_ld64(m, w + 0x108u);
                    if (t14_is_dynamic_light_job(m, wjob)) {
                        light_busy = 1u;
                    }
                }
            }
        }
        if (all_paused != 0u) {
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            break;
        }

        // Step A: Steal & execute queued DynamicLightMgr::postCalc (0x0173d820ull) ONLY;
        //         leave FrontFrameCalc, ItemLayerCacheUpdate, critter spawners, and SoundUpdate untouched!
        uint64_t light_job = 0ull;
        if (m_ld32(m, pool + 0x20u) != 0u) {
            light_job = t14_dequeue_light_locked(c, pool);
        }
        if (light_job != 0ull) {
            uint8_t stolen_prio = t14_job_get_prio(c, light_job, 0x031ff804ull);
            int     stolen_slot = t14_stolen_begin(pool, stolen_prio);
            m_st64(m, (uint32_t)light_job + 0x28u, 0ull);
            t14_pool_unlock(c, pool, 0x031fe9ecull);

            t14_exec_stolen_job(c, pool, light_job, stolen_slot);
            continue;
        }

        // Step B: Wait ONLY if a worker is running DynamicLightMgr::postCalc
        //         (or a custom sorter kept a light job queued).
        int has_queued_light = (m_ld32(m, pool + 0x20u) != 0u &&
                                m_ld64(m, pool + 0x78u) != 0ull)
            ? t14_scan_queued_light_locked(c, pool)
            : 0;
        if (light_busy == 0u && has_queued_light == 0) {
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            break;
        }
        t14_wait_pool_job_done_unlock(c, pool);
    }

    memcpy(c->x, saved_x, sizeof(saved_x));
    memcpy(c->v, saved_v, sizeof(saved_v));
    c->sp   = saved_sp;
    c->pc   = saved_pc;
    c->nzcv = saved_nzcv;
#else
    (void)c;
#endif
}

// ============================================================================
// 4. 0x03200b70: mc::Job::request (ares / AppJobMgr enqueue wrapper)
//    Direct hle_game_031ff260 + LightEvent clear/wait on Wii U.
// ============================================================================

ACNH_HOT void hle_game_03200b70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t job = (uint32_t)c->x[0];
    uint32_t req = (uint32_t)c->x[1];

    if (m_ld64(m, req + 0x10u) == 0ull && m_ld64(m, req + 0x18u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t self_requeue = 0u;
    uint64_t worker       = m_ld64(m, job + 0x28u);
    if (worker != 0ull && m_ld32(m, job + 0x40u) == 5u) {
        uint32_t tls_holder = m_ldp32(m, m_ldp32(m, 0x042d1f90u));
        uint32_t tls_slot   = m_ld32(m, tls_holder + 0x68u);
        c->x[0] = (uint64_t)tls_slot;
        t14_call(c, 0x0320e5c0ull, 0x03200bc4ull);
        self_requeue = (worker == c->x[0]) ? 1u : 0u;
    }

    uint32_t state = m_ld32(m, job + 0x40u);
    int state_ok   = (state <= 6u) && (((1u << state) & 0x43u) != 0u);
    if (!state_ok && self_requeue == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint8_t sync_flag = m_ld8(m, req + 9u);
    uint8_t flags     = m_ld8(m, job + 9u);
    if (sync_flag != 0u || m_ld8(m, req + 8u) != 0u) {
        flags = (uint8_t)(flags | 1u);
    } else {
        flags = (uint8_t)(flags & 0xfeu);
    }
    m_st8(m, job + 9u, flags);

    if (m_ld8(m, req + 9u) == 0u) {
        flags = (uint8_t)(flags & 0xfdu);
    } else {
        flags = (uint8_t)(flags | 2u);
    }
    m_st8(m, job + 9u, flags);

    if (m_ld64(m, job + 0x50u) != 0ull || m_ld64(m, job + 0x48u) != 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    if ((flags & 1u) != 0u) {
        t14_sead_event_clear(c, (uint64_t)job + 0x58ull, 0x03200c50ull);
    }

    uint64_t pool = m_ld64(m, req + 0x18u);
    m_st64(m, job + 0x20u, pool);
    if (pool == 0ull) {
        uint32_t req_w = m_ldp32(m, req + 0x10u);
        pool = m_ld64(m, req_w + 0x180u);
        m_st64(m, job + 0x20u, pool);
        m_st64(m, req + 0x18u, pool);
    }

    m_st64(m, job + 0x18u, m_ld64(m, req + 0x28u));
    m_st64(m, job + 0x10u, m_ld64(m, req + 0x20u));
    m_st64(m, job + 0x38u, m_ld64(m, req + 0x30u));
    m_st64(m, job + 0x30u, m_ld64(m, req + 0x38u));

    c->x[0] = (uint64_t)job + 0x88ull;
    c->x[1] = (uint64_t)req + 0x40ull;
    t14_call(c, 0x029904f0ull, 0x03200c98ull);

    uint64_t vfn28 = m_ld64(m, m_ldp32(m, job) + 0x28u);
    c->x[0] = (uint64_t)job;
    c->x[1] = (uint64_t)req;
    t14_call(c, vfn28, 0x03200cacull);

    if (m_ld8(m, req + 9u) != 0u) {
        c->x[0] = m_ld64(m, job + 0x20u);
        t14_call(c, 0x031fefa0ull, 0x03200cbcull);
        if (c->x[0] != 0ull) {
            uint64_t sync_ctx = c->x[0];
            c->x[0] = (uint64_t)job;
            c->x[1] = sync_ctx;
            t14_call(c, 0x03200da0ull, 0x03200cccull);
            c->sp   = saved_sp;
            c->x[0] = 1ull;
            return;
        }
    }

    m_st8(m,  sp_va + 0u, m_ld8(m, req + 0x0au));
    m_st64(m, sp_va + 8u, (uint64_t)job);
    c->x[0] = m_ld64(m, job + 0x20u);
    c->x[1] = (uint64_t)sp_va;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_031ff260(c);
#else
    t14_call(c, 0x031ff260ull, 0x03200cfcull);
#endif
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    if (m_ld8(m, req + 9u) != 0u) {
        t14_sead_event_wait(c, (uint64_t)job + 0x58ull, 0x03200d10ull);
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 5-6. Site 4: 0x015397c0 & 0x01539890 (FieldGrass/Plant/Ground RenderCache)
//      Wave K/L3: Bypass AsysParalellExecutor completely (eliminates WAIT_ARBITER +
//      pool+0x80 CriticalSection + Core-0 AsysParSub1 wakeup)!
//        - Pass 1 (0x01539320): Wave L3 runs strictly inline on Core 1 (99%-empty
//          1-load quick-skip loop; eliminates Core-2 wake/join #1 completely!).
//        - Pass 2 (0x015395f0): When c_total <= 128 (matching t11_wk.c worker_stop
//          = c_total - 128), g_audren_active != 0, or not on Core 1: run inline on
//          Core 1. Otherwise fan out across Core 1 + idle AcnhMsC2 (Core 2) via
//          t12_c2_mainscene_submit / join, sharing the exact guest atomic cursor
//          [self+0xf8] and unique slot {0, 1} via g_frc_slot.
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
#define T14_FRC_C2_MIN_TILES 128

static inline int32_t t14_frc_pass2_tile_count(const uint8_t *m, uint32_t self) {
    uint32_t x20 = m_ldp32(m, self + 0x100u);
    if (!t14_va_in_arena((uint64_t)x20, 0x30ull)) return 0;
    int32_t g_min_x = (int32_t)m_ld32(m, self + 0xe0u);
    int32_t g_min_y = (int32_t)m_ld32(m, self + 0xe4u);
    int32_t g_max_x = (int32_t)m_ld32(m, self + 0xf0u);
    int32_t g_max_y = (int32_t)m_ld32(m, self + 0xf4u);
    if (g_min_x > g_max_x || g_min_y > g_max_y) return 0;
    int32_t r_min_x = (int32_t)m_ld32(m, x20 + 0x18u);
    int32_t r_min_y = (int32_t)m_ld32(m, x20 + 0x1cu);
    int32_t r_max_x = (int32_t)m_ld32(m, x20 + 0x28u);
    int32_t r_max_y = (int32_t)m_ld32(m, x20 + 0x2cu);
    int32_t c_min_x = (g_min_x > r_min_x) ? g_min_x : r_min_x;
    int32_t c_min_y = (g_min_y > r_min_y) ? g_min_y : r_min_y;
    int32_t c_max_x = (g_max_x < r_max_x) ? g_max_x : r_max_x;
    int32_t c_max_y = (g_max_y < r_max_y) ? g_max_y : r_max_y;
    if (c_min_x > c_max_x || c_min_y > c_max_y) return 0;
    return ((c_max_y - c_min_y) + 1) * ((c_max_x - c_min_x) + 1);
}

static void t14_frc_c2_pass2(Cpu *c, uint64_t self_va, uint64_t unused) {
    (void)unused;
    c->x[0] = self_va;
    hle_game_015395f0(c);
}

static void t14_frc_c0_pass2(Cpu *c, uint64_t self_va, uint64_t unused) {
    (void)unused;
    c->x[0] = self_va;
    hle_game_015395f0(c);
}
#endif

volatile uint32_t g_frc_active = 0u;
volatile uint32_t g_frc_slot   = 0u;

uint32_t game_hot_hle_t14_frc_alloc_slot(void) {
    uint32_t slot;
#ifdef __WIIU__
    uint32_t tmp;
    volatile uint32_t *ptr = &g_frc_slot;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   addi   %1, %0, 1\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&b"(slot), "=&b"(tmp), "+m"(*ptr)
        : "r"(ptr)
        : "cc", "memory"
    );
#else
    slot = __atomic_fetch_add(&g_frc_slot, 1u, __ATOMIC_ACQ_REL);
#endif
    return (slot > 2u) ? 2u : slot;
}

ACNH_HOT void hle_game_01539890(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp_va;

    // [x29 - 0x20] = sp_va + 0x50 (smart handle); [x29 - 0x16] = sp_va + 0x5a (valid byte)
    uint32_t handle_va = sp_va + 0x50u;
    c->x[0] = (uint64_t)handle_va;
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x015398b8ull;
        hle_game_0103fe00(c);
        c->x[30] = saved_lr;
    }
#else
    t14_call(c, 0x0103fe00ull, 0x015398b8ull);
#endif

    uint64_t actor = m_ld64(m, handle_va);
    if (actor != 0ull) {
        uint32_t guard_va = m_ldp32(m, 0x042d1d70u);
        if (__builtin_expect((t14_lda8(c, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t14_call(c, 0x0320e3e0ull, 0x015399d8ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_val = m_ld64(m, 0x042d1620u) + 0x10ull;
                uint32_t rtti_dst = m_ldp32(m, 0x042d1d78u);
                m_st64(m, rtti_dst, rtti_val);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042d1d70u);
                t14_call(c, 0x0320e3f0ull, 0x01539a08ull);
            }
        }
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t14_call(c, vfn20, 0x015398e4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp_va + 0x5au, 0u);
        }
    }

    if (m_ld8(m, sp_va + 0x5au) != 0u && m_ld64(m, handle_va) != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave N Arch 1 E2: Inline all 8 setup/teardown calls in 0x01539890:
        //   0x01133c80 (-> 0x01040080/0x01062e50), 0x0152bd40, 0x0152c400,
        //   0x0156be40, 0x0156c010, and dead stack dtors 0x0156bf80 / 0x0152c0e0.
        uint64_t pos_ptr = m_ld64(m, 0x042d2b50u);
        {
            uint32_t act32 = m_ldp32(m, handle_va);
            uint32_t hval  = m_ld32(m, act32 + 0x274u);
            uint32_t amgr  = m_ldp32(m, m_ldp32(m, 0x042d0de0u));
            uint32_t sub_a = 0u;
            if (amgr != 0u && hval != 0u) {
                uint32_t tbl  = m_ldp32(m, amgr + 0x1c0u);
                uint32_t arr  = m_ldp32(m, tbl + 8u);
                uint32_t cand = m_ldp32(m, arr + (((hval >> 20) & 0xfffu) << 3));
                if (cand != 0u &&
                    (m_ld32(m, cand + 0x248u) & 2u) == 0u &&
                    m_ld32(m, cand + 0x230u) == hval) {
                    sub_a = cand;
                }
            }
            if (sub_a != 0u) {
                uint32_t g2 = m_ldp32(m, 0x042d1dd8u);
                if (__builtin_expect((t14_lda8(c, g2) & 1u) == 0u, 0)) {
                    c->x[0] = (uint64_t)g2;
                    t14_call(c, 0x0320e3e0ull, 0x01133d30ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, m_ldp32(m, 0x042d1de0u), m_ld64(m, 0x042d1620u) + 0x10ull);
                        c->x[0] = (uint64_t)m_ldp32(m, 0x042d1dd8u);
                        t14_call(c, 0x0320e3f0ull, 0x01133d60ull);
                    }
                }
                uint64_t sub_v20 = m_ld64(m, m_ldp32(m, sub_a) + 0x20u);
                c->x[0] = (uint64_t)sub_a;
                c->x[1] = m_ld64(m, 0x042d1de0u);
                t14_call(c, sub_v20, 0x01133cccull);
                if ((c->x[0] & 1ull) != 0ull) {
                    pos_ptr = (uint64_t)(sub_a + 0x2a8u);
                }
            }
        }

        // Exact inlined 0x0152bd40(pos_ptr, 0x3a, 0x64) + 0x0152c400({0,-10}) +
        // 0x0156be40 (half-floor + min/max) + 0x0156c010 (store bounds at self+0xe0..0xf7)
        {
            const float s8 = 5.0f;
            const float s3 = 0.5f;
            const float s4 = s8 * s3; // 2.5f
            const float ox = (((float)0x3a * s3) * s8) - s4; // 142.5f
            const float oz = (((float)0x64 * s3) * s8) - s4; // 247.5f
            float fx = m_ldf32(m, (uint32_t)pos_ptr + 0u) - ox;
            float fz = m_ldf32(m, (uint32_t)pos_ptr + 8u) - oz;
            int32_t ux = t14_fcvtzs_i32((float)t14_fcvtzs_i32(fx) / 5.0f) - ((fx < 0.0f) ? 1 : 0);
            int32_t uz = t14_fcvtzs_i32((float)t14_fcvtzs_i32(fz) / 5.0f) - ((fz < 0.0f) ? 1 : 0);

            int32_t min_ux = ux;
            int32_t min_uz = uz - 10;
            int32_t max_ux = ux + 0x3a - 1;
            int32_t max_uz = (uz + 0x64 - 1) - 10;

            int32_t gx0 = t14_half_floor(min_ux);
            int32_t gz0 = t14_half_floor(min_uz);
            int32_t gx1 = t14_half_floor(max_ux);
            int32_t gz1 = t14_half_floor(max_uz);

            int32_t lo_x = (gx0 < gx1) ? gx0 : gx1;
            int32_t hi_x = (gx0 < gx1) ? gx1 : gx0;
            int32_t lo_z = (gz0 < gz1) ? gz0 : gz1;
            int32_t hi_z = (gz0 < gz1) ? gz1 : gz0;

            m_st32(m, self + 0xe0u, (uint32_t)lo_x);
            m_st32(m, self + 0xe4u, (uint32_t)lo_z);
            m_st32(m, self + 0xf0u, (uint32_t)hi_x);
            m_st32(m, self + 0xf4u, (uint32_t)hi_z);
        }

        m_st32(m, self + 0xf8u, 0u);

        uint64_t exec = m_ld64(m, m_ldp32(m, 0x042d3d68u));
        if (exec != 0ull) {
            if (__builtin_expect(m_ld64(m, self + 0x80u) == 0x015395f0ull &&
                                 m_ld64(m, self + 0x78u) == (uint64_t)self, 1)) {
                if (__builtin_expect(!t14_opaque_2d_overlay_active(), 1)) {
                    int32_t c_total = t14_frc_pass2_tile_count(m, self);
                    // Wave N Arch 1 E2 + Wave W C2#4a: Precompute shared 32B 4x4 block frustum/shadow
                    // bitmap ONCE on Core 1 before optional 3-way (C1+C2+C0) fan-out with automatic
                    // Core 0 fallback when Core 2 is busy on AudRen (read-only during execution!).
                    game_hot_hle_t11_frc_prep_blk_bitmap(m, self);
                    bool can_par = (c_total > T14_FRC_C2_MIN_TILES &&
                                    wiiu_current_core() == WIIU_CORE_MAIN);
                    // Wave W.8.2: Gate C2 submit on !t14_audren_busy_or_near() so prio-8 ACNHAudrenC2
                    // does not preempt prio-13 AcnhMsC2 mid-block and stall Core 1 join (routes to want_c0).
                    bool want_c2 = can_par && !t14_audren_busy_or_near();
                    // Wave W5.9: Re-enable strictly idle-GX2-guarded Core-0 FRC Pass 2 fallback on Real
                    // Wii U too (gated on BOTH g_gx2_replaying == 0 AND g_gx2_fifo_pending == 0);
                    // Core 0 checks t11_gx2_busy() at every 4x4 block boundary and yields in < 40 us.
                    bool want_c0 = can_par &&
                                   (__atomic_load_n(&g_gx2_replaying, __ATOMIC_RELAXED) == 0u) &&
                                   (t14_gx2_fifo_pending() == 0u);
                    bool c2_submitted = false;
                    bool c0_submitted = false;
                    if (want_c2 || want_c0) {
                        __atomic_store_n(&g_frc_slot, 0u, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_frc_active, 1u, __ATOMIC_RELEASE);
                        if (want_c2) {
                            c2_submitted = t12_c2_mainscene_submit(t14_frc_c2_pass2, (uint64_t)self, 0ull);
                        }
                        if (want_c0) {
                            c0_submitted = t12_c0_mainscene_submit_bg(t14_frc_c0_pass2, (uint64_t)self, 0ull);
                        }
                        if (!c2_submitted && !c0_submitted) {
                            __atomic_store_n(&g_frc_active, 0u, __ATOMIC_RELEASE);
                        }
                    }
                    c->x[0] = (uint64_t)self;
                    hle_game_015395f0(c);
                    if (c2_submitted) {
                        t12_c2_mainscene_join();
                    }
                    if (c0_submitted) {
                        t12_c0_mainscene_join();
                    }
                    if (c2_submitted || c0_submitted) {
                        __atomic_store_n(&g_frc_active, 0u, __ATOMIC_RELEASE);
                        game_hot_hle_t11_frc_finish_c2_handoff(c, self);
                    }
                    game_hot_hle_t11_frc_clear_blk_bitmap();
                }
            } else {
                c->x[0] = exec;
                c->x[1] = 1ull;
                t14_call(c, 0x010c29b0ull, 0x01539970ull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x70ull;
                t14_call(c, 0x010c2a10ull, 0x0153997cull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x90ull;
                t14_call(c, 0x010c2a10ull, 0x01539988ull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0xb0ull;
                t14_call(c, 0x010c2a10ull, 0x01539994ull);
                c->x[0] = exec;
                t14_call(c, 0x010c2a90ull, 0x0153999cull);
            }
        }
#else
        c->x[0] = m_ld64(m, handle_va);
        t14_call(c, 0x01133c80ull, 0x01539900ull);
        uint64_t pos_ptr = c->x[0];

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = pos_ptr;
        c->x[2] = 0x3aull;
        c->x[3] = 0x64ull;
        t14_call(c, 0x0152bd40ull, 0x01539914ull);

        uint64_t vtbl_ofs = m_ld64(m, 0x042d1598u) + 0x10ull;
        m_st64(m, sp_va + 0x00u, vtbl_ofs);
        m_st64(m, sp_va + 0x08u, 0xfffffff600000000ull); // { x = 0, y = -10 }

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)sp_va;
        t14_call(c, 0x0152c400ull, 0x01539938ull);

        c->x[0] = (uint64_t)sp_va;
        c->x[1] = (uint64_t)(sp_va + 0x28u);
        t14_call(c, 0x0156be40ull, 0x01539944ull);

        c->x[0] = (uint64_t)self + 0xd0ull;
        c->x[1] = (uint64_t)sp_va;
        t14_call(c, 0x0156c010ull, 0x01539950ull);

        m_st32(m, self + 0xf8u, 0u);

        uint64_t exec = m_ld64(m, m_ldp32(m, 0x042d3d68u));
        if (exec != 0ull) {
            c->x[0] = exec;
            c->x[1] = 1ull;
            t14_call(c, 0x010c29b0ull, 0x01539970ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x70ull;
            t14_call(c, 0x010c2a10ull, 0x0153997cull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x90ull;
            t14_call(c, 0x010c2a10ull, 0x01539988ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0xb0ull;
            t14_call(c, 0x010c2a10ull, 0x01539994ull);

            c->x[0] = exec;
            t14_call(c, 0x010c2a90ull, 0x0153999cull);
        }

        c->x[0] = (uint64_t)sp_va;
        t14_call(c, 0x0156bf80ull, 0x015399a4ull);

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        t14_call(c, 0x0152c0e0ull, 0x015399acull);
#endif
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)handle_va;
    t14_call(c, 0x01040040ull, 0x015399b4ull);
#endif

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_015397c0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t got  = m_ldp32(m, 0x042d1ba8u);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t saved_lr = c->x[30];
        c->x[0] = m_ld64(m, got);
        c->x[1] = 0ull;
        c->x[30] = 0x015397e4ull;
        hle_game_01565070(c);
        uint64_t r0 = c->x[0];
        m_st64(m, self + 0x100u, (r0 != 0ull) ? m_ld64(m, (uint32_t)r0 + 0xa8u) : 0ull);
        m_st64(m, self + 0x108u, (r0 != 0ull) ? m_ld64(m, (uint32_t)r0 + 0xb0u) : 0ull);
        c->x[30] = saved_lr;
    }
#else
    c->x[0] = m_ld64(m, got);
    c->x[1] = 0ull;
    t14_call(c, 0x01565070ull, 0x015397e4ull);
    uint64_t r0 = c->x[0];
    m_st64(m, self + 0x100u, (r0 != 0ull) ? m_ld64(m, (uint32_t)r0 + 0xa8u) : 0ull);

    c->x[0] = m_ld64(m, got);
    c->x[1] = 0ull;
    t14_call(c, 0x01565070ull, 0x01539804ull);
    uint64_t r1 = c->x[0];
    m_st64(m, self + 0x108u, (r1 != 0ull) ? m_ld64(m, (uint32_t)r1 + 0xb0u) : 0ull);
#endif

    if ((m_ld8(m, self + 8u) & 1u) == 0u) {
        return;
    }

    m_st32(m, self + 0xf8u, 0u);

    uint64_t exec = m_ld64(m, m_ldp32(m, 0x042d3d68u));
    if (exec != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(m_ld64(m, self + 0x20u) == 0x01539320ull &&
                             m_ld64(m, self + 0x18u) == (uint64_t)self, 1)) {
            if (__builtin_expect(!t14_opaque_2d_overlay_active(), 1)) {
                // Wave L3: Pass 1 (0x01539320) is a 99%-empty 1-load skip loop — run strictly
                // inline on Core 1 (replaces Wave K t12_c2_mainscene_submit(t14_frc_c2_pass1, ...)
                // to eliminate Core-2 wake/join #1 completely!).
                c->x[0] = (uint64_t)self;
                hle_game_01539320(c);
            }
        } else {
            c->x[0] = exec;
            c->x[1] = 1ull;
            t14_call(c, 0x010c29b0ull, 0x01539854ull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x10ull;
            t14_call(c, 0x010c2a10ull, 0x01539860ull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x30ull;
            t14_call(c, 0x010c2a10ull, 0x0153986cull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x50ull;
            t14_call(c, 0x010c2a10ull, 0x01539878ull);
            c->x[0] = exec;
            t14_call(c, 0x010c2a90ull, 0x01539880ull);
        }
#else
        c->x[0] = exec;
        c->x[1] = 1ull;
        t14_call(c, 0x010c29b0ull, 0x01539854ull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x10ull;
        t14_call(c, 0x010c2a10ull, 0x01539860ull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x30ull;
        t14_call(c, 0x010c2a10ull, 0x0153986cull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x50ull;
        t14_call(c, 0x010c2a10ull, 0x01539878ull);

        c->x[0] = exec;
        t14_call(c, 0x010c2a90ull, 0x01539880ull);
#endif
    }

    c->x[0] = (uint64_t)self;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01539890(c);
#else
    t14_call(c, 0x01539890ull, c->x[30]);
#endif
}

// ============================================================================
// 7. Wave J: Safe 1-Frame Deferred DoubutsugoMgr::sync (0x0201c830) +
//    Submitter (0x0201d1c0) & Destructor (0x0201a7f0) Barrier Wrappers
// ============================================================================
// Verified directly from ACNH v1.0.0 main ARM64 disassembly:
//   - 0x0201c830 (DoubutsugoMgr::sync, 15 insns):
//       bl 0x03200f50(this + 0xbf3b0)    // mc::Job::wait -> sead::Event::wait(+0x58) -> LightEvent(+0x78)
//       bl 0x0201de90(this + 0xe30)      // post-sync state advance
//       strb wzr, [0x04602ebc]           // clear global Doubutsugo job-in-flight flag
//   - 0x0201d1c0 (DoubutsugoMgr::submit): checks [0x04602ebc], sets =1, requests mc::Job at this+0xbf3b0
//   - 0x0201a7f0 (DoubutsugoMgr::~DoubutsugoMgr): destroys this+0xbf3b0 (0x03200a40) & this+0xe30
//
// During 3D gameplay (g_nvn_last_frame_draws >= 50u), if the Doubutsugo Blend worker job is still
// running at 0x0201c830, record s_deferred_doubutsugo_mgr and return immediately without blocking
// Core 1. Sync completes before the next frame's SoundMgr::calc (0x02055e70), before any
// DoubutsugoMgr::submit (0x0201d1c0), or before DoubutsugoMgr::~DoubutsugoMgr (0x0201a7f0).

#ifndef GAME_HOT_HLE_STANDALONE
static volatile uint32_t s_deferred_doubutsugo_mgr = 0u;

static inline uint32_t t14_xchg_u32(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   stwcx. %3, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&b"(old), "+m"(*ptr)
        : "r"(ptr), "r"(val)
        : "cc", "memory"
    );
    return old;
#else
    return __atomic_exchange_n(ptr, val, __ATOMIC_ACQ_REL);
#endif
}
#endif

void game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(__atomic_load_n(&s_deferred_doubutsugo_mgr, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return;
    }
    uint32_t mgr_va = t14_xchg_u32(&s_deferred_doubutsugo_mgr, 0u);
    if (mgr_va == 0u) {
        return;
    }

    uint64_t saved_x[8];
    V128     saved_v[8];
    for (int i = 0; i < 8; i++) {
        saved_x[i] = c->x[i];
        saved_v[i] = c->v[i];
    }
    uint64_t saved_lr = c->x[30];
    uint8_t *m        = c->mem;
    uint64_t job_va   = (uint64_t)mgr_va + 0xbf3b0ull;

    // Wait for Doubutsugo Blend worker to finish and signal job's sead::Event (job + 0x58).
    t14_sead_event_wait(c, job_va + 0x58ull, 0x0201c850ull);

    // Synchronize with worker's post-signal cleanup (vtable[+0x48], updateDoneEvents)
    // before DoubutsugoMgr::submit re-requests or dtor destroys the mc::Job.
    uint64_t pool = m_ld64(m, (uint32_t)job_va + 0x20u);
    if (t14_va_in_arena(pool, 0x90ull)) {
        t14_pool_lock(c, (uint32_t)pool, 0x031fe95cull);
        t14_pool_unlock(c, (uint32_t)pool, 0x031fe9ecull);
    }

    // Complete original 0x0201c830 epilogue: 0x0201de90(mgr + 0xe30) and [0x04602ebc] = 0.
    c->x[0] = (uint64_t)mgr_va + 0xe30ull;
    t14_call(c, 0x0201de90ull, 0x0201c858ull);
    m_st8(m, 0x04602ebcu, 0u);

    for (int i = 0; i < 8; i++) {
        c->x[i] = saved_x[i];
        c->v[i] = saved_v[i];
    }
    c->x[30] = saved_lr;
#else
    (void)c;
#endif
}

ACNH_HOT void hle_game_0201c830(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t mgr_va = (uint32_t)c->x[0];
    uint64_t job_va = (uint64_t)mgr_va + 0xbf3b0ull;

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = job_va;
    t14_call(c, 0x03200f50ull, 0x0201c850ull);
    c->x[0] = (uint64_t)mgr_va + 0xe30ull;
    t14_call(c, 0x0201de90ull, 0x0201c858ull);
    m_st8(m, 0x04602ebcu, 0u);
#else
    // Drain any stale deferred sync first if 0x0201c830 is invoked twice without an intervening sync.
    if (__builtin_expect(__atomic_load_n(&s_deferred_doubutsugo_mgr, __ATOMIC_ACQUIRE) != 0u, 0)) {
        game_hot_hle_t14_sync_deferred_doubutsugo(c);
    }

    uint64_t ev_va = job_va + 0x58ull; // sead::Event* at this + 0xbf408
    if (g_nvn_last_frame_draws >= 50u && mgr_va != 0u) {
        // Non-blocking check on nn::os::LightEventType (sead::Event + 0x20 = this + 0xbf428).
        c->x[0] = ev_va + 0x20ull;
        hle_nn_os_try_wait_light_event(c);
        if (c->x[0] == 0ull) {
            // Worker still running on Core 2/0: defer sync to next-frame SoundMgr::calc / submit / dtor!
            __atomic_store_n(&s_deferred_doubutsugo_mgr, mgr_va, __ATOMIC_RELEASE);
            return;
        }
    } else {
        // Boot / loading / scene transition (< 50 draws): exact blocking wait.
        t14_sead_event_wait(c, ev_va, 0x0201c850ull);
    }

    c->x[0] = (uint64_t)mgr_va + 0xe30ull;
    t14_call(c, 0x0201de90ull, 0x0201c858ull);
    m_st8(m, 0x04602ebcu, 0u);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wrapper hooks (NOT pure replacements): drain any deferred Doubutsugo sync BEFORE
// original 0x0201d1c0 (submitter) checks [0x04602ebc] or 0x0201a7f0 (dtor) destroys the manager.
static void hle_wrap_0201d1c0(Cpu *c) {
    game_hot_hle_t14_sync_deferred_doubutsugo(c);
    GuestFn orig = dispatch_lookup(0x0201d1c0ull);
    if (orig) {
        orig(c);
    }
}

static void hle_wrap_0201a7f0(Cpu *c) {
    game_hot_hle_t14_sync_deferred_doubutsugo(c);
    GuestFn orig = dispatch_lookup(0x0201a7f0ull);
    if (orig) {
        orig(c);
    }
}
#endif

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t14_wait_table[] = {
    { 0x031fe930u, hle_game_031fe930, "game_031fe930_mc_JobPool_waitAll" },
    { 0x031ff560u, hle_game_031ff560, "game_031ff560_mc_JobPool_dequeue" },
    { 0x031fedf0u, hle_game_031fedf0, "game_031fedf0_mc_JobPool_updateDoneEvents" },
    { 0x03200b70u, hle_game_03200b70, "game_03200b70_mc_Job_request" },
    { 0x015397c0u, hle_game_015397c0, "game_015397c0_FieldRenderCache_pass1" },
    { 0x01539890u, hle_game_01539890, "game_01539890_FieldRenderCache_pass2" },
    { 0x0201c830u, hle_game_0201c830, "game_0201c830_DoubutsugoMgr_sync" },
};

const uint32_t g_game_hot_hle_t14_wait_count =
    (uint32_t)(sizeof(g_game_hot_hle_t14_wait_table) / sizeof(g_game_hot_hle_t14_wait_table[0]));

const GameHotHleEntry *game_hot_hle_t14_wait_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t14_wait_count;
    }
    return g_game_hot_hle_t14_wait_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t14_wait_register(void) {
    if (s_t14_done_mtx == NULL) s_t14_done_mtx = wiiu_mutex_create();
    if (s_t14_done_cv == NULL)  s_t14_done_cv  = wiiu_cond_create();
    for (uint32_t i = 0u; i < g_game_hot_hle_t14_wait_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t14_wait_table[i].guest_pc,
                     g_game_hot_hle_t14_wait_table[i].fn,
                     g_game_hot_hle_t14_wait_table[i].name);
    }
    hle_override(0x0201d1c0ull, hle_wrap_0201d1c0, "wrap_0201d1c0_DoubutsugoMgr_submit");
    hle_override(0x0201a7f0ull, hle_wrap_0201a7f0, "wrap_0201a7f0_DoubutsugoMgr_dtor");
}
#endif
