// Native C HLE implementations of Tier-9B / Tier-10 ACNH v1.0.0 Master Loop & Dispatch Framework hotspots.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// All atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO lwarx/stwcx. emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif
#include <stdbool.h>
#include <stdint.h>
#ifndef GAME_HOT_HLE_STANDALONE
#include <stdio.h>
#include <string.h>
#endif

#include "cpu.h"
#include "game_hot_hle_t10.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "kernel.h"
#include "nn_os_hot_hle.h"
#include "wiiu_platform.h"
#include "rt.h"
#include "simd.h"

extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern volatile uint32_t g_gx2_replaying;
extern volatile uint32_t g_audren_active;
#ifdef __WIIU__
extern volatile uint32_t g_gx2_fifo_pending;
#else
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
__attribute__((weak)) volatile int      g_rt_unwind        = 0;
__attribute__((weak)) void              wiiu_thread_yield(void) {}
__attribute__((weak)) bool              wiiu_mutex_trylock(WiiuMutex *m) { (void)m; return false; }
__attribute__((weak)) void              wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    (void)wiiu_cond_timedwait_ns(cv, m, 50000000ull);
}
#endif

// Wave 25/Q3: Safe PPC32 rA == 0 host-atomic helpers (ZERO rA != 0 lwarx/stwcx. hazards, ZERO __thread)
// for lock-free spin-first sead::WorkerMgr::run <-> sead::Worker::proc_ wakeup latch & 3-core JQ Assist.
#ifdef __WIIU__
static inline uint32_t t10_host_load_rlx32(const volatile uint32_t *ptr) {
    return *ptr;
}

static inline void t10_host_store_rlx32(volatile uint32_t *ptr, uint32_t v) {
    *ptr = v;
}

static inline uint32_t t10_host_load_acq32(const volatile uint32_t *ptr) {
    uint32_t v;
    __asm__ __volatile__(
        "lwz  %0, 0(%1)\n\t"
        "cmpw 0, %0, %0\n\t"
        "bne- 0, 1f\n\t"
        "1: isync"
        : "=&r"(v)
        : "b"(ptr), "m"(*ptr)
        : "cc", "memory"
    );
    return v;
}

static inline void t10_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *ptr = v;
}

static inline uint32_t t10_host_fetch_add_rlx32(volatile uint32_t *ptr, uint32_t delta) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %3\n\t"
        "   add    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(delta)
        : "cc"
    );
    return old;
}

static inline uint32_t t10_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   add    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(delta)
        : "cc", "memory"
    );
    return old;
}

static inline uint32_t t10_host_fetch_and32(volatile uint32_t *ptr, uint32_t mask) {
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   and    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(mask)
        : "cc", "memory"
    );
    return old;
}

static inline uint32_t t10_host_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "2:"
        : "=&r"(old), "+m"(*ptr)
        : "r"(ptr), "r"(expected), "r"(desired)
        : "cc", "memory"
    );
    return (old == expected) ? 1u : 0u;
}
#else
static inline uint32_t t10_host_load_rlx32(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_RELAXED);
}

static inline void t10_host_store_rlx32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELAXED);
}

static inline uint32_t t10_host_load_acq32(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline void t10_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELEASE);
}

static inline uint32_t t10_host_fetch_add_rlx32(volatile uint32_t *ptr, uint32_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_RELAXED);
}

static inline uint32_t t10_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_ACQ_REL);
}

static inline uint32_t t10_host_fetch_and32(volatile uint32_t *ptr, uint32_t mask) {
    return __atomic_fetch_and(ptr, mask, __ATOMIC_ACQ_REL);
}

static inline uint32_t t10_host_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t exp = expected;
    return __atomic_compare_exchange_n(ptr, &exp, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1u : 0u;
}
#endif

static inline uint32_t t10_gx2_replaying(void)    { return t10_host_load_rlx32(&g_gx2_replaying); }
static inline uint32_t t10_gx2_fifo_pending(void) { return t10_host_load_rlx32(&g_gx2_fifo_pending); }
static inline uint32_t t10_audren_active(void)    { return t10_host_load_rlx32(&g_audren_active); }

#define T10_WORKER_LATCH_SLOTS 16u

// Wave L (L1) + Wave Q3: 6-state worker latch (adds SLEEPING_ON_LATCH backed by per-slot host
// mutex/condvar + MQ_WAKE for external/quit pushes + ASSIST for lock-free 3-core FixedSizeJQ::run!).
enum {
    T10_LATCH_IDLE     = 0u,
    T10_LATCH_ARMED    = 1u,
    T10_LATCH_CLAIMED  = 2u,
    T10_LATCH_SLEEPING = 3u,
    T10_LATCH_MQ_WAKE  = 4u,
    T10_LATCH_ASSIST   = 5u,
};

// Wave I Fix 3D: 3-state cancellable-wake states (plus transient CANCELLING=3 while Core 1 verifies JQs)
enum {
    T10_WSTATE_IDLE       = 0u,
    T10_WSTATE_SIGNALED   = 1u,
    T10_WSTATE_RUNNING    = 2u,
    T10_WSTATE_CANCELLING = 3u,
};

typedef struct __attribute__((aligned(64))) T10WorkerLatch {
    // Cache line 0 (32B): spin-first + host-condvar wakeup latch (ZERO guest w->mq.csQueue / g_klock!)
    volatile uint32_t worker_va;
    volatile uint32_t state;   // 0=IDLE, 1=ARMED, 2=CLAIMED, 3=SLEEPING_ON_LATCH, 4=MQ_WAKE
    volatile uint32_t managed; // 1 once WorkerMgr::run (0x029b6c90) manages this worker's wstate
    volatile uint32_t cv_init; // 1 once mtx/cv lazy-created (bucket 58)
    WiiuMutex        *mtx;
    WiiuCond         *cv;
    // Cache line 1 (32B): Wave I 3-state cancellable-wake worker claim state (isolated 32B line)
    volatile uint32_t wstate __attribute__((aligned(32))); // 0=IDLE, 1=SIGNALED, 2=RUNNING, 3=CANCELLING
    uint32_t          _pad1[7];
} T10WorkerLatch;

_Static_assert(sizeof(T10WorkerLatch) == 64u, "T10WorkerLatch must occupy 2 distinct 32B cache lines");
_Static_assert(__builtin_offsetof(T10WorkerLatch, wstate) == 32u, "T10WorkerLatch.wstate must sit on line 1");

static T10WorkerLatch s_t10_wlatch[T10_WORKER_LATCH_SLOTS];

static void t10_wlatch_ensure_cv(T10WorkerLatch *slot) {
    if (__builtin_expect(t10_host_load_acq32(&slot->cv_init) != 0u, 1)) {
        return;
    }
    wiiu_atomic_lock(58u);
    if (slot->cv_init == 0u) {
        slot->mtx = wiiu_mutex_create();
        slot->cv  = wiiu_cond_create();
        t10_host_store_rel32(&slot->cv_init, 1u);
    }
    wiiu_atomic_unlock(58u);
}

static inline T10WorkerLatch *t10_worker_latch_find(uint32_t worker_va) {
    if (__builtin_expect(worker_va == 0u, 0)) {
        return NULL;
    }
    for (uint32_t i = 0u; i < T10_WORKER_LATCH_SLOTS; i++) {
        uint32_t va = s_t10_wlatch[i].worker_va;
        if (va == worker_va) {
            return &s_t10_wlatch[i];
        }
        if (va == 0u) {
            return NULL;
        }
    }
    return NULL;
}

static inline T10WorkerLatch *t10_worker_latch_get(uint32_t worker_va) {
    if (__builtin_expect(worker_va == 0u, 0)) {
        return NULL;
    }
    for (uint32_t i = 0u; i < T10_WORKER_LATCH_SLOTS; i++) {
        uint32_t va = s_t10_wlatch[i].worker_va;
        if (va == worker_va) {
            return &s_t10_wlatch[i];
        }
        if (va == 0u) {
            if (t10_host_cas32(&s_t10_wlatch[i].worker_va, 0u, worker_va) != 0u) {
                return &s_t10_wlatch[i];
            }
            if (s_t10_wlatch[i].worker_va == worker_va) {
                return &s_t10_wlatch[i];
            }
        }
    }
    return NULL;
}

// Exported to game_hot_hle_t12_sys.c (hle_game_029b6c90 sead::WorkerMgr::run):
// Atomically hands the next wave directly to an ARMED (lock-free CAS 1->2) OR SLEEPING_ON_LATCH
// (per-slot host mutex + wiiu_cond_signal 3->2) worker, NEVER touching guest w->mq.csQueue / g_klock!
// Returns 1 on hit, 0 on fallback.
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_find(worker_va);
    if (slot == NULL) {
        return 0u;
    }
    uint32_t st = t10_host_load_acq32(&slot->state);
    if (st == T10_LATCH_ARMED) {
        if (t10_host_cas32(&slot->state, T10_LATCH_ARMED, T10_LATCH_CLAIMED) != 0u) {
            return 1u;
        }
        st = t10_host_load_acq32(&slot->state);
    }
    if (st == T10_LATCH_SLEEPING) {
        t10_wlatch_ensure_cv(slot);
        wiiu_mutex_lock(slot->mtx);
        uint32_t ok = 0u;
        if (t10_host_load_acq32(&slot->state) == T10_LATCH_SLEEPING) {
            t10_host_store_rel32(&slot->state, T10_LATCH_CLAIMED);
            wiiu_cond_signal(slot->cv);
            ok = 1u;
        }
        wiiu_mutex_unlock(slot->mtx);
        return ok;
    }
    return 0u;
}

// Wave L (L1): Exported wake hook for any message (quit / external / fallback) pushed to w->mq
// (mq_va == worker_va + 0x30). Wakes ARMED/SLEEPING workers into MQ_WAKE(4) so they exit the
// latch immediately and pop the message via hle_sead_mq_pop (ZERO missed quit/external messages!).
void t10_worker_latch_wake_mq(uint32_t mq_va) {
    if (__builtin_expect(mq_va < 0x30u, 0)) {
        return;
    }
    T10WorkerLatch *slot = t10_worker_latch_find(mq_va - 0x30u);
    if (__builtin_expect(slot == NULL, 1)) {
        return;
    }
    uint32_t st = t10_host_load_acq32(&slot->state);
    if (st == T10_LATCH_ARMED) {
        if (t10_host_cas32(&slot->state, T10_LATCH_ARMED, T10_LATCH_MQ_WAKE) != 0u) {
            return;
        }
        st = t10_host_load_acq32(&slot->state);
    }
    if (st == T10_LATCH_SLEEPING) {
        t10_wlatch_ensure_cv(slot);
        wiiu_mutex_lock(slot->mtx);
        if (t10_host_load_acq32(&slot->state) == T10_LATCH_SLEEPING) {
            t10_host_store_rel32(&slot->state, T10_LATCH_MQ_WAKE);
            wiiu_cond_signal(slot->cv);
        }
        wiiu_mutex_unlock(slot->mtx);
    }
}

// Exported to game_hot_hle_t12_sys.c (Wave I Fix 3D):
// Marks `worker_va` as managed and transitions wstate IDLE(0) -> SIGNALED(1) BEFORE
// waking the worker via spin-latch or MQ push. Leaves RUNNING(2) untouched if already active.
void t10_worker_latch_mark_signaled(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_get(worker_va);
    if (__builtin_expect(slot == NULL, 0)) {
        return;
    }
    t10_host_store_rel32(&slot->managed, 1u);
    (void)t10_host_cas32(&slot->wstate, T10_WSTATE_IDLE, T10_WSTATE_SIGNALED);
}

// Transitions SIGNALED(1) -> CANCELLING(3) while Core 1 verifies all ring JQs are empty & done.
// Returns 1 if cancellation claim succeeded (caller MUST call commit or abort!), 0 otherwise.
uint32_t t10_worker_latch_try_begin_cancel(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_find(worker_va);
    if (slot == NULL || t10_host_load_acq32(&slot->managed) == 0u) {
        return 0u;
    }
    if (t10_host_load_acq32(&slot->wstate) != T10_WSTATE_SIGNALED) {
        return 0u;
    }
    return t10_host_cas32(&slot->wstate, T10_WSTATE_SIGNALED, T10_WSTATE_CANCELLING);
}

// Commits a verified cancellation: CANCELLING(3) -> IDLE(0) after clearing JQs/ring.
void t10_worker_latch_commit_cancel(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_find(worker_va);
    if (slot != NULL) {
        t10_host_store_rel32(&slot->wstate, T10_WSTATE_IDLE);
    }
}

// Aborts a cancellation when ring JQs still have uncompleted work: CANCELLING(3) -> SIGNALED(1).
void t10_worker_latch_abort_cancel(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_find(worker_va);
    if (slot != NULL) {
        t10_host_store_rel32(&slot->wstate, T10_WSTATE_SIGNALED);
    }
}

// Returns current wstate (0=IDLE, 1=SIGNALED, 2=RUNNING, 3=CANCELLING) for sync pass ordering.
uint32_t t10_worker_latch_get_wstate(uint32_t worker_va) {
    T10WorkerLatch *slot = t10_worker_latch_find(worker_va);
    if (slot == NULL || t10_host_load_acq32(&slot->managed) == 0u) {
        return T10_WSTATE_RUNNING;
    }
    return t10_host_load_acq32(&slot->wstate);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Canonical empty virtual function in ACNH v1.0.0 `main` (0x010019c0: `ret`).
#define ACNH_EMPTY_VIRTUAL_PC 0x010019c0ull

// ============================================================================
// Endian-safe guest memory, atomic, and indirect-dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address
// so backtraces and LR-sensitive hooks match native execution.
ACNH_ALWAYS_INLINE void t10_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave J Fix P1.3c + P1.4c: Weak fallbacks for direct C HLE dispatch of the top-5 hot JQ
// callbacks (defined strongly in t36_jq_nngfx.c) and sead::MessageQueue::pop (nn_os_hot_hle.c).
// Zero undefined weak relocations; standalone host tests link cleanly.
#define T10_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T10_WEAK_FALLBACK(hle_game_02a29050, 0x02a29050ull)
T10_WEAK_FALLBACK(hle_game_02af3540, 0x02af3540ull)
T10_WEAK_FALLBACK(hle_game_02b4f1a0, 0x02b4f1a0ull)
T10_WEAK_FALLBACK(hle_game_02afa720, 0x02afa720ull)
T10_WEAK_FALLBACK(hle_game_02c6fea0, 0x02c6fea0ull)
T10_WEAK_FALLBACK(hle_sead_mq_pop,   0x029a2900ull)
// Wave K: Weak fallbacks for hot direct-HLE component targets (never in noop or perf-skip tables!)
T10_WEAK_FALLBACK(hle_game_01044020, 0x01044020ull)
T10_WEAK_FALLBACK(hle_game_01043e50, 0x01043e50ull)
T10_WEAK_FALLBACK(hle_game_0102e380, 0x0102e380ull)
T10_WEAK_FALLBACK(hle_game_01069670, 0x01069670ull)
T10_WEAK_FALLBACK(hle_game_0104b9d0, 0x0104b9d0ull)
T10_WEAK_FALLBACK(hle_game_01030fe0, 0x01030fe0ull)
T10_WEAK_FALLBACK(hle_game_010317f0, 0x010317f0ull)
T10_WEAK_FALLBACK(hle_game_01055e20, 0x01055e20ull)
T10_WEAK_FALLBACK(hle_game_0102e370, 0x0102e370ull)
T10_WEAK_FALLBACK(hle_game_017d2520, 0x017d2520ull)
T10_WEAK_FALLBACK(hle_game_017d25e0, 0x017d25e0ull)
// Wave L (WL-P23-3): 12 hot P2/P3 component entrypoints + Layer3D draw_ (0x02ab4980)
T10_WEAK_FALLBACK(hle_game_01da95d0, 0x01da95d0ull)
T10_WEAK_FALLBACK(hle_game_01da9f40, 0x01da9f40ull)
T10_WEAK_FALLBACK(hle_game_01dbd580, 0x01dbd580ull)
T10_WEAK_FALLBACK(hle_game_01bec4b0, 0x01bec4b0ull)
T10_WEAK_FALLBACK(hle_game_01bec630, 0x01bec630ull)
T10_WEAK_FALLBACK(hle_game_010827a0, 0x010827a0ull)
T10_WEAK_FALLBACK(hle_game_01116d90, 0x01116d90ull)
T10_WEAK_FALLBACK(hle_game_015fce60, 0x015fce60ull)
T10_WEAK_FALLBACK(hle_game_0149e6a0, 0x0149e6a0ull)
T10_WEAK_FALLBACK(hle_game_0149f6e0, 0x0149f6e0ull)
T10_WEAK_FALLBACK(hle_game_01885a70, 0x01885a70ull)
T10_WEAK_FALLBACK(hle_game_01885b50, 0x01885b50ull)
T10_WEAK_FALLBACK(hle_game_02ab4980, 0x02ab4980ull)
// Wave M (OTH-2): MethodTreeNode direct-C dispatch targets (agl::lyr::Renderer::draw & EUI draw)
T10_WEAK_FALLBACK(hle_game_02a28bd0, 0x02a28bd0ull)
T10_WEAK_FALLBACK(hle_game_02c805d0, 0x02c805d0ull)
// Wave Q5 (B2/B4): Direct-C weak fallbacks for top 0x02a26100 (RenderStep) & 0x02f06900 (StateMachine) callees
T10_WEAK_FALLBACK(hle_game_02af1670, 0x02af1670ull)
T10_WEAK_FALLBACK(hle_game_02b23970, 0x02b23970ull)
T10_WEAK_FALLBACK(hle_game_02af14d0, 0x02af14d0ull)
T10_WEAK_FALLBACK(hle_game_02b1d9e0, 0x02b1d9e0ull)
T10_WEAK_FALLBACK(hle_game_02b193c0, 0x02b193c0ull)
T10_WEAK_FALLBACK(hle_game_02b21b10, 0x02b21b10ull)
T10_WEAK_FALLBACK(hle_game_02b1d4e0, 0x02b1d4e0ull)
T10_WEAK_FALLBACK(hle_game_02b190d0, 0x02b190d0ull)
T10_WEAK_FALLBACK(hle_game_02b1e980, 0x02b1e980ull)
T10_WEAK_FALLBACK(hle_game_02b1cd80, 0x02b1cd80ull)
T10_WEAK_FALLBACK(hle_game_02b21c40, 0x02b21c40ull)
T10_WEAK_FALLBACK(hle_game_029324a0, 0x029324a0ull)
T10_WEAK_FALLBACK(hle_game_01c87710, 0x01c87710ull)
T10_WEAK_FALLBACK(hle_game_01c8a750, 0x01c8a750ull)
T10_WEAK_FALLBACK(hle_game_01c8a760, 0x01c8a760ull)
T10_WEAK_FALLBACK(hle_game_01c8a880, 0x01c8a880ull)
T10_WEAK_FALLBACK(hle_game_01c8b1f0, 0x01c8b1f0ull)
#undef T10_WEAK_FALLBACK

// Wave Q4 (J5/J6): Weak fallbacks overridden strongly by game_hot_hle_t22_render_smp.c
// (0 undefined weak relocs in RPX; standalone t10 builds safely decline 0x02a29050 assist!).
__attribute__((weak)) uint32_t game_hot_hle_t22_in_layer_fanout(void) {
    return 0u;
}
__attribute__((weak)) int game_hot_hle_t22_try_arena_acquire(const Cpu *c, uint32_t cid) {
    (void)c;
    (void)cid;
    return 0;
}
__attribute__((weak)) void game_hot_hle_t22_arena_release(uint32_t cid) {
    (void)cid;
}
#if ACNH_DIAG_PROFILERS
__attribute__((weak)) void t22_jq_prof_record_tb(uint32_t pc, uint32_t dt_tb) {
    (void)pc;
    (void)dt_tb;
}
#endif

// Wave K: Fast inline pre-filter matching acnh_perf_should_skip_component() whitelist 100% identically
// (acnh_perf_hooks.c:5060-5078: ONLY 0x01071570 p2, 0x010716b0 p3, 0x01032e60/80/32e0/3300 p0/p2,
// and 0x0102f5f0/fb80 p2 can EVER return true). Eliminates 95%+ of cross-TU calls over ~6,000+ nodes/f!
ACNH_ALWAYS_INLINE int t10_is_perf_skippable_pc(uint64_t target, uint32_t phase) {
    if (__builtin_expect(target < 0x0102f5f0ull || target > 0x010716b0ull, 1)) {
        return 0;
    }
    if (target == 0x01071570ull) return phase == 2u;
    if (target == 0x010716b0ull) return phase == 3u;
    if (target == 0x01032e80ull || target == 0x01033300ull ||
        target == 0x01032e60ull || target == 0x010332e0ull) {
        return (phase == 0u || phase == 2u);
    }
    return (phase == 2u && (target == 0x0102f5f0ull || target == 0x0102fb80ull));
}

// Wave K + Wave Q5: Resolve direct-C HLE function pointer for proven hot non-noop, non-perf-skippable
// component HLEs (shared between t10_try_direct_comp_hle and per-core flat component-list cache).
ACNH_ALWAYS_INLINE void (*t10_resolve_direct_comp_hle_fn(uint32_t pc32))(Cpu *) {
    switch (pc32) {
    case 0x01044020u: return hle_game_01044020;
    case 0x01043e50u: return hle_game_01043e50;
    case 0x0102e380u: return hle_game_0102e380;
    case 0x01069670u: return hle_game_01069670;
    case 0x0104b9d0u: return hle_game_0104b9d0;
    case 0x01030fe0u: return hle_game_01030fe0;
    case 0x010317f0u: return hle_game_010317f0;
    case 0x01055e20u: return hle_game_01055e20;
    case 0x0102e370u: return hle_game_0102e370;
    case 0x017d2520u: return hle_game_017d2520;
    case 0x017d25e0u: return hle_game_017d25e0;
    case 0x01da95d0u: return hle_game_01da95d0;
    case 0x01da9f40u: return hle_game_01da9f40;
    case 0x01dbd580u: return hle_game_01dbd580;
    case 0x01bec4b0u: return hle_game_01bec4b0;
    case 0x01bec630u: return hle_game_01bec630;
    case 0x010827a0u: return hle_game_010827a0;
    case 0x01116d90u: return hle_game_01116d90;
    case 0x015fce60u: return hle_game_015fce60;
    case 0x0149e6a0u: return hle_game_0149e6a0;
    case 0x0149f6e0u: return hle_game_0149f6e0;
    case 0x01885a70u: return hle_game_01885a70;
    case 0x01885b50u: return hle_game_01885b50;
    default: return NULL;
    }
}

// Wave K: Fast direct-C dispatch for proven hot non-noop, non-perf-skippable component HLEs.
// Returns 1 if dispatched directly (bypassing t10_is_noop_ret_pc, acnh_perf_should_skip_component,
// and rt_dispatch dcache lookup), 0 otherwise.
ACNH_ALWAYS_INLINE int t10_try_direct_comp_hle(Cpu *c, uint64_t this_ptr,
                                               uint64_t target, uint64_t ret_lr) {
    if (__builtin_expect((target >> 32) != 0ull, 0)) {
        return 0;
    }
    void (*fn)(Cpu *) = t10_resolve_direct_comp_hle_fn((uint32_t)target);
    if (fn == NULL) {
        return 0;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]  = this_ptr;
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
    return 1;
}

// Wave Q5 (B2/B4) + Wave W.8.2: Direct-C dispatch helper for top 0x02a26100 (RenderStep) vtable/delegate callees.
// Sets c->x[0]/c->x[1] strictly on match so callers can invoke this BEFORE t10_is_noop_ret_pc() without
// perturbing registers on no-op ret targets.
ACNH_ALWAYS_INLINE int t10_try_direct_render_dm_hle(Cpu *c, uint64_t arg0, uint64_t arg1,
                                                    uint64_t target, uint64_t ret_lr) {
    if (__builtin_expect((target >> 32) != 0ull, 0)) {
        return 0;
    }
    void (*fn)(Cpu *) = NULL;
    switch ((uint32_t)target) {
    case 0x02af1670u: fn = hle_game_02af1670; break;
    case 0x02b23970u: fn = hle_game_02b23970; break;
    case 0x02af14d0u: fn = hle_game_02af14d0; break;
    case 0x02b1d9e0u: fn = hle_game_02b1d9e0; break;
    case 0x02b193c0u: fn = hle_game_02b193c0; break;
    case 0x02b21b10u: fn = hle_game_02b21b10; break;
    case 0x02b1d4e0u: fn = hle_game_02b1d4e0; break;
    case 0x02b190d0u: fn = hle_game_02b190d0; break;
    case 0x02b1e980u: fn = hle_game_02b1e980; break;
    case 0x02b1cd80u: fn = hle_game_02b1cd80; break;
    case 0x02b21c40u: fn = hle_game_02b21c40; break;
    case 0x02c805d0u: fn = hle_game_02c805d0; break;
    case 0x029324a0u: fn = hle_game_029324a0; break;
    default: return 0;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]  = arg0;
    c->x[1]  = arg1;
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
    return 1;
}

// Wave Q5 (B2/B4): Direct-C dispatch helper for top 0x02f06900 (StateMachine) vtable callees.
ACNH_ALWAYS_INLINE int t10_try_direct_sm_hle(Cpu *c, uint64_t obj, uint64_t target, uint64_t ret_lr) {
    if (__builtin_expect((target >> 32) != 0ull, 0)) {
        return 0;
    }
    void (*fn)(Cpu *) = NULL;
    switch ((uint32_t)target) {
    case 0x01c87710u: fn = hle_game_01c87710; break;
    case 0x01c8a750u: fn = hle_game_01c8a750; break;
    case 0x01c8a760u: fn = hle_game_01c8a760; break;
    case 0x01c8a880u: fn = hle_game_01c8a880; break;
    case 0x01c8b1f0u: fn = hle_game_01c8b1f0; break;
    default: return 0;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]  = obj;
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
    return 1;
}
#endif

// Wave J Fix P1.3c + Wave Q4 (J6): Inline direct C HLE fast-path for top-5 hot JQ callbacks
// (~65 render jobs/f across all 3 cores), bypassing rt_dispatch/IC lookup completely on Wii U.
// Under ACNH_DIAG_PROFILERS, times each job directly via 3-insn wiiu_tb32() for [jq-prof].
ACNH_ALWAYS_INLINE void t10_call_jq_job(Cpu *c, uint64_t fn, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t10_call(c, fn, ret_lr);
#else
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#if ACNH_DIAG_PROFILERS
    uint32_t prof_tb0 = wiiu_tb32();
#endif
    if (__builtin_expect((fn >> 32) == 0ull, 1)) {
        switch ((uint32_t)fn) {
        case 0x02a29050u: hle_game_02a29050(c); goto jq_done;
        case 0x02af3540u: hle_game_02af3540(c); goto jq_done;
        case 0x02b4f1a0u: hle_game_02b4f1a0(c); goto jq_done;
        case 0x02afa720u: hle_game_02afa720(c); goto jq_done;
        case 0x02c6fea0u: hle_game_02c6fea0(c); goto jq_done;
        default: break;
        }
    }
    c->pc = fn;
    rt_dispatch(c);
jq_done:
#if ACNH_DIAG_PROFILERS
    t22_jq_prof_record_tb((uint32_t)fn, (uint32_t)(wiiu_tb32() - prof_tb0));
#endif
    c->x[30] = saved_lr;
#endif
}

// Wave J Fix J1-E: Fast mod-9 increment replacing 64-bit 0x38e38e39ull multiply on PPC32
// for the normal [0..8] ring counter domain, with 100% bit-exact fallback for cv >= 9u.
ACNH_ALWAYS_INLINE uint32_t t10_inc_mod9(uint32_t raw) {
    uint32_t cv = raw + 1u;
    if (__builtin_expect(cv < 9u, 1)) {
        return cv;
    }
    if (__builtin_expect(cv == 9u, 1)) {
        return 0u;
    }
    uint32_t q9 = (uint32_t)(((uint64_t)cv * 0x38e38e39ull) >> 33);
    return cv - (q9 + (q9 << 3));
}

// Tail-call helper preserving caller's LR in c->x[30].
ACNH_ALWAYS_INLINE void t10_tail_call(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Out-of-line ldx32/stx32 atomic RMWs (zero raw lwarx/stwcx. in this TU).
static inline uint32_t t10_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + delta);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + delta)) != 0u);
    return old;
#endif
}

static inline void t10_atomic_or32(Cpu *c, uint32_t a, uint32_t bits) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old | bits);
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old | bits)) != 0u);
#endif
}

static inline void t10_atomic_and32(Cpu *c, uint32_t a, uint32_t mask) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old & mask);
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old & mask)) != 0u);
#endif
}

// sead spinlock (0 = unlocked, 1 = locked) via ldx32/stx32 + dmb ish on release.
static inline void t10_spinlock_acquire(Cpu *c, uint32_t lock_addr) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, lock_addr, 1u);
#else
    uint8_t *m = c->mem;
    uint32_t spins = 0u;
    for (;;) {
        while (m_ld32(m, lock_addr) == 1u) {
#ifdef __WIIU__
            if (__builtin_expect(++spins >= 4096u, 0)) {
                spins = 0u;
                wiiu_sleep_ns(10000ull);
            } else {
                __asm__ volatile("" ::: "memory");
            }
#else
            (void)spins;
            __asm__ volatile("" ::: "memory");
#endif
        }
        if ((uint32_t)ldx32(c, (uint64_t)lock_addr) == 0u) {
            if (stx32(c, (uint64_t)lock_addr, 1ull) == 0u) {
                return;
            }
        }
    }
#endif
}

static inline void t10_spinlock_release(Cpu *c, uint32_t lock_addr) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, lock_addr, 0u);
#else
    stl32(c, (uint64_t)lock_addr, 0ull);
#endif
}

// Cached single-shot sead core-number lookup used by sead::FixedSizeJQ::run (0x029b6550).
// Reads static TLS slot pointer at GOT 0x042d2198 -> ThreadType* at tpidrro+0x1f8 -> tls[slot].
// If tls[slot] != 0, returns (uint32_t)tls_val - 1; else falls back to nn::os::GetCurrentCoreNumber().
static inline uint32_t t10_get_sead_core_id(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    uint32_t tp       = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val  = m_ld64(m, tp + 0x80u + (slot << 3));
    if (tls_val != 0ull) {
        return (uint32_t)tls_val - 1u;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    t10_call(c, 0x0320e5e0ull, 0x029b65a4ull);
    return (uint32_t)c->x[0];
#else
    return rt_current_core(c);
#endif
}

// ============================================================================
// Weak actor-phase & component-vtable skip hooks (overridden strongly by acnh_perf_hooks.c)
// ============================================================================

__attribute__((weak)) bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    (void)mem;
    (void)actor_va;
    (void)phase;
    return false;
}

#ifndef GAME_HOT_HLE_STANDALONE
__attribute__((weak)) bool acnh_perf_should_skip_component(const Cpu *c, uint64_t comp_va,
                                                           uint64_t target_pc, uint32_t phase) {
    (void)c;
    (void)comp_va;
    (void)target_pc;
    (void)phase;
    return false;
}

// ============================================================================
// Wave 23/24 Opt-in ActorMgr Phase-1 Per-Callee Profiler
//   - 100% OFF by default (g_acnh_p1_prof_cpu == NULL unless /vol/external01/acnh_prof.txt exists)
//   - Single predicted-not-taken pointer compare (g_acnh_p1_prof_cpu == c) -> zero overhead when OFF
//   - Driven strictly single-threaded on Core 1 during Phase 1 -> zero atomics, zero locks, zero TLS
//   - Logs top-16 Phase-1 callees with ms/frame and calls/frame every 300 frames
// ============================================================================
#define ACNH_P1_PROF_CAP  256u
#define ACNH_P1_PROF_MASK (ACNH_P1_PROF_CAP - 1u)

typedef struct AcnhP1ProfSlot {
    uint32_t pc;
    uint32_t calls;
    uint64_t ns;
} AcnhP1ProfSlot;

const Cpu *volatile g_acnh_p1_prof_cpu = NULL;
static AcnhP1ProfSlot s_p1_prof_ht[ACNH_P1_PROF_CAP];
static uint32_t       s_p1_prof_frames   = 0u;
static uint64_t       s_p1_prof_total_ns = 0ull;

static void __attribute__((noinline)) acnh_p1_prof_record(uint32_t pc, uint64_t dt_ns) {
    if (pc == 0u) {
        return;
    }
    uint32_t h = ((pc >> 2) * 2654435761u) & ACNH_P1_PROF_MASK;
    for (uint32_t i = 0u; i < 32u; i++) {
        uint32_t idx = (h + i) & ACNH_P1_PROF_MASK;
        uint32_t cur = s_p1_prof_ht[idx].pc;
        if (cur == pc || cur == 0u) {
            if (cur == 0u) {
                s_p1_prof_ht[idx].pc = pc;
            }
            s_p1_prof_ht[idx].calls++;
            s_p1_prof_ht[idx].ns += dt_ns;
            return;
        }
    }
}

void acnh_p1_prof_begin(const Cpu *c) {
    g_acnh_p1_prof_cpu = c;
}

void acnh_p1_prof_end(uint64_t p1_total_ns) {
    g_acnh_p1_prof_cpu = NULL;
    s_p1_prof_frames++;
    s_p1_prof_total_ns += p1_total_ns;
    if (s_p1_prof_frames < 300u) {
        return;
    }

    uint32_t best_idx[16];
    uint64_t best_ns[16];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < ACNH_P1_PROF_CAP; i++) {
        uint64_t ns = s_p1_prof_ht[i].ns;
        if (s_p1_prof_ht[i].pc == 0u || ns == 0ull) {
            continue;
        }
        uint32_t pos = n;
        while (pos > 0u && best_ns[pos - 1u] < ns) {
            if (pos < 16u) {
                best_idx[pos] = best_idx[pos - 1u];
                best_ns[pos]  = best_ns[pos - 1u];
            }
            pos--;
        }
        if (pos < 16u) {
            best_idx[pos] = i;
            best_ns[pos]  = ns;
            if (n < 16u) {
                n++;
            }
        }
    }

    float inv_f = 1.0f / (float)s_p1_prof_frames;
    float tot_ms = (float)s_p1_prof_total_ns * 1e-6f * inv_f;
    LOG("[p1prof] f=%u p1_total=%.2fms/f (top %u Phase-1 callees):\n",
        (unsigned)s_p1_prof_frames, tot_ms, (unsigned)n);
    for (uint32_t base = 0u; base < n; base += 4u) {
        char line[384];
        uint32_t end = base + 4u;
        if (end > n) {
            end = n;
        }
        int off = snprintf(line, sizeof(line), "[p1prof/%u..%u]", (unsigned)base, (unsigned)(end - 1u));
        for (uint32_t j = base; j < end && off < (int)sizeof(line) - 64; j++) {
            const AcnhP1ProfSlot *sl = &s_p1_prof_ht[best_idx[j]];
            const char *hn = hle_name_at((uint64_t)sl->pc);
            float ms_f = (float)sl->ns * 1e-6f * inv_f;
            float cf   = (float)sl->calls * inv_f;
            if (hn) {
                off += snprintf(line + off, sizeof(line) - (size_t)off,
                                " %s(0x%08x):%.2fms(%.1f/f)", hn, (unsigned)sl->pc, ms_f, cf);
            } else {
                off += snprintf(line + off, sizeof(line) - (size_t)off,
                                " 0x%08x:%.2fms(%.1f/f)", (unsigned)sl->pc, ms_f, cf);
            }
        }
        LOG("%s\n", line);
    }

    memset(s_p1_prof_ht, 0, sizeof(s_p1_prof_ht));
    s_p1_prof_frames   = 0u;
    s_p1_prof_total_ns = 0ull;
}
#endif

// ============================================================================
// 1. 0x01032970: ActorComponentList::exec (25 insns, 20.5% incl / 1.2% self)
//    Wave 18 Stage B1: 100% bit-exact devirtualization of:
//      - 0x01032490 (sead::Delegate::invoke, both direct and virtual PMF)
//      - 0x010320e0/f0/100/110 (ComponentBase::calcPhase0..3 -> vtbl +0x68..+0x80)
//      - 0x0102a210/220/230/240 (ActorBaseComponent -> [comp+0x48] actor vtbl +0x68..+0x80)
//      - 0x0105af40/afa0/b000/b060 (ActorMultiComponent intrusive sub-list walk)
//      - Static sorted table of 110 verified single-instruction `ret` (0xd65f03c0)
//        ComponentBase & Actor PCs extracted from ACNH v1.0.0 `exefs/main`
//        (NEVER reads c->mem + target at runtime; seg 0 .text is unmapped on Wii U!).
//    Wave 18 Stage B2: safe non-visual component-vtable gating via acnh_perf_should_skip_component().
// ============================================================================

static const uint32_t k_t10_noop_ret_pcs[] = {
    0x010019c0u, 0x010260e0u, 0x010260f0u, 0x01026100u, 0x01026110u, 0x01026120u,
    0x010264c0u, 0x010264d0u, 0x010264e0u, 0x010264f0u, 0x010272c0u, 0x01029cc0u,
    0x01029cd0u, 0x01029ce0u, 0x01031520u, 0x01031c10u, 0x01032630u, 0x01032640u,
    0x01032650u, 0x01032660u, 0x01032e60u, 0x010332e0u, 0x01033d90u, 0x01033da0u, 0x01033db0u, 0x01033dc0u,
    0x01035d90u, 0x010382f0u, 0x0103ed40u, 0x01040040u, 0x010696f0u, 0x0106bec0u, 0x0106cb70u,
    0x0106d780u, 0x01071cd0u, 0x01071ce0u, 0x010b13a0u, 0x010d50f0u, 0x010d6e20u, 0x010d9ed0u,
    0x011535a0u, 0x01198190u, 0x01198290u, 0x01198850u, 0x01198cb0u, 0x01198cc0u, 0x01199e10u,
    0x01199e20u, 0x01199e30u, 0x01199e40u, 0x0119afb0u, 0x0119b0f0u, 0x0119b100u,
    0x011a0430u, 0x011a0440u, 0x011f7530u, 0x01487400u, 0x0148f6f0u, 0x015869d0u,
    0x0158b470u, 0x0158c900u, 0x0158ea40u, 0x0158fad0u, 0x015908f0u, 0x01592b70u,
    0x015949a0u, 0x015958d0u, 0x01596b20u, 0x015cdbf0u, 0x015cdc00u, 0x015e3bf0u,
    0x015e4e70u, 0x015e4e80u, 0x015ed1a0u, 0x015ed1d0u, 0x015ed950u, 0x015ef710u,
    0x015f4d70u, 0x01615790u, 0x01625080u, 0x01654970u, 0x0165e400u, 0x0173b8b0u, 0x01804270u,
    0x01807d20u, 0x01813310u, 0x018167c0u, 0x01828430u, 0x0184ad40u, 0x0184b3f0u,
    0x01885940u, 0x018cef10u, 0x018d9060u, 0x018e0fc0u, 0x018e1260u, 0x018e1270u,
    0x019bb130u, 0x019bb140u, 0x01b37360u, 0x01b37370u, 0x01b37380u, 0x01b4bdb0u,
    0x01b4bdc0u, 0x01b4bdd0u, 0x01bcf940u, 0x01bcf950u, 0x01bf7570u, 0x01c907d0u,
    0x01cdbe20u, 0x01cdd1c0u, 0x01d51d00u, 0x01d51d10u, 0x01d60400u, 0x01e9f920u,
    0x01ea02f0u, 0x01ea2280u, 0x01ea3030u, 0x020027c0u, 0x02074c20u, 0x02084130u,
    0x020e8d60u, 0x020e8d70u, 0x020f53a0u, 0x020f53b0u, 0x020f84f0u, 0x020fa170u,
    0x02650550u, 0x02c78c20u,
};

#define T10_NOOP_RET_COUNT ((uint32_t)(sizeof(k_t10_noop_ret_pcs) / sizeof(k_t10_noop_ret_pcs[0])))

static inline bool t10_is_noop_ret_pc(uint64_t pc) {
    if (__builtin_expect((pc >> 32) != 0ull, 0)) {
        return false;
    }
    uint32_t pc32 = (uint32_t)pc;
    // Fast-path bounds + hottest ComponentBase/Actor default RET PCs (~90% of all no-ops)
    if (pc32 < 0x010019c0u || pc32 > 0x02c78c20u || (pc32 & 0xfu) != 0u) {
        return false;
    }
    if (pc32 == 0x010019c0u || pc32 == 0x02c78c20u || pc32 == 0x01026110u ||
        pc32 == 0x01026120u || pc32 == 0x010272c0u || pc32 == 0x010264e0u ||
        pc32 == 0x010264f0u || pc32 == 0x01029ce0u || pc32 == 0x01031c10u ||
        pc32 == 0x010264d0u || pc32 == 0x01032e60u || pc32 == 0x010332e0u ||
        pc32 == 0x01071cd0u || pc32 == 0x01071ce0u) {
        return true;
    }
    uint32_t lo = 0u;
    uint32_t hi = T10_NOOP_RET_COUNT;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        uint32_t v   = k_t10_noop_ret_pcs[mid];
        if (v == pc32) return true;
        if (v < pc32) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return false;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q5 (Arch A Rank 6) + Wave W.8.2: Per-core [3] 2-Way Compact Flat Component-List Cache
// (ZERO __thread/TLS, ZERO locks, ZERO OSGetCoreId() per call!).
// - Main (index 0, Switch core 0 / Wii U Core 1 2 MiB L2): 1024 sets x 2 ways = 2048 entries + 512 multi-item tails.
// - Workers (indices 1 & 2, Switch cores 1 & 2 / Wii U Cores 0 & 2): 512 sets x 2 ways = 1024 entries + 256 tails each.
// - Compact 80B entry (inline item0) eliminates 11 wasted cache lines on the common 1-component fast path,
//   keeping total BSS delta to only +34.0 KiB while quadrupling Main capacity and fixing the old hash cancellation!
// - Keyed & structurally validated by (actor_va, phase, list_va, list_head, list_tail, list_cnt,
//   list_off, head_vtbl, tail_vtbl). Snapshots items onto stack before any guest callback for 100%
//   re-entrancy safety, drops verified noop-ret items at fill time, preserves skippable cadence hooks,
//   and detects/recovers mid-walk list mutations by resuming cleanly from the live linked list!
#define T10_COMP_CACHE_SETS_MAIN 1024u
#define T10_COMP_CACHE_SETS_SUB  512u
#define T10_COMP_EXTRA_MAIN      512u
#define T10_COMP_EXTRA_SUB       256u
#define T10_COMP_CACHE_MAX       12u

static inline bool t10_va_valid(uint32_t va, uint32_t len) {
    uint32_t sz = (g_guest_arena_size != 0u && g_guest_arena_size < (size_t)(GUEST_HI - GUEST_LO))
        ? (uint32_t)g_guest_arena_size
        : (uint32_t)(GUEST_HI - GUEST_LO);
    uint32_t off = va - (uint32_t)GUEST_LO;
    return (va >= (uint32_t)GUEST_LO && len <= sz && off <= sz - len);
}

typedef struct T10FlatCompItem {
    uint32_t target_pc;
    uint32_t this_ptr;
    uint32_t comp_va;
    uint32_t node_va;
    uint32_t comp_vtbl;
    uint32_t this_vtbl;
    void   (*direct_fn)(Cpu *);
    uint8_t  phase;
    uint8_t  skippable;
    uint8_t  is_01050110;
    uint8_t  has_this_vtbl;
} T10FlatCompItem;

typedef struct T10FlatCompExtra {
    uint32_t        gen;
    T10FlatCompItem tail[T10_COMP_CACHE_MAX - 1u];
} T10FlatCompExtra;

typedef struct T10FlatCompCacheEntry {
    uint32_t        heap_epoch;
    uint32_t        actor_va;
    uint32_t        actor_vtbl;
    uint32_t        list_va;
    uint32_t        list_head;
    uint32_t        list_tail;
    uint32_t        list_off;
    uint32_t        head_vtbl;
    uint32_t        tail_vtbl;
    uint32_t        extra_gen;
    uint16_t        extra_slot;
    uint8_t         list_cnt;
    uint8_t         phase;
    uint8_t         n_live;
    uint8_t         valid;
    uint8_t         _pad[2];
    T10FlatCompItem item0;
} T10FlatCompCacheEntry;

typedef struct __attribute__((aligned(64))) T10CompCacheTable {
    T10FlatCompCacheEntry *entries;
    T10FlatCompExtra      *extras;
    uint32_t               set_mask;
    uint32_t               extra_mask;
    uint32_t               extra_cur;
    uint32_t               extra_gen;
    uint32_t               evict_rr;
} T10CompCacheTable;

static T10FlatCompCacheEntry s_t10_comp_cache_c0[T10_COMP_CACHE_SETS_MAIN * 2u];
static T10FlatCompCacheEntry s_t10_comp_cache_c1[T10_COMP_CACHE_SETS_SUB  * 2u];
static T10FlatCompCacheEntry s_t10_comp_cache_c2[T10_COMP_CACHE_SETS_SUB  * 2u];

static T10FlatCompExtra s_t10_comp_extra_c0[T10_COMP_EXTRA_MAIN];
static T10FlatCompExtra s_t10_comp_extra_c1[T10_COMP_EXTRA_SUB];
static T10FlatCompExtra s_t10_comp_extra_c2[T10_COMP_EXTRA_SUB];

static T10CompCacheTable s_t10_comp_tables[3] = {
    { s_t10_comp_cache_c0, s_t10_comp_extra_c0, T10_COMP_CACHE_SETS_MAIN - 1u, T10_COMP_EXTRA_MAIN - 1u, 0u, 0u, 0u },
    { s_t10_comp_cache_c1, s_t10_comp_extra_c1, T10_COMP_CACHE_SETS_SUB  - 1u, T10_COMP_EXTRA_SUB  - 1u, 0u, 0u, 0u },
    { s_t10_comp_cache_c2, s_t10_comp_extra_c2, T10_COMP_CACHE_SETS_SUB  - 1u, T10_COMP_EXTRA_SUB  - 1u, 0u, 0u, 0u },
};

typedef struct T10CompFillBuf {
    T10FlatCompItem items[T10_COMP_CACHE_MAX];
    uint32_t        count;
    uint32_t        cur_node_va;
    uint8_t         cacheable;
} T10CompFillBuf;

static inline bool t10_comp_item_live_ok(const uint8_t *m, const T10FlatCompItem *it) {
    if (__builtin_expect(!t10_va_valid(it->comp_va, 8u) ||
                         m_ldp32(m, it->comp_va) != it->comp_vtbl, 0)) {
        return false;
    }
    if (__builtin_expect(it->has_this_vtbl != 0u, 0)) {
        if (__builtin_expect(!t10_va_valid(it->this_ptr, 8u) ||
                             m_ldp32(m, it->this_ptr) != it->this_vtbl, 0)) {
            return false;
        }
    }
    return true;
}

static inline void t10_comp_fill_push(T10CompFillBuf *fb, const uint8_t *m, uint64_t target,
                                      uint64_t this_ptr, uint64_t comp_va,
                                      void (*direct_fn)(Cpu *), uint8_t phase,
                                      uint8_t skippable, uint8_t is_01050110) {
    if (fb == NULL || !fb->cacheable) {
        return;
    }
    if (fb->count >= T10_COMP_CACHE_MAX ||
        (target >> 32) != 0ull || (this_ptr >> 32) != 0ull || (comp_va >> 32) != 0ull ||
        !t10_va_valid((uint32_t)comp_va, 8u) ||
        (this_ptr != 0ull && !t10_va_valid((uint32_t)this_ptr, 8u))) {
        fb->cacheable = 0u;
        return;
    }
    T10FlatCompItem *it = &fb->items[fb->count++];
    it->target_pc   = (uint32_t)target;
    it->this_ptr    = (uint32_t)this_ptr;
    it->comp_va     = (uint32_t)comp_va;
    it->node_va     = fb->cur_node_va;
    it->comp_vtbl   = m_ldp32(m, (uint32_t)comp_va);
    if (this_ptr != 0ull && this_ptr != comp_va) {
        it->this_vtbl     = m_ldp32(m, (uint32_t)this_ptr);
        it->has_this_vtbl = 1u;
    } else {
        it->this_vtbl     = 0u;
        it->has_this_vtbl = 0u;
    }
    it->direct_fn   = direct_fn;
    it->phase       = phase;
    it->skippable   = skippable;
    it->is_01050110 = is_01050110;
}

// Wave W.8.2: 1-load core index off c->thread->core (ZERO OSGetCoreId() calls on Wii U!).
// Maps Main (Switch core 0 / WIIU_CORE_MAIN) -> 0u (2048-entry table), workers -> 1u / 2u (1024-entry tables).
static inline uint32_t t10_comp_cache_core_idx(const Cpu *c) {
    if (__builtin_expect(c->thread != NULL, 1)) {
        uint32_t cid = (uint32_t)((const KThread *)c->thread)->core;
        return (cid < 3u) ? cid : 0u;
    }
    int wc = wiiu_current_core();
    if (wc == WIIU_CORE_MAIN) return 0u;
    if (wc == WIIU_CORE_AUX)  return 1u;
    if (wc == WIIU_CORE_IO)   return 2u;
    return 0u;
}
#endif

static void ACNH_HOT t10_exec_component_phase(Cpu *c, uint64_t comp_va, uint32_t phase,
                                              uint64_t ret_lr, uint32_t depth
#ifndef GAME_HOT_HLE_STANDALONE
                                              , T10CompFillBuf *fb
#endif
) {
    uint8_t *m         = c->mem;
    uint64_t comp_vtbl = m_ld64(m, (uint32_t)comp_va);
    uint64_t target    = m_ld64(m, (uint32_t)comp_vtbl + 0x68u + (phase << 3));

    // Devirtualize ActorMultiComponent::calcPhase0..3 (0x0105af40/afa0/b000/b060)
    if (__builtin_expect(depth < 4u && target >= 0x0105af40ull && target <= 0x0105b060ull &&
                         (target == 0x0105af40ull || target == 0x0105afa0ull ||
                          target == 0x0105b000ull || target == 0x0105b060ull), 0)) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (fb != NULL) {
            fb->cacheable = 0u; // Never cache lists containing dynamic ActorMultiComponent sub-lists!
        }
#endif
        uint64_t first_sub = m_ld64(m, (uint32_t)comp_va + 0x280u);
        uint64_t sentinel  = comp_va + 0x278ull;
        if (first_sub == sentinel) {
            return;
        }
        uint32_t sub_phase = (target == 0x0105af40ull) ? 0u :
                             (target == 0x0105afa0ull) ? 1u :
                             (target == 0x0105b000ull) ? 2u : 3u;
        uint64_t sub_lr  = 0x0105af78ull + (uint64_t)sub_phase * 0x60ull;
        int64_t  sub_off = (int64_t)(int32_t)m_ld32(m, (uint32_t)comp_va + 0x28cu);
        uint64_t end_sub = sentinel - (uint64_t)sub_off;
        uint64_t cur_sub = first_sub - (uint64_t)sub_off;
        do {
            // Wave N (Arch 3 N3): Deleted dead Phase-2 ClothComponent scan — ClothComponent
            // runs strictly as a Phase-3 gsys::Model post-skeleton callback on nongrp child actors.
            t10_exec_component_phase(c, cur_sub, sub_phase, sub_lr, depth + 1u
#ifndef GAME_HOT_HLE_STANDALONE
                                     , NULL
#endif
            );
            uint64_t next_sub = m_ld64(m, (uint32_t)(cur_sub + (uint64_t)sub_off) + 0x08u);
            cur_sub = next_sub - (uint64_t)sub_off;
        } while (cur_sub != end_sub);
        return;
    }

    // Devirtualize ActorBaseComponent::calcPhase (0x0102a210/220/230/240 -> actor vtbl +0x68..+0x80)
    uint64_t this_ptr = comp_va;
    if (__builtin_expect(target >= 0x0102a210ull && target <= 0x0102a240ull &&
                         (target & 0xfull) == 0ull, 0)) {
        uint32_t actor_off = 0x68u + (uint32_t)((target - 0x0102a210ull) >> 1);
        uint64_t actor     = m_ld64(m, (uint32_t)comp_va + 0x48u);
        uint64_t act_vtbl  = m_ld64(m, (uint32_t)actor);
        target             = m_ld64(m, (uint32_t)act_vtbl + actor_off);
        this_ptr           = actor;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 (B2): Inline 2-insn leaf 0x01050110 (`add x0, x0, #0x24; ret`)!
    if (__builtin_expect(target == 0x01050110ull, 0)) {
        t10_comp_fill_push(fb, m, target, this_ptr, comp_va, NULL, (uint8_t)phase, 0u, 1u);
        c->x[0] = this_ptr + 0x24ull;
        return;
    }
    // Wave K: Direct-HLE fast-path skips t10_is_noop_ret_pc binary search, cross-TU
    // acnh_perf_should_skip_component, and rt_dispatch on proven hot non-skippable targets!
    if (__builtin_expect(g_acnh_p1_prof_cpu != c, 1) && (target >> 32) == 0ull) {
        void (*dfn)(Cpu *) = t10_resolve_direct_comp_hle_fn((uint32_t)target);
        if (dfn != NULL) {
            t10_comp_fill_push(fb, m, target, this_ptr, comp_va, dfn, (uint8_t)phase, 0u, 0u);
            uint64_t saved_lr = c->x[30];
            c->x[0]  = this_ptr;
            c->x[30] = ret_lr;
            dfn(c);
            c->x[30] = saved_lr;
            return;
        }
    }
#endif

    // Zero-dispatch skip of verified no-op RET ComponentBase & Actor PCs (dropped from flat cache!)
    if (__builtin_expect(t10_is_noop_ret_pc(target), 0)) {
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t skippable = (uint8_t)t10_is_perf_skippable_pc(target, phase);
    t10_comp_fill_push(fb, m, target, this_ptr, comp_va, NULL, (uint8_t)phase, skippable, 0u);
    // Wave 18 Stage B2 / Wave K: Inline whitelist pre-filter skips 95%+ cross-TU calls without
    // changing a single skip decision (never skips ModelComponent/StateMachine!).
    if (__builtin_expect(skippable != 0u &&
                         acnh_perf_should_skip_component(c, comp_va, target, phase), 0)) {
        return;
    }
    if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
        uint64_t pt0 = wiiu_time_ns();
        if (!t10_try_direct_comp_hle(c, this_ptr, target, ret_lr)) {
            c->x[0] = this_ptr;
            t10_call(c, target, ret_lr);
        }
        acnh_p1_prof_record((uint32_t)target, wiiu_time_ns() - pt0);
        return;
    }
#endif

    c->x[0] = this_ptr;
    t10_call(c, target, ret_lr);
}

static void ACNH_HOT exec_actor_component_list_walk_from(Cpu *c, uint64_t cur_obj, uint64_t end_obj,
                                                         int64_t off
#ifndef GAME_HOT_HLE_STANDALONE
                                                         , T10CompFillBuf *fb
#endif
) {
    uint8_t *m = c->mem;
    do {
#ifndef GAME_HOT_HLE_STANDALONE
        if (fb != NULL) {
            if ((cur_obj >> 32) != 0ull) {
                fb->cacheable = 0u;
            } else {
                fb->cur_node_va = (uint32_t)cur_obj;
            }
        }
#endif
        uint64_t vtbl = m_ld64(m, (uint32_t)cur_obj);
        uint64_t fn   = m_ld64(m, (uint32_t)vtbl);
        if (__builtin_expect(fn == 0x01032490ull, 1)) {
            // Devirtualize 0x01032490 (sead::Delegate::invoke) bit-exactly:
            //   comp = [cur_obj+0x08], mptr = [cur_obj+0x10], madj = [cur_obj+0x18]
            uint64_t comp = m_ld64(m, (uint32_t)cur_obj + 0x08u);
            if (__builtin_expect(comp != 0ull, 1)) {
                uint64_t mptr    = m_ld64(m, (uint32_t)cur_obj + 0x10u);
                uint64_t madj    = m_ld64(m, (uint32_t)cur_obj + 0x18u);
                uint64_t is_virt = madj & 1ull;
                if (__builtin_expect((is_virt | mptr) != 0ull, 1)) {
                    uint64_t this_ptr = comp + (uint64_t)((int64_t)madj >> 1);
                    uint64_t target   = is_virt
                        ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)this_ptr) + mptr))
                        : mptr;
                    if (__builtin_expect(target >= 0x010320e0ull && target <= 0x01032110ull &&
                                         (target & 0xfull) == 0ull, 1)) {
                        uint32_t comp_phase = (uint32_t)((target - 0x010320e0ull) >> 4);
                        t10_exec_component_phase(c, this_ptr, comp_phase, 0x010329b0ull, 0u
#ifndef GAME_HOT_HLE_STANDALONE
                                                 , fb
#endif
                        );
                    } else
#ifndef GAME_HOT_HLE_STANDALONE
                    if (__builtin_expect(target == 0x01050110ull, 0)) {
                        t10_comp_fill_push(fb, m, target, this_ptr, comp, NULL, 0xffu, 0u, 1u);
                        c->x[0] = this_ptr + 0x24ull;
                    } else
#endif
                    if (__builtin_expect(!t10_is_noop_ret_pc(target), 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
                        void (*dfn)(Cpu *) = ((target >> 32) == 0ull)
                            ? t10_resolve_direct_comp_hle_fn((uint32_t)target) : NULL;
                        t10_comp_fill_push(fb, m, target, this_ptr, comp, dfn, 0xffu, 0u, 0u);
                        if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
                            uint64_t pt0 = wiiu_time_ns();
                            c->x[0] = this_ptr;
                            t10_call(c, target, 0x010329b0ull);
                            acnh_p1_prof_record((uint32_t)target, wiiu_time_ns() - pt0);
                        } else if (dfn != NULL) {
                            uint64_t saved_lr = c->x[30];
                            c->x[0]  = this_ptr;
                            c->x[30] = 0x010329b0ull;
                            dfn(c);
                            c->x[30] = saved_lr;
                        } else
#endif
                        {
                            c->x[0] = this_ptr;
                            t10_call(c, target, 0x010329b0ull);
                        }
                    }
                }
            }
        } else
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn == 0x01050110ull, 0)) {
            t10_comp_fill_push(fb, m, fn, cur_obj, cur_obj, NULL, 0xffu, 0u, 1u);
            c->x[0] = cur_obj + 0x24ull;
        } else
#endif
        if (__builtin_expect(!t10_is_noop_ret_pc(fn), 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            void (*dfn)(Cpu *) = ((fn >> 32) == 0ull)
                ? t10_resolve_direct_comp_hle_fn((uint32_t)fn) : NULL;
            t10_comp_fill_push(fb, m, fn, cur_obj, cur_obj, dfn, 0xffu, 0u, 0u);
            if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
                uint64_t pt0 = wiiu_time_ns();
                c->x[0] = cur_obj;
                t10_call(c, fn, 0x010329b0ull);
                acnh_p1_prof_record((uint32_t)fn, wiiu_time_ns() - pt0);
            } else if (dfn != NULL) {
                uint64_t saved_lr = c->x[30];
                c->x[0]  = cur_obj;
                c->x[30] = 0x010329b0ull;
                dfn(c);
                c->x[30] = saved_lr;
            } else
#endif
            {
                c->x[0] = cur_obj;
                t10_call(c, fn, 0x010329b0ull);
            }
        }
        uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 0x08u);
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);
}

#ifndef GAME_HOT_HLE_STANDALONE
static inline int t10_comp_entry_match(const T10FlatCompCacheEntry *ent,
                                       uint32_t cur_epoch, uint32_t actor32,
                                       uint32_t actor_vtbl, uint32_t list32,
                                       uint8_t phase, uint32_t first_node,
                                       uint32_t last_nd, uint32_t list_cnt,
                                       uint32_t list_off, uint32_t head_vtbl,
                                       uint32_t tail_vtbl) {
    return (ent->actor_va   == actor32           &&
            ent->phase      == phase             &&
            ent->valid      != 0u                &&
            ent->heap_epoch == cur_epoch         &&
            ent->list_va    == list32            &&
            ent->actor_vtbl == actor_vtbl        &&
            ent->list_head  == first_node        &&
            ent->list_tail  == last_nd           &&
            ent->list_cnt   == (uint8_t)list_cnt &&
            ent->list_off   == list_off          &&
            ent->head_vtbl  == head_vtbl         &&
            ent->tail_vtbl  == tail_vtbl);
}

static __attribute__((noinline)) ACNH_HOT void exec_actor_component_list_snap_multi(
    Cpu *c, T10FlatCompCacheEntry *ent, const T10FlatCompExtra *ex,
    uint32_t cur_epoch, uint32_t list32,
    uint32_t first_node, uint32_t last_nd, uint32_t list_cnt,
    uint64_t sentinel, uint64_t cur_obj, uint64_t end_obj, int64_t off, uint32_t n_live) {
    const uint8_t *m = c->mem;
    // Stack snapshot before calling any guest callback -> 100% re-entrancy safe!
    T10FlatCompItem snap[T10_COMP_CACHE_MAX];
    snap[0] = ent->item0;
    memcpy(&snap[1], ex->tail, (n_live - 1u) * sizeof(T10FlatCompItem));
    // Pre-validate every cached component & this_ptr live vtable + heap bounds before running
    // item 0; on ANY mismatch, invalidate cache and fall back cleanly to full linked-list walk.
    for (uint32_t i = 0u; i < n_live; i++) {
        if (__builtin_expect(!t10_comp_item_live_ok(m, &snap[i]), 0)) {
            ent->valid = 0u;
            exec_actor_component_list_walk_from(c, cur_obj, end_obj, off, NULL);
            return;
        }
    }
    for (uint32_t i = 0u; i < n_live; i++) {
        const T10FlatCompItem *it = &snap[i];
        if (i != 0u &&
            __builtin_expect(rt_heap_destroy_epoch() != cur_epoch ||
                             m_ld32(m, list32 + 0x18u) != list_cnt ||
                             m_ldp32(m, list32 + 0x10u) != first_node ||
                             m_ldp32(m, list32 + 0x08u) != last_nd ||
                             !t10_comp_item_live_ok(m, it), 0)) {
            // List, heap epoch, or component vtable mutated mid-walk -> invalidate cache & finish remaining live nodes!
            ent->valid = 0u;
            uint64_t link_va = (uint64_t)snap[i - 1u].node_va + (uint64_t)off + 8ull;
            if ((link_va >> 32) == 0ull && t10_va_valid((uint32_t)link_va, 8u)) {
                uint64_t next_nd = m_ld64(m, (uint32_t)link_va);
                if (next_nd != sentinel && (next_nd >> 32) == 0ull &&
                    t10_va_valid((uint32_t)next_nd, 16u)) {
                    exec_actor_component_list_walk_from(c, next_nd - (uint64_t)off, end_obj, off, NULL);
                }
            }
            return;
        }
        if (__builtin_expect(it->skippable != 0u &&
                             acnh_perf_should_skip_component(c, (uint64_t)it->comp_va,
                                                             (uint64_t)it->target_pc,
                                                             (uint32_t)it->phase), 0)) {
            continue;
        }
        if (__builtin_expect(it->is_01050110 != 0u, 0)) {
            c->x[0] = (uint64_t)it->this_ptr + 0x24ull;
            continue;
        }
        if (it->direct_fn != NULL) {
            uint64_t saved_lr = c->x[30];
            c->x[0]  = (uint64_t)it->this_ptr;
            c->x[30] = 0x010329b0ull;
            it->direct_fn(c);
            c->x[30] = saved_lr;
        } else {
            c->x[0] = (uint64_t)it->this_ptr;
            t10_call(c, (uint64_t)it->target_pc, 0x010329b0ull);
        }
    }
}

static __attribute__((noinline)) void exec_actor_component_list_fill_miss(
    Cpu *c, T10CompCacheTable *tbl, T10FlatCompCacheEntry *ent,
    uint32_t cur_epoch, uint32_t actor32,
    uint32_t actor_vtbl, uint32_t list32, uint8_t phase,
    uint64_t first_node, uint64_t last_nd, uint32_t list_cnt,
    uint32_t head_vtbl, uint32_t tail_vtbl, uint32_t last_obj,
    uint64_t cur_obj, uint64_t end_obj, int64_t off) {
    const uint8_t *m = c->mem;
    // Cache miss -> walk live list while populating flat snapshot!
    T10CompFillBuf fb;
    fb.count       = 0u;
    fb.cur_node_va = 0u;
    fb.cacheable   = 1u;
    exec_actor_component_list_walk_from(c, cur_obj, end_obj, off, &fb);
    if (fb.cacheable != 0u &&
        rt_heap_destroy_epoch() == cur_epoch &&
        m_ldp32(m, actor32) == actor_vtbl &&
        m_ld32(m, list32 + 0x18u) == list_cnt &&
        m_ldp32(m, list32 + 0x10u) == (uint32_t)first_node &&
        m_ldp32(m, list32 + 0x08u) == (uint32_t)last_nd &&
        m_ldp32(m, (uint32_t)cur_obj) == head_vtbl &&
        m_ldp32(m, last_obj) == tail_vtbl) {
        ent->valid      = 0u;
        ent->heap_epoch = cur_epoch;
        ent->actor_va   = actor32;
        ent->actor_vtbl = actor_vtbl;
        ent->list_va    = list32;
        ent->list_head  = (uint32_t)first_node;
        ent->list_tail  = (uint32_t)last_nd;
        ent->list_cnt   = (uint8_t)list_cnt;
        ent->list_off   = (uint32_t)off;
        ent->head_vtbl  = head_vtbl;
        ent->tail_vtbl  = tail_vtbl;
        ent->phase      = phase;
        ent->n_live     = (uint8_t)fb.count;
        ent->extra_slot = 0u;
        ent->extra_gen  = 0u;
        if (fb.count != 0u) {
            ent->item0 = fb.items[0];
            if (fb.count > 1u) {
                uint32_t eslot = (tbl->extra_cur++) & tbl->extra_mask;
                uint32_t egen  = ++tbl->extra_gen;
                if (__builtin_expect(egen == 0u, 0)) {
                    egen = ++tbl->extra_gen;
                }
                T10FlatCompExtra *ex = &tbl->extras[eslot];
                ex->gen = 0u;
                memcpy(ex->tail, &fb.items[1], (fb.count - 1u) * sizeof(T10FlatCompItem));
                ex->gen = egen;
                ent->extra_slot = (uint16_t)eslot;
                ent->extra_gen  = egen;
            }
        }
        ent->valid = 1u;
    }
}
#endif

static __attribute__((noinline)) ACNH_HOT void exec_actor_component_list_native(
    Cpu *c, uint64_t actor_va, uint64_t list_va, uint8_t phase) {
    uint8_t *m = c->mem;
    uint64_t first_node = m_ld64(m, (uint32_t)list_va + 0x10u);
    uint64_t sentinel   = list_va + 0x08ull;
    if (first_node == sentinel) {
        return;
    }
    int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)list_va + 0x1cu);
    uint64_t end_obj = sentinel - (uint64_t)off;
    uint64_t cur_obj = first_node - (uint64_t)off;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t list32   = (uint32_t)list_va;
    uint32_t actor32  = (uint32_t)actor_va;
    uint64_t last_nd  = m_ld64(m, list32 + 0x08u);
    uint32_t list_cnt = m_ld32(m, list32 + 0x18u);
    uint32_t last_obj = (uint32_t)(last_nd - (uint64_t)off);
    if (__builtin_expect(g_acnh_p1_prof_cpu != c &&
                         list_cnt > 0u && list_cnt <= 32u &&
                         last_nd != 0ull && last_nd != sentinel &&
                         (actor_va >> 32) == 0ull && (list_va >> 32) == 0ull &&
                         (first_node >> 32) == 0ull && (last_nd >> 32) == 0ull &&
                         t10_va_valid(actor32, 8u) &&
                         t10_va_valid((uint32_t)cur_obj, 8u) &&
                         t10_va_valid(last_obj, 8u), 1)) {
        uint32_t cur_epoch  = rt_heap_destroy_epoch();
        uint32_t actor_vtbl = m_ldp32(m, actor32);
        uint32_t head_vtbl  = m_ldp32(m, (uint32_t)cur_obj);
        uint32_t tail_vtbl  = m_ldp32(m, last_obj);
        uint32_t core_idx   = t10_comp_cache_core_idx(c);
        T10CompCacheTable *tbl = &s_t10_comp_tables[core_idx];
        // Multiplicative mix avoids (actor32>>5)^(list32>>5) upper-bit cancellation when list32 = actor32 + off!
        uint32_t h       = (actor32 * 0x9e3779b1u) ^ (list32 * 0x85ebca6bu) ^ ((uint32_t)phase * 0xc2b2ae35u);
        uint32_t set_idx = (h ^ (h >> 16)) & tbl->set_mask;
        T10FlatCompCacheEntry *way0 = &tbl->entries[set_idx << 1];
        T10FlatCompCacheEntry *way1 = way0 + 1;
        T10FlatCompCacheEntry *ent  = NULL;

        if (__builtin_expect(t10_comp_entry_match(way0, cur_epoch, actor32, actor_vtbl, list32, phase,
                                                  (uint32_t)first_node, (uint32_t)last_nd, list_cnt,
                                                  (uint32_t)off, head_vtbl, tail_vtbl), 1)) {
            ent = way0;
        } else if (t10_comp_entry_match(way1, cur_epoch, actor32, actor_vtbl, list32, phase,
                                        (uint32_t)first_node, (uint32_t)last_nd, list_cnt,
                                        (uint32_t)off, head_vtbl, tail_vtbl)) {
            ent = way1;
        }

        if (__builtin_expect(ent != NULL, 1)) {
            uint32_t n_live = (uint32_t)ent->n_live;
            if (__builtin_expect(n_live == 0u, 0)) {
                return; // Verified all-noop component list -> 0-call instant return!
            }
            if (__builtin_expect(n_live == 1u, 1)) {
                // Wave Q8 (Rank 8): Zero-memcpy single-component fast path (inline item0,
                // register-only snapshot before call -> 100% re-entrancy safe!).
                const T10FlatCompItem *it = &ent->item0;
                if (__builtin_expect(!t10_comp_item_live_ok(m, it), 0)) {
                    ent->valid = 0u;
                    exec_actor_component_list_walk_from(c, cur_obj, end_obj, off, NULL);
                    return;
                }
                uint32_t comp_va    = it->comp_va;
                uint32_t this_ptr   = it->this_ptr;
                uint32_t target_pc  = it->target_pc;
                void (*direct_fn)(Cpu *) = it->direct_fn;
                uint8_t  it_phase   = it->phase;
                uint8_t  skippable  = it->skippable;
                uint8_t  is_01050110 = it->is_01050110;
                if (__builtin_expect(skippable != 0u &&
                                     acnh_perf_should_skip_component(c, (uint64_t)comp_va,
                                                                     (uint64_t)target_pc,
                                                                     (uint32_t)it_phase), 0)) {
                    return;
                }
                if (__builtin_expect(is_01050110 != 0u, 0)) {
                    c->x[0] = (uint64_t)this_ptr + 0x24ull;
                    return;
                }
                if (direct_fn != NULL) {
                    uint64_t saved_lr = c->x[30];
                    c->x[0]  = (uint64_t)this_ptr;
                    c->x[30] = 0x010329b0ull;
                    direct_fn(c);
                    c->x[30] = saved_lr;
                } else {
                    c->x[0] = (uint64_t)this_ptr;
                    t10_call(c, (uint64_t)target_pc, 0x010329b0ull);
                }
                return;
            }
            if (__builtin_expect(n_live <= T10_COMP_CACHE_MAX, 1)) {
                const T10FlatCompExtra *ex = &tbl->extras[ent->extra_slot & tbl->extra_mask];
                if (__builtin_expect(ex->gen == ent->extra_gen && ent->extra_gen != 0u, 1)) {
                    exec_actor_component_list_snap_multi(c, ent, ex, cur_epoch, list32,
                                                         (uint32_t)first_node, (uint32_t)last_nd, list_cnt,
                                                         sentinel, cur_obj, end_obj, off, n_live);
                    return;
                }
            }
            ent->valid = 0u;
        } else {
            if (way0->valid == 0u || way0->heap_epoch != cur_epoch) {
                ent = way0;
            } else if (way1->valid == 0u || way1->heap_epoch != cur_epoch) {
                ent = way1;
            } else {
                ent = ((tbl->evict_rr++ & 1u) == 0u) ? way0 : way1;
            }
        }

        exec_actor_component_list_fill_miss(c, tbl, ent, cur_epoch, actor32, actor_vtbl, list32, phase,
                                            first_node, last_nd, list_cnt,
                                            head_vtbl, tail_vtbl, last_obj,
                                            cur_obj, end_obj, off);
        return;
    }
    exec_actor_component_list_walk_from(c, cur_obj, end_obj, off, NULL);
#else
    (void)actor_va;
    (void)phase;
    exec_actor_component_list_walk_from(c, cur_obj, end_obj, off);
#endif
}

ACNH_HOT void hle_game_01032970(Cpu *c) {
    uint64_t list_va = c->x[0];
    if (__builtin_expect(m_ld64(c->mem, (uint32_t)list_va + 0x10u) == list_va + 0x08ull, 0)) {
        return;
    }
    exec_actor_component_list_native(c, list_va, list_va, 0xffu);
}

// ============================================================================
// 2. 0x01028cb0: Actor::executePhase (58 insns, 18.7% incl)
//    Checks weak perf-skip hook first, dispatches ActorComponentList::exec natively,
//    handles phase-1 post-callback (0x01028da0) and atomic actor flag transitions.
// ============================================================================

ACNH_HOT void hle_game_01028cb0(Cpu *c) {
    uint64_t actor = c->x[0];
    uint32_t phase = (uint32_t)c->x[1];
    uint8_t *m     = c->mem;

    uint32_t flags_va = (uint32_t)actor + 0x248u;
    uint32_t flags    = m_ld32(m, flags_va);

    // Wave I A1: Hoist empty-list check BEFORE acnh_perf_should_skip_actor_phase()!
    // An active actor ((flags & 2) == 0) with an empty component list (first_node == sentinel)
    // and no P1 post-callback / P3 flag-0x80 clear is a guaranteed 0-write, 0-call no-op.
    if (__builtin_expect((flags & 0x2u) == 0u, 1)) {
        uint64_t base       = actor + 0xc0ull;
        uint64_t list       = (phase < 4u) ? (base + ((uint64_t)(int64_t)(int32_t)phase << 5)) : base;
        uint64_t first_node = m_ld64(m, (uint32_t)list + 0x10u);
        uint64_t sentinel   = list + 0x08ull;
        if (__builtin_expect(first_node == sentinel, 0)) {
            if (phase == 0u || phase == 2u) {
                return;
            }
            if (phase == 1u && m_ld8(m, (uint32_t)actor + 0x260u) == 0u) {
                return;
            }
            if (phase == 3u && (flags & 0x80u) == 0u) {
                return;
            }
        }
    }

    if (__builtin_expect(acnh_perf_should_skip_actor_phase(m, actor, phase), 0)) {
        return;
    }

    if (__builtin_expect((flags & 0x2u) == 0u, 1)) {
        uint64_t base = actor + 0xc0ull;
        uint64_t list = (phase < 4u) ? (base + ((uint64_t)(int64_t)(int32_t)phase << 5)) : base;
        exec_actor_component_list_native(c, actor, list, (uint8_t)phase);

        uint32_t post_flags = m_ld32(m, flags_va);
        if ((post_flags & 0x2u) == 0u && phase == 1u && m_ld8(m, (uint32_t)actor + 0x260u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
                uint64_t pt0 = wiiu_time_ns();
                c->x[0] = actor;
                t10_call(c, 0x01028da0ull, 0x01028d0cull);
                acnh_p1_prof_record(0x01028da0u, wiiu_time_ns() - pt0);
            } else
#endif
            {
                c->x[0] = actor;
                t10_call(c, 0x01028da0ull, 0x01028d0cull);
            }
            (void)m_ld32(m, flags_va);
            return;
        }
    } else {
        if (phase != 3u) {
            (void)m_ld32(m, flags_va);
            return;
        }
        uint32_t f2 = m_ld32(m, flags_va);
        if ((f2 & 0x2000u) != 0u) {
            // Original: (old & 0xfffffffb) | 0x4 == old | 0x4
            t10_atomic_or32(c, flags_va, 0x4u);
        } else {
            t10_atomic_or32(c, flags_va, 0x2000u);
        }
    }

    // L_01028d64: clear bit 7 (0x80) atomically on phase 3 if set
    uint32_t end_flags = m_ld32(m, flags_va);
    if (phase == 3u && (end_flags & 0x80u) != 0u) {
        t10_atomic_and32(c, flags_va, 0xffffff7fu);
    }
}

// W22: per-phase main-thread wall-clock timers (see acnh_perf_hooks.h)
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_PHASE_TIMERS) && ACNH_PHASE_TIMERS
#define T10_PHASE_TIMERS 1
#else
#define T10_PHASE_TIMERS 0
#endif

// ============================================================================
// 3. 0x029b6550: sead::FixedSizeJQ::run (154 insns, 11.1% incl)
//    Caches TLS/core lookup ONCE per batch (eliminating 4 dead duplicate calls),
//    claims a batch under spinlock, increments per-core mod-9 ring counter,
//    and invokes each Job's vtable[+0x10] (skipping 0x010019c0 no-ops).
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Wave 23/71: Fast low-contention batch claim for FixedSizeJQ::run & hoisted Worker::proc_ drain.
//   1. Lock-free empty pre-check skips jq+0x1c spinlock entirely once cur_idx >= total.
//   2. Balanced Core-1 / Core-2 adaptive batching (when worker != 0u):
//        - Main (core_id == 0) while workers participate ([jq+0x68]|[jq+0x6c] != 0): claims 2
//          jobs when rem > 16 (cutting spinlocks in half) and 1 job when rem <= 16.
//        - Core 0 (raw_core == 0u, GX2-shared): always 1 job so Core 0 never strands a batch.
//        - Core 2 (raw_core != 0u): claims 2 jobs when rem > 16 and 1 job when rem <= 16,
//          stopping slower Core 2 from stranding Core 1 with 4-job tails at WorkerMgr::sync!
//   3. Zero-CAS release store via t10_spinlock_release (stl32 -> lwsync; stwbrx).
enum {
    T10_JQ_KIND_NORMAL = 0u,
    T10_JQ_KIND_LIGHT  = 1u, // 0x02af3540 (28/f light jobs)
    T10_JQ_KIND_HEAVY  = 2u, // 0x02afa720 (Stage 1/2 heavy ModelScene jobs)
};

// Wave Q9 (Cut Q9-5B) / E6 / Wave W.8.2: Classify JQ job-0 vtable ONCE per JQ drain instead of
// re-chasing jq+0xb0 -> +0xb8 -> j0 -> vt0 -> +0x10 on every single batch claim!
static inline uint32_t t10_jq_classify_kind(const uint8_t *m, uint32_t jcap, uint32_t jarr) {
    if (jcap != 0u && jarr >= 0x03200000u) {
        uint32_t j0 = m_ldp32(m, jarr);
        if (j0 >= 0x03200000u) {
            uint32_t vt0 = m_ldp32(m, j0);
            if (vt0 >= 0x03200000u) {
                uint64_t fn0 = m_ld64(m, vt0 + 0x10u);
                if (fn0 == 0x02af3540ull) {
                    return T10_JQ_KIND_LIGHT;
                }
                if (fn0 == 0x02afa720ull) {
                    return T10_JQ_KIND_HEAVY;
                }
            }
        }
    }
    return T10_JQ_KIND_NORMAL;
}

static inline uint32_t t10_jq_claim_batch_wiiu_atomic(Cpu *c, uint32_t jq, uint32_t max_jobs,
                                                      uint32_t total, uint32_t core_id,
                                                      uint32_t worker, uint32_t jq_kind,
                                                      uint32_t raw_core,
                                                      uint32_t *out_start, uint32_t *out_end,
                                                      uint32_t *out_ran) {
    uint8_t *m = c->mem;
    int is_light_jq = (jq_kind == T10_JQ_KIND_LIGHT);
    int is_heavy_jq = (jq_kind == T10_JQ_KIND_HEAVY);

    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 3u);
    }
    uint32_t cur_va        = jq + 0xc4u;
    uint32_t multi_workers = (m_ld32(m, jq + 0x68u) | m_ld32(m, jq + 0x6cu));
    uint32_t start_idx, ran_count, next;
    for (;;) {
        start_idx = (uint32_t)ldx32(c, (uint64_t)cur_va);
        if (__builtin_expect(start_idx >= total, 0)) {
            if (worker != 0u) {
                m_st32(m, worker + 0x108u, 4u);
            }
            *out_start = start_idx;
            *out_end   = 0xffffffffu;
            *out_ran   = 0u;
            return 1u;
        }
        uint32_t rem     = total - start_idx;
        uint32_t eff_max = max_jobs;
        if (core_id == 0u && worker != 0u) {
            if (multi_workers != 0u) {
                if (is_light_jq) {
                    eff_max = 4u;
                } else {
                    eff_max = (rem > 16u) ? 2u : 1u;
                }
            }
        } else if (worker != 0u) {
            if (raw_core == 0u) {
                eff_max = is_light_jq ? 2u : 1u;
            } else if (is_light_jq) {
                eff_max = 4u;
            } else if (is_heavy_jq) {
                eff_max = 1u;
            } else {
                eff_max = (rem > 16u) ? 2u : 1u;
            }
        }
        ran_count = (rem > eff_max) ? eff_max : rem;
        next      = start_idx + ran_count;
        if (__builtin_expect(stx32(c, (uint64_t)cur_va, (uint64_t)next) == 0u, 1)) {
            break;
        }
    }
    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 4u);
    }

    *out_start = start_idx;
    *out_end   = (ran_count != 0u) ? (next - 1u) : 0xffffffffu;
    *out_ran   = ran_count;
    return (next >= total) ? 1u : 0u;
}

static inline uint32_t t10_jq_claim_batch_wiiu_hoisted(Cpu *c, uint32_t jq, uint32_t max_jobs,
                                                       uint32_t core_id, uint32_t worker,
                                                       uint32_t jq_kind, uint32_t raw_core,
                                                       uint32_t *out_start, uint32_t *out_end,
                                                       uint32_t *out_ran) {
    uint8_t *m = c->mem;
    if (__builtin_expect(max_jobs == 0u, 0)) {
        *out_start = 0u;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }
    uint32_t total_peek = m_ld32(m, jq + 0xc0u);
    if (__builtin_expect(total_peek == 0u || m_ld32(m, jq + 0xc4u) >= total_peek, 0)) {
        *out_start = 0u;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }
    if (core_id == 0u && worker != 0u &&
        (m_ld32(m, jq + 0x68u) | m_ld32(m, jq + 0x6cu)) == 0u) {
        uint32_t start_idx = m_ld32(m, jq + 0xc4u);
        uint32_t rem       = (total_peek > start_idx) ? (total_peek - start_idx) : 0u;
        uint32_t ran_count = rem;
        uint32_t next      = start_idx + ran_count;
        m_st32(m, jq + 0xc4u, next);
        *out_start = start_idx;
        *out_end   = (ran_count != 0u) ? (next - 1u) : 0xffffffffu;
        *out_ran   = ran_count;
        return 1u;
    }
    // R6 Rank 3: SeadWorker1 (Core 0) early-bail when GX2 is replaying or has FIFO work pending
    // and another core (Core 1 w0 at jq+0x64 or Core 2 w2 at jq+0x6c) is enrolled on jq.
    // Single-core Core-0-only JQs never bail (deadlock-free), eliminating prio-10 AcnhGx2Owner stalls.
    if (__builtin_expect(raw_core == 0u && core_id != 0u && worker != 0u &&
                         (t10_gx2_replaying() | t10_gx2_fifo_pending()) != 0u &&
                         (m_ld32(m, jq + 0x64u) | m_ld32(m, jq + 0x6cu)) != 0u, 0)) {
        *out_start = total_peek;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }
    return t10_jq_claim_batch_wiiu_atomic(c, jq, max_jobs, total_peek, core_id, worker,
                                          jq_kind, raw_core, out_start, out_end, out_ran);
}

static inline uint32_t t10_jq_claim_batch_wiiu(Cpu *c, uint32_t jq, uint32_t max_jobs,
                                               uint32_t core_id, uint32_t worker,
                                               uint32_t *out_start, uint32_t *out_end,
                                               uint32_t *out_ran) {
    uint8_t *m = c->mem;
    if (__builtin_expect(max_jobs == 0u, 0)) {
        *out_start = 0u;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }
    uint32_t total_peek = m_ld32(m, jq + 0xc0u);
    if (__builtin_expect(total_peek == 0u || m_ld32(m, jq + 0xc4u) >= total_peek, 0)) {
        *out_start = 0u;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }

    // Wave 25: Single-core JQ fast path (only main participates: [jq+0x68]|[jq+0x6c] == 0).
    // No other worker is active on this JQ, so claim without jq+0x1c spinlock overhead.
    if (core_id == 0u && worker != 0u &&
        (m_ld32(m, jq + 0x68u) | m_ld32(m, jq + 0x6cu)) == 0u) {
        uint32_t start_idx = m_ld32(m, jq + 0xc4u);
        uint32_t rem       = (total_peek > start_idx) ? (total_peek - start_idx) : 0u;
        uint32_t ran_count = rem;
        uint32_t next      = start_idx + ran_count;
        m_st32(m, jq + 0xc4u, next);
        *out_start = start_idx;
        *out_end   = (ran_count != 0u) ? (next - 1u) : 0xffffffffu;
        *out_ran   = ran_count;
        return 1u;
    }

    uint32_t raw_core = (core_id != 0u && worker != 0u) ? (uint32_t)wiiu_current_core() : 1u;
    // R6 Rank 3: SeadWorker1 (Core 0) early-bail when GX2 is replaying or has FIFO work pending
    // and another core (Core 1 w0 at jq+0x64 or Core 2 w2 at jq+0x6c) is enrolled on jq.
    // Single-core Core-0-only JQs never bail (deadlock-free), eliminating prio-10 AcnhGx2Owner stalls.
    if (__builtin_expect(raw_core == 0u && core_id != 0u && worker != 0u &&
                         (t10_gx2_replaying() | t10_gx2_fifo_pending()) != 0u &&
                         (m_ld32(m, jq + 0x64u) | m_ld32(m, jq + 0x6cu)) != 0u, 0)) {
        *out_start = total_peek;
        *out_end   = 0xffffffffu;
        *out_ran   = 0u;
        return 1u;
    }

    uint32_t jq_kind  = t10_jq_classify_kind(m, m_ld32(m, jq + 0xb0u), m_ldp32(m, jq + 0xb8u));
    return t10_jq_claim_batch_wiiu_atomic(c, jq, max_jobs, total_peek, core_id, worker,
                                          jq_kind, raw_core, out_start, out_end, out_ran);
}

// ============================================================================
// Wave Q3: Lock-Free 3-Core FixedSizeJQ::run Assist (ZERO lwarx rA!=0, ZERO races!)
//   When Core 1 (core_id == 0) executes a single-core FixedSizeJQ batch of count >= 2
//   whose jobs are ALL Nintendo-parallel-safe ModelScene/ModelUnit/scene_cb callbacks
//   (0x02af3540, 0x02afa720, 0x02ae4680, 0x02c6fea0 — e.g. Stage 11 under GX2 push_override=1!),
//   Core 1 publishes a lock-free work wave onto dormant (or newly finishing!) sead::Worker threads
//   on Core 2 (and idle Core 0 when !g_gx2_replaying && !g_gx2_fifo_pending) via T10WorkerLatch!
//   - Dekker-safe gate(~OPEN) <-> active(++ / --) protocol guarantees Core 1 synchronously drains
//     every assisting helper (active == 0) BEFORE returning from FixedSizeJQ::run!
//   - Never touches guest jq+0xc4 / jq+0x70 / jq+0x98 from helpers (Core 1 owns all JQ counters!).
// ============================================================================
#define T10_JQ_ASSIST_OPEN 1u

typedef struct __attribute__((aligned(64))) T10JqAssist {
    volatile uint32_t gate     __attribute__((aligned(32))); // (seq << 1) | OPEN(1)
    volatile uint32_t active   __attribute__((aligned(32))); // count of helpers currently inside assist wave
    volatile uint32_t next_idx __attribute__((aligned(32))); // lock-free atomic job index [start..end)
    volatile uint32_t sleepers __attribute__((aligned(32))); // Core 1 sleeping on drain_cv
    volatile uint32_t cv_init;
    WiiuMutex        *drain_mtx;
    WiiuCond         *drain_cv;
    uint32_t          seq;
    uint32_t          end_idx;
    uint32_t          job_cap;
    uint32_t          job_arr;
    uint32_t          needs_arena;
    uint8_t          *mem;
} T10JqAssist;

static T10JqAssist s_t10_jq_assist;

static void t10_jq_assist_ensure_cv(void) {
    if (__builtin_expect(t10_host_load_acq32(&s_t10_jq_assist.cv_init) != 0u, 1)) {
        return;
    }
    wiiu_atomic_lock(59u);
    if (s_t10_jq_assist.cv_init == 0u) {
        s_t10_jq_assist.drain_mtx = wiiu_mutex_create();
        s_t10_jq_assist.drain_cv  = wiiu_cond_create();
        t10_host_store_rel32(&s_t10_jq_assist.cv_init, 1u);
    }
    wiiu_atomic_unlock(59u);
}

// Wave Q8 (Cut A3): Fast-skip pure empty virtuals AND proven empty 0x02a29050 render jobs
// (t36_jq_nngfx.c:5280-5288: w8 = [job+0x18], x1 = [job+0x20], disp = [job+0x28];
// when disp != 0 && (w8 > 4 || (x1 == 0 && (w8 | 4) == 4)), 0x02a29050 returns immediately).
static inline int t10_jq_job_is_noop(const uint8_t *m, uint64_t jfn, uint64_t job) {
    if (__builtin_expect(jfn == ACNH_EMPTY_VIRTUAL_PC, 0)) {
        return 1;
    }
    if (__builtin_expect(jfn == 0x02a29050ull, 0)) {
        uint32_t j32 = (uint32_t)job;
        uint32_t w8  = m_ld32(m, j32 + 0x18u);
        uint64_t x1  = m_ld64(m, j32 + 0x20u);
        if ((w8 > 4u || (x1 == 0ull && (w8 | 4u) == 4u)) &&
            m_ld64(m, j32 + 0x28u) != 0ull) {
            return 1;
        }
    }
    return 0;
}

static inline int t10_jq_assist_fn_is_safe(uint64_t fn) {
    return (fn == 0x02af3540ull ||
            fn == 0x02afa720ull ||
            fn == 0x02ae4680ull ||
            fn == 0x02c6fea0ull ||
            fn == 0x02a29050ull ||
            fn == ACNH_EMPTY_VIRTUAL_PC) ? 1 : 0;
}

static int t10_jq_assist_batch_eligible(const uint8_t *m, uint32_t jq,
                                        uint32_t start_idx, uint32_t end_idx,
                                        uint32_t *out_needs_arena) {
    *out_needs_arena = 0u;
    if (end_idx < start_idx || (end_idx - start_idx) < 1u) {
        return 0; // Need at least 2 jobs
    }
    if (t10_host_load_acq32(&s_t10_wlatch[0].worker_va) == 0u) {
        return 0; // No managed background sead::Worker threads registered yet
    }
    if ((t10_host_load_rlx32(&s_t10_jq_assist.gate) & T10_JQ_ASSIST_OPEN) != 0u) {
        return 0; // Non-reentrant guard (nested JQ runs serially)
    }
    uint32_t job_cap = m_ld32(m, jq + 0xb0u);
    uint32_t job_arr = m_ldp32(m, jq + 0xb8u);
    if (job_cap == 0u || job_arr < 0x03200000u) {
        return 0;
    }
    uint32_t needs_arena = 0u;
    uint32_t live_jobs   = 0u;
    for (uint32_t i = start_idx; i <= end_idx; i++) {
        uint32_t job_off = (job_cap > i) ? (i << 3) : 0u;
        uint64_t job     = m_ld64(m, job_arr + job_off);
        if (job < 0x03200000ull || (job >> 32) != 0ull) {
            return 0;
        }
        uint64_t jvtbl = m_ld64(m, (uint32_t)job);
        if (jvtbl < 0x03200000ull || (jvtbl >> 32) != 0ull) {
            return 0;
        }
        uint64_t jfn = m_ld64(m, (uint32_t)jvtbl + 0x10u);
        if (!t10_jq_assist_fn_is_safe(jfn)) {
            return 0;
        }
        if (t10_jq_job_is_noop(m, jfn, job)) {
            continue;
        }
        live_jobs++;
        if (jfn == 0x02a29050ull) {
            if (game_hot_hle_t22_in_layer_fanout() != 0u) {
                return 0;
            }
            uint32_t w8    = m_ld32(m, (uint32_t)job + 0x18u);
            uint64_t layer = m_ld64(m, (uint32_t)job + 0x20u);
            if (w8 > 1u || layer < 0x03200000ull || (layer >> 32) != 0ull) {
                return 0;
            }
            uint64_t lvt = m_ld64(m, (uint32_t)layer);
            if (lvt < 0x03200000ull || (lvt >> 32) != 0ull ||
                m_ld64(m, (uint32_t)lvt + 0x50u) != 0x02ab4090ull) {
                return 0;
            }
            needs_arena = 1u;
        }
    }
    if (live_jobs < 2u) {
        return 0;
    }
    *out_needs_arena = needs_arena;
    return 1;
}

static void t10_jq_assist_wake_helpers(const uint8_t *m) {
    uint32_t c0_ok = (t10_gx2_replaying() == 0u && t10_gx2_fifo_pending() == 0u) ? 1u : 0u;
    uint32_t c2_ok = (t10_audren_active() == 0u) ? 1u : 0u;
    if ((c0_ok | c2_ok) == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < T10_WORKER_LATCH_SLOTS; i++) {
        T10WorkerLatch *slot = &s_t10_wlatch[i];
        uint32_t wva = t10_host_load_acq32(&slot->worker_va);
        if (wva == 0u) {
            break;
        }
        // Check latch state FIRST so we never touch guest worker fields while a worker is
        // already running t10_jq_assist_worker_run (which sets worker+0x108 = 5 for 0x02a29050)!
        uint32_t st = t10_host_load_acq32(&slot->state);
        if (st != T10_LATCH_ARMED && st != T10_LATCH_SLEEPING) {
            continue;
        }
        if (t10_host_load_acq32(&slot->managed) == 0u ||
            t10_host_load_acq32(&slot->wstate) != T10_WSTATE_IDLE ||
            m_ld32(m, wva + 0x108u) != 0u ||
            m_ld32(m, wva + 0x128u) != 0u) {
            continue;
        }
        uint32_t sw_core = m_ld32(m, wva + 0x104u);
        if (sw_core == 1u && c0_ok == 0u) {
            continue;
        }
        if (sw_core == 2u && c2_ok == 0u) {
            continue;
        }
        if (sw_core == 0u || sw_core > 2u) {
            continue;
        }
        st = t10_host_load_acq32(&slot->state);
        if (st == T10_LATCH_ARMED) {
            if (t10_host_cas32(&slot->state, T10_LATCH_ARMED, T10_LATCH_ASSIST) != 0u) {
                continue;
            }
            st = t10_host_load_acq32(&slot->state);
        }
        if (st == T10_LATCH_SLEEPING) {
            t10_wlatch_ensure_cv(slot);
            wiiu_mutex_lock(slot->mtx);
            if (t10_host_load_acq32(&slot->state) == T10_LATCH_SLEEPING) {
                t10_host_store_rel32(&slot->state, T10_LATCH_ASSIST);
                wiiu_cond_signal(slot->cv);
            }
            wiiu_mutex_unlock(slot->mtx);
        }
    }
}

// Wave W.6 (Win #4): Broadcast s_t10_jq_assist.drain_cv during exit/unwind so
// t10_jq_assist_close_and_drain()'s untimed wiiu_cond_wait() can never hang on shutdown.
void t10_jq_assist_signal_stop(void) {
    if (t10_host_load_acq32(&s_t10_jq_assist.cv_init) != 0u &&
        s_t10_jq_assist.drain_mtx != NULL && s_t10_jq_assist.drain_cv != NULL) {
        bool lk = false;
        for (int attempt = 0; attempt < 5; attempt++) {
            lk = wiiu_mutex_trylock(s_t10_jq_assist.drain_mtx);
            if (lk) break;
            wiiu_thread_yield();
        }
        wiiu_cond_broadcast(s_t10_jq_assist.drain_cv);
        if (lk) wiiu_mutex_unlock(s_t10_jq_assist.drain_mtx);
    }
}

static void t10_jq_assist_close_and_drain(void) {
    (void)t10_host_fetch_and32(&s_t10_jq_assist.gate, ~T10_JQ_ASSIST_OPEN);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(t10_host_load_acq32(&s_t10_jq_assist.active) == 0u, 1)) {
        return;
    }
    for (uint32_t i = 0u; i < 400u; i++) {
        if (t10_host_load_rlx32(&s_t10_jq_assist.active) == 0u) {
            (void)t10_host_load_acq32(&s_t10_jq_assist.active);
            return;
        }
        __asm__ __volatile__("" ::: "memory");
    }
    uint32_t t0 = wiiu_tb32();
    for (uint32_t chunk = 0u; chunk < 128u; chunk++) {
        for (uint32_t sp = 0u; sp < 512u; sp++) {
            if (t10_host_load_rlx32(&s_t10_jq_assist.active) == 0u) {
                (void)t10_host_load_acq32(&s_t10_jq_assist.active);
                return;
            }
            __asm__ __volatile__("" ::: "memory");
        }
        if ((uint32_t)(wiiu_tb32() - t0) >= 3108u) {
            break;
        }
    }
    t10_jq_assist_ensure_cv();
    wiiu_mutex_lock(s_t10_jq_assist.drain_mtx);
    t10_host_fetch_add32(&s_t10_jq_assist.sleepers, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    KThread *kt = kernel_current_thread();
    while (t10_host_load_acq32(&s_t10_jq_assist.active) != 0u &&
           __atomic_load_n(&g_rt_unwind, __ATOMIC_RELAXED) == 0) {
        if (kt) kt->wait_kind = WAIT_CONDVAR;
        wiiu_cond_wait(s_t10_jq_assist.drain_cv, s_t10_jq_assist.drain_mtx);
        if (kt) kt->wait_kind = WAIT_NONE;
    }
    t10_host_fetch_add32(&s_t10_jq_assist.sleepers, (uint32_t)-1);
    wiiu_mutex_unlock(s_t10_jq_assist.drain_mtx);
}

static int t10_jq_assist_run_main(Cpu *c, uint32_t job_cap, uint32_t job_arr,
                                  uint32_t start_idx, uint32_t end_idx, uint32_t needs_arena) {
    if (needs_arena != 0u) {
        if (game_hot_hle_t22_in_layer_fanout() != 0u ||
            game_hot_hle_t22_try_arena_acquire(c, 0u) == 0) {
            return 0; // Fall back cleanly to serial execution when arena or fanout is busy!
        }
    }
    uint8_t *m      = c->mem;
    uint32_t end_ex = end_idx + 1u;

    s_t10_jq_assist.mem         = m;
    s_t10_jq_assist.job_cap     = job_cap;
    s_t10_jq_assist.job_arr     = job_arr;
    s_t10_jq_assist.end_idx     = end_ex;
    s_t10_jq_assist.needs_arena = needs_arena;
    t10_host_store_rlx32(&s_t10_jq_assist.next_idx, start_idx);
    uint32_t seq = (s_t10_jq_assist.seq + 1u) & 0x7fffffffu;
    if (__builtin_expect(seq == 0u, 0)) {
        seq = 1u;
    }
    s_t10_jq_assist.seq = seq;
    t10_host_store_rel32(&s_t10_jq_assist.gate, (seq << 1) | T10_JQ_ASSIST_OPEN);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    t10_jq_assist_wake_helpers(m);

    for (;;) {
        uint32_t idx = t10_host_fetch_add_rlx32(&s_t10_jq_assist.next_idx, 1u);
        if (idx >= end_ex) {
            break;
        }
        if (idx + 1u >= end_ex) {
            // Early gate close as soon as Core 1 claims the final job!
            (void)t10_host_fetch_and32(&s_t10_jq_assist.gate, ~T10_JQ_ASSIST_OPEN);
        }
        int64_t  job_off = (job_cap > idx) ? ((int64_t)(int32_t)idx << 3) : 0LL;
        uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
        uint64_t jvtbl   = m_ld64(m, (uint32_t)job);
        uint64_t jfn     = m_ld64(m, (uint32_t)jvtbl + 0x10u);
        if (__builtin_expect(!t10_jq_job_is_noop(m, jfn, job), 1)) {
            c->x[0] = job;
            t10_call_jq_job(c, jfn, 0x029b672cull);
        }
    }

    t10_jq_assist_close_and_drain();
    if (needs_arena != 0u) {
        game_hot_hle_t22_arena_release(0u);
    }
    return 1;
}

static void t10_jq_assist_worker_run(Cpu *c, uint32_t worker, uint32_t raw_core,
                                     uint32_t *io_seen_seq) {
    uint32_t g = t10_host_load_acq32(&s_t10_jq_assist.gate);
    if ((g & T10_JQ_ASSIST_OPEN) == 0u) {
        return;
    }
    uint32_t seq = g >> 1;
    if (io_seen_seq != NULL && *io_seen_seq == seq) {
        return;
    }
    if (raw_core == 0u && (t10_gx2_replaying() != 0u || t10_gx2_fifo_pending() != 0u)) {
        return;
    }
    if (raw_core != 0u && t10_audren_active() != 0u) {
        return;
    }

    // Dekker-safe join: active++ + SEQ_CST BEFORE re-reading gate!
    t10_host_fetch_add32(&s_t10_jq_assist.active, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t g2 = t10_host_load_acq32(&s_t10_jq_assist.gate);
    if ((g2 & T10_JQ_ASSIST_OPEN) != 0u && s_t10_jq_assist.mem == c->mem) {
        uint8_t *m           = c->mem;
        uint32_t end_ex      = s_t10_jq_assist.end_idx;
        uint32_t job_cap     = s_t10_jq_assist.job_cap;
        uint32_t job_arr     = s_t10_jq_assist.job_arr;
        uint32_t needs_arena = s_t10_jq_assist.needs_arena;
        uint32_t arena_cid   = 0xffffffffu;
        int      arena_ok    = 1;
        if (needs_arena != 0u) {
            // Wave Q4 (J5): Arena-safe 0x02a29050 assist — strictly requires in_layer_fanout==0,
            // non-blocking DisplayListPool arena acquire on my_cid, AND temporary worker+0x108=5
            // held strictly inside the core_active_mask critical section so t22_worker_is_dormant()
            // can NEVER concurrently claim this worker or collide on DisplayListPool!
            uint32_t my_cid = t10_get_sead_core_id(c);
            if (worker != 0u && my_cid >= 1u && my_cid <= 2u &&
                my_cid == m_ld32(m, worker + 0x104u) &&
                game_hot_hle_t22_in_layer_fanout() == 0u &&
                game_hot_hle_t22_try_arena_acquire(c, my_cid) != 0) {
                arena_cid = my_cid;
                m_st32(m, worker + 0x108u, 5u);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
            } else {
                arena_ok = 0;
            }
        }
        if (arena_ok) {
            uint64_t saved_x0 = c->x[0];
            int      finished = 0;
            for (;;) {
                if (raw_core == 0u && (t10_gx2_replaying() != 0u || t10_gx2_fifo_pending() != 0u)) {
                    break;
                }
                if (raw_core != 0u && t10_audren_active() != 0u) {
                    break;
                }
                if (needs_arena != 0u && game_hot_hle_t22_in_layer_fanout() != 0u) {
                    break;
                }
                if ((t10_host_load_rlx32(&s_t10_jq_assist.gate) & T10_JQ_ASSIST_OPEN) == 0u) {
                    finished = 1;
                    break;
                }
                uint32_t idx = t10_host_fetch_add_rlx32(&s_t10_jq_assist.next_idx, 1u);
                if (idx >= end_ex) {
                    finished = 1;
                    break;
                }
                int64_t  job_off = (job_cap > idx) ? ((int64_t)(int32_t)idx << 3) : 0LL;
                uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
                uint64_t jvtbl   = m_ld64(m, (uint32_t)job);
                uint64_t jfn     = m_ld64(m, (uint32_t)jvtbl + 0x10u);
                if (__builtin_expect(!t10_jq_job_is_noop(m, jfn, job), 1)) {
                    c->x[0] = job;
                    t10_call_jq_job(c, jfn, 0x029b672cull);
                }
            }
            c->x[0] = saved_x0;
            if (arena_cid <= 2u) {
                m_st32(m, worker + 0x108u, 0u);
                game_hot_hle_t22_arena_release(arena_cid);
            }
            if (finished && io_seen_seq != NULL) {
                *io_seen_seq = g2 >> 1;
            }
        }
    }
    uint32_t prev_act = t10_host_fetch_add32(&s_t10_jq_assist.active, (uint32_t)-1);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (prev_act == 1u && t10_host_load_acq32(&s_t10_jq_assist.sleepers) != 0u) {
        t10_jq_assist_ensure_cv();
        wiiu_mutex_lock(s_t10_jq_assist.drain_mtx);
        wiiu_cond_broadcast(s_t10_jq_assist.drain_cv);
        wiiu_mutex_unlock(s_t10_jq_assist.drain_mtx);
    }
}
#endif

ACNH_HOT void hle_game_029b6550(Cpu *c) {
    uint8_t *m          = c->mem;
    uint32_t jq         = (uint32_t)c->x[0];
    uint32_t max_jobs   = (uint32_t)c->x[1];
    uint32_t out_cnt_va = (uint32_t)c->x[2];
    uint32_t worker     = (uint32_t)c->x[3];

#if T10_PHASE_TIMERS
    // W22: main-thread share of FixedSizeJQ::run (main == Cpu* that runs ActorMgr::calc)
    const int      ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
    const uint64_t ph_t0   = ph_main ? wiiu_time_ns() : 0ull;
#endif

    m_st32(m, out_cnt_va, 0u);

    // Single cached TLS/core lookup (replaces 5 redundant GetTlsValue/GetCurrentCoreNumber calls).
    uint32_t core_id = t10_get_sead_core_id(c);

    uint32_t ran_count = 0u;
    uint32_t is_done   = 1u;
    uint32_t end_idx   = 0xffffffffu;
    uint32_t start_idx = 0u;

#ifndef GAME_HOT_HLE_STANDALONE
    is_done = t10_jq_claim_batch_wiiu(c, jq, max_jobs, core_id, worker,
                                      &start_idx, &end_idx, &ran_count);
#else
    if (max_jobs != 0u) {
        if (m_ld32(m, jq + 0xc0u) != 0u) {
            if (worker != 0u) {
                m_st32(m, worker + 0x108u, 3u);
            }
            uint32_t lock_va = jq + 0x1cu;
            t10_spinlock_acquire(c, lock_va);
            if (worker != 0u) {
                m_st32(m, worker + 0x108u, 4u);
            }
            uint32_t total = m_ld32(m, jq + 0xc0u);
            start_idx      = m_ld32(m, jq + 0xc4u);
            uint32_t rem   = total - start_idx;
            ran_count      = (rem > max_jobs) ? max_jobs : rem;
            uint32_t next  = ran_count + start_idx;
            m_st32(m, jq + 0xc4u, next);
            end_idx = next - 1u;
            t10_spinlock_release(c, lock_va);
            is_done = (next >= total) ? 1u : 0u;
        }
    }
#endif

    // Per-core ring counter increment modulo 9 (Wave J J1-E fast mod-9 with exact >=9 fallback)
    int64_t  cid64   = (int64_t)(int32_t)core_id;
    uint32_t cnt_cap = m_ld32(m, jq + 0x90u);
    uint32_t cnt_arr = m_ldp32(m, jq + 0x98u);
    int64_t  cnt_off = (cnt_cap > (uint32_t)cid64) ? (cid64 << 2) : 0LL;
    uint32_t cnt_va  = (uint32_t)((int64_t)cnt_arr + cnt_off);
    m_st32(m, cnt_va, t10_inc_mod9(m_ld32(m, cnt_va)));

    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 5u);
    }

    if ((int32_t)start_idx <= (int32_t)end_idx) {
        uint32_t job_cap = m_ld32(m, jq + 0xb0u);
        uint32_t job_arr = m_ldp32(m, jq + 0xb8u);
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t assist_needs_arena = 0u;
        if (__builtin_expect(core_id == 0u &&
                             (m_ld32(m, jq + 0x68u) | m_ld32(m, jq + 0x6cu)) == 0u &&
                             end_idx > start_idx &&
                             t10_jq_assist_batch_eligible(m, jq, start_idx, end_idx, &assist_needs_arena) &&
                             t10_jq_assist_run_main(c, job_cap, job_arr, start_idx, end_idx, assist_needs_arena), 0)) {
            /* handled via 3-core assist */
        } else
#endif
        {
            int64_t i   = (int64_t)(int32_t)start_idx;
            int64_t end = (int64_t)(int32_t)end_idx;
            do {
                int64_t  job_off = (job_cap > (uint32_t)i) ? (i << 3) : 0LL;
                uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
                uint64_t vtbl    = m_ld64(m, (uint32_t)job);
                uint64_t fn      = m_ld64(m, (uint32_t)vtbl + 0x10u);
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(!t10_jq_job_is_noop(m, fn, job), 1)) {
#else
                if (__builtin_expect(fn != ACNH_EMPTY_VIRTUAL_PC, 1)) {
#endif
                    c->x[0] = job;
                    t10_call_jq_job(c, fn, 0x029b672cull);
                }
                i++;
            } while (i <= end);
        }
    }

    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 6u);
        m_st32(m, worker + 0x108u, (is_done != 0u) ? 8u : 7u);
    }

    m_st32(m, out_cnt_va, ran_count);
    c->x[0] = (uint64_t)is_done;
#if T10_PHASE_TIMERS
    if (ph_main) {
        acnh_phase_acc(ACNH_PH_JQ, wiiu_time_ns() - ph_t0);
        g_acnh_phase_timers.jq_calls++;
    }
#endif
}

// ============================================================================
// 4. 0x029b7460: sead::Worker::proc_ (230 insns, 2.5-9.0% incl)
//    Merges both duplicated loops (<3 and >=3 core index), uses native spinlock
//    dequeue, direct FixedSizeJQ::run/getNumJobs fast-paths, and direct
//    nn::os::{Clear,Signal,Wait}LightEvent calls on Wii U.
// ============================================================================

static inline uint64_t worker_dequeue_jq(Cpu *c, uint32_t worker) {
    uint8_t *m = c->mem;
    uint32_t lock_va = worker + 0x130u;
    t10_spinlock_acquire(c, lock_va);

    uint32_t count = m_ld32(m, worker + 0x128u);
    uint64_t jq    = 0ull;
    if ((int32_t)count >= 1) {
        int32_t  head = (int32_t)m_ld32(m, worker + 0x124u);
        int32_t  cap  = (int32_t)m_ld32(m, worker + 0x120u);
        uint32_t buf  = m_ldp32(m, worker + 0x118u);
        int32_t  idx  = head - ((head < cap) ? 0 : cap);
        jq = m_ld64(m, (uint32_t)((int64_t)buf + ((int64_t)idx << 3)));
        int32_t next_head = head + 1;
        if (next_head >= cap) {
            next_head = 0;
        }
        m_st32(m, worker + 0x124u, (uint32_t)next_head);
        m_st32(m, worker + 0x128u, count - 1u);
    }

    t10_spinlock_release(c, lock_va);
    return jq;
}

static inline void sead_event_clear_native(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t10_call(c, 0x029a2820ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_clear_light_event(c);
#endif
}

static inline void sead_event_signal_native(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t10_call(c, 0x029a2810ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_signal_light_event(c);
#endif
}

static inline void sead_event_wait_native(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t10_call(c, 0x029a27d0ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_wait_light_event(c);
#endif
}

// Inlined 0x029b64d0 (sead::JobQueue::onWorkerFinish)
static inline void jq_on_worker_finish_native(Cpu *c, uint64_t jq, uint32_t core_idx, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    int64_t  idx64   = (core_idx < 3u) ? (int64_t)(int32_t)core_idx : 0LL;
    uint32_t slot_va = (uint32_t)((int64_t)(uint32_t)jq + 0x64LL + (idx64 << 2));
    m_st32(m, slot_va, 0u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    uint32_t mode = m_ld32(m, (uint32_t)jq + 0x18u);
    if (mode == 2u || mode == 1u) {
        uint64_t vtbl       = m_ld64(m, (uint32_t)jq);
        uint64_t fn_is_done = m_ld64(m, (uint32_t)vtbl + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn_is_done == 0x0104ad50ull &&
                             m_ld64(m, (uint32_t)vtbl + 0x10u) == 0x029b67c0ull, 1)) {
            uint32_t jq32     = (uint32_t)jq;
            uint32_t num_jobs = m_ld32(m, jq32 + 0xc0u);
            if (m_ld32(m, jq32 + 0x70u) == num_jobs) {
                return;
            }
            // Wave 25 + Wave W.6 (Win #4) + R6 Rank 3: Core-aware time-bounded read-only spin (zero lwarx, zero WAIT_ARBITER)
            // before sleeping on OS LightEvent: 50 us (3108 ticks) normal / 20 us (1243 ticks) when GX2 or AudRen
            // active (or on Core 0, exiting immediately if AcnhGx2Owner is replaying or has FIFO work pending).
            uint32_t raw_core = (core_idx == 0u) ? 1u : (uint32_t)wiiu_current_core();
            if (!(raw_core == 0u && (t10_gx2_replaying() | t10_gx2_fifo_pending()) != 0u)) {
                // 32-bit timebase (~62.156 MHz): 50 us=3108, 20 us=1243 ticks
                uint32_t spin_ticks = (raw_core == 0u ||
                                       t10_gx2_replaying() != 0u ||
                                       t10_audren_active() != 0u)
                                          ? 1243u : 3108u;
                uint32_t t0 = wiiu_tb32();
                for (uint32_t chunk = 0u; chunk < 256u; chunk++) {
                    for (uint32_t sp = 0u; sp < 512u; sp++) {
                        if (m_ld32(m, jq32 + 0x70u) == num_jobs) {
                            __atomic_thread_fence(__ATOMIC_ACQUIRE);
                            return;
                        }
                        if (m_ld32(m, jq32 + 0x28u + 0x20u) == 2u) {
                            __atomic_thread_fence(__ATOMIC_ACQUIRE);
                            if (m_ld8(m, jq32 + 0x28u + 0x24u) == 0u) {
                                return;
                            }
                            chunk = 256u;
                            break;
                        }
                        __asm__ __volatile__("" ::: "memory");
                    }
                    if (t10_gx2_replaying() != 0u || t10_audren_active() != 0u) {
                        spin_ticks = 1243u;
                    }
                    if (chunk >= 256u ||
                        (raw_core == 0u && (t10_gx2_replaying() | t10_gx2_fifo_pending()) != 0u) ||
                        (uint32_t)(wiiu_tb32() - t0) >= spin_ticks) {
                        break;
                    }
                }
            }
            sead_event_wait_native(c, jq + 0x28ull, ret_lr);
            return;
        }
#endif
        c->x[0] = jq;
        t10_call(c, fn_is_done, 0x029b6528ull);
        if ((c->x[0] & 1ull) == 0ull) {
            sead_event_wait_native(c, jq + 0x28ull, ret_lr);
        }
    }
}

ACNH_HOT void hle_game_029b7460(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t worker = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    int64_t         core_pre        = 0;
    T10WorkerLatch *w_slot          = NULL;
    uint32_t        w_claimed       = 0u;
    uint32_t        assist_seen_seq = 0u;
restart_proc:
    core_pre  = (int64_t)(int32_t)m_ld32(m, worker + 0x104u);
    w_slot    = NULL;
    w_claimed = 0u;
    if (core_pre != 0) {
        w_slot = t10_worker_latch_find(worker);
        if (w_slot != NULL && t10_host_load_acq32(&w_slot->managed) != 0u) {
            // Wave I Fix 3D: Claim SIGNALED(1) -> RUNNING(2) BEFORE touching JQs or mFinishEvent!
            // If Core 1 is mid-cancel (CANCELLING=3), wait out the brief ~200ns verification window.
            // If Core 1 already cancelled back to IDLE(0), skip proc_ completely (never touch w+0x158!).
            uint32_t cancel_spins = 0u;
            for (;;) {
                if (__builtin_expect(__atomic_load_n(&g_rt_unwind, __ATOMIC_ACQUIRE) != 0, 0)) {
                    return;
                }
                uint32_t ws = t10_host_load_acq32(&w_slot->wstate);
                if (ws == T10_WSTATE_SIGNALED) {
                    if (t10_host_cas32(&w_slot->wstate, T10_WSTATE_SIGNALED, T10_WSTATE_RUNNING) != 0u) {
                        w_claimed = 1u;
                        break;
                    }
                    continue;
                }
                if (ws == T10_WSTATE_CANCELLING) {
                    if (__builtin_expect((++cancel_spins & 63u) == 0u, 0)) {
#ifdef __WIIU__
                        wiiu_thread_yield();
#endif
                    } else {
                        __asm__ __volatile__("" ::: "memory");
                    }
                    continue;
                }
                // IDLE(0) (cancelled or leftover MQ msg): re-enter spin latch or return to sleep!
                goto try_spin_latch;
            }
        }
    }
#endif
    m_st32(m, worker + 0x148u, m_ld32(m, worker + 0x148u) + 1u);

#ifdef GAME_HOT_HLE_STANDALONE
    t10_call(c, 0x0320e420ull, 0x029b7494ull);
    uint64_t tick = c->x[0];
#else
    uint64_t tick = rt_ticks();
#endif
    m_st64(m, worker + 0x150u, tick);
    m_st32(m, worker + 0x108u, 2u);

    uint64_t jq        = worker_dequeue_jq(c, worker);
    int64_t  core_init = (int64_t)(int32_t)m_ld32(m, worker + 0x104u);

    if (jq != 0ull) {
        // Reserve 16-byte aligned guest stack slot for &out_count passed to JobQueue::run.
        c->sp -= 16ull;
        uint32_t out_cnt_va = (uint32_t)c->sp + 8u;
        bool     core_in_range = ((uint32_t)core_init < 3u);

        do {
            uint32_t jq32 = (uint32_t)jq;
            m_st64(m, worker + 0x138u, jq);
            m_st64(m, worker + 0x140u, m_ld64(m, jq32 + 0x78u));

            uint32_t batch = core_in_range
                ? m_ld32(m, (uint32_t)((int64_t)jq32 + 0x58LL + (core_init << 2)))
                : m_ld32(m, jq32 + 0x58u);

            uint64_t event_va = jq + 0x28ull;
#ifndef GAME_HOT_HLE_STANDALONE
            // ClearLightEvent only transitions state 2 -> 0; skip lwarx/stwcx. when already cleared.
            if (__builtin_expect(m_ld32(m, (uint32_t)event_va + 0x20u) == 2u, 0)) {
                sead_event_clear_native(c, event_va, core_in_range ? 0x029b7564ull : 0x029b76acull);
            }
#else
            sead_event_clear_native(c, event_va, core_in_range ? 0x029b7564ull : 0x029b76acull);
#endif

            uint32_t total_ran = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
            uint64_t vtbl0   = m_ld64(m, jq32);
            uint64_t fn_run0 = m_ld64(m, (uint32_t)vtbl0 + 0x08u);
            if (__builtin_expect(fn_run0 == 0x029b6550ull, 1)) {
                // Wave 23 hoisted FixedSizeJQ::run drain loop:
                // Resolves TLS core_id, ring counter VA, and phase timer ONCE per JQ instead of
                // repeating them on every single 1-job batch claim!
#if T10_PHASE_TIMERS
                const int      ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
                const uint64_t ph_t0   = ph_main ? wiiu_time_ns() : 0ull;
                uint32_t       batches = 0u;
#endif
                uint32_t core_id = t10_get_sead_core_id(c);
                int64_t  cid64   = (int64_t)(int32_t)core_id;
                uint32_t cnt_cap = m_ld32(m, jq32 + 0x90u);
                uint32_t cnt_arr = m_ldp32(m, jq32 + 0x98u);
                int64_t  cnt_off = (cnt_cap > (uint32_t)cid64) ? (cid64 << 2) : 0LL;
                uint32_t cnt_va  = (uint32_t)((int64_t)cnt_arr + cnt_off);
                uint32_t job_cap  = m_ld32(m, jq32 + 0xb0u);
                uint32_t job_arr  = m_ldp32(m, jq32 + 0xb8u);
                // Wave W.8.2: Hoist jq_kind (4-pointer job0 chase) & raw_core (OSGetCoreId) ONCE per JQ drain!
                uint32_t jq_kind  = T10_JQ_KIND_NORMAL;
                if (m_ld32(m, jq32 + 0xc0u) != 0u &&
                    !(core_id == 0u && (m_ld32(m, jq32 + 0x68u) | m_ld32(m, jq32 + 0x6cu)) == 0u)) {
                    jq_kind = t10_jq_classify_kind(m, job_cap, job_arr);
                }
                uint32_t raw_core = (core_id != 0u) ? (uint32_t)wiiu_current_core() : 1u;
                uint32_t is_done;
                do {
                    uint32_t start_idx = 0u, end_idx = 0xffffffffu, ran_count = 0u;
                    is_done = t10_jq_claim_batch_wiiu_hoisted(c, jq32, batch, core_id, worker,
                                                              jq_kind, raw_core,
                                                              &start_idx, &end_idx, &ran_count);
                    m_st32(m, cnt_va, t10_inc_mod9(m_ld32(m, cnt_va)));

                    m_st32(m, worker + 0x108u, 5u);
                    if ((int32_t)start_idx <= (int32_t)end_idx) {
                        uint32_t assist_needs_arena = 0u;
                        if (__builtin_expect(core_id == 0u &&
                                             (m_ld32(m, jq32 + 0x68u) | m_ld32(m, jq32 + 0x6cu)) == 0u &&
                                             end_idx > start_idx &&
                                             t10_jq_assist_batch_eligible(m, jq32, start_idx, end_idx, &assist_needs_arena) &&
                                             t10_jq_assist_run_main(c, job_cap, job_arr, start_idx, end_idx, assist_needs_arena), 0)) {
                            /* handled via 3-core assist */
                        } else {
                            int64_t i   = (int64_t)(int32_t)start_idx;
                            int64_t end = (int64_t)(int32_t)end_idx;
                            do {
                                int64_t  job_off = (job_cap > (uint32_t)i) ? (i << 3) : 0LL;
                                uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
                                uint64_t jvtbl   = m_ld64(m, (uint32_t)job);
                                uint64_t jfn     = m_ld64(m, (uint32_t)jvtbl + 0x10u);
                                if (__builtin_expect(!t10_jq_job_is_noop(m, jfn, job), 1)) {
                                    c->x[0] = job;
                                    t10_call_jq_job(c, jfn, 0x029b672cull);
                                }
                                i++;
                            } while (i <= end);
                        }
                    }
                    m_st32(m, worker + 0x108u, 6u);
                    m_st32(m, worker + 0x108u, (is_done != 0u) ? 8u : 7u);
                    total_ran += ran_count;
#if T10_PHASE_TIMERS
                    batches++;
#endif
                } while (is_done == 0u);
#if T10_PHASE_TIMERS
                if (ph_main) {
                    acnh_phase_acc(ACNH_PH_JQ, wiiu_time_ns() - ph_t0);
                    g_acnh_phase_timers.jq_calls += batches;
                }
#endif
            } else
#endif
            {
                uint32_t done_bit = 0u;
                do {
                    m_st32(m, out_cnt_va, 0u);
                    uint64_t vtbl   = m_ld64(m, jq32);
                    uint64_t fn_run = m_ld64(m, (uint32_t)vtbl + 0x08u);
                    c->x[0] = jq;
                    c->x[1] = (uint64_t)batch;
                    c->x[2] = (uint32_t)out_cnt_va;
                    c->x[3] = (uint64_t)worker;
                    t10_call(c, fn_run, core_in_range ? 0x029b7598ull : 0x029b76e0ull);
                    done_bit   = (uint32_t)c->x[0] & 1u;
                    total_ran += m_ld32(m, out_cnt_va);
                } while (done_bit == 0u);
            }

            uint32_t new_done = t10_atomic_fetch_add32(c, jq32 + 0x70u, total_ran) + total_ran;

            uint64_t vtbl2      = m_ld64(m, jq32);
            uint64_t fn_get_num = m_ld64(m, (uint32_t)vtbl2 + 0x10u);
            uint32_t num_jobs;
            if (__builtin_expect(fn_get_num == 0x029b67c0ull, 1)) {
                // 0x029b67c0 (FixedSizeJQ::getNumJobs): ldr w0, [x0, #192]; ret
                num_jobs = m_ld32(m, jq32 + 0xc0u);
            } else {
                c->x[0] = jq;
                t10_call(c, fn_get_num, core_in_range ? 0x029b75d4ull : 0x029b771cull);
                num_jobs = (uint32_t)c->x[0];
            }

            if (new_done >= num_jobs) {
                sead_event_signal_native(c, event_va, core_in_range ? 0x029b75e4ull : 0x029b772cull);
            }

            m_st32(m, worker + 0x108u, 9u);
            uint32_t cur_core = m_ld32(m, worker + 0x104u);
            jq_on_worker_finish_native(c, jq, cur_core, core_in_range ? 0x029b75f8ull : 0x029b773cull);
            m_st32(m, worker + 0x108u, 10u);
            m_st32(m, worker + 0x108u, 2u);

            jq = worker_dequeue_jq(c, worker);
        } while (jq != 0ull);

        c->sp += 16ull;
    }

    m_st64(m, worker + 0x138u, 0ull);
    m_st64(m, worker + 0x140u, 0ull);
    m_st32(m, worker + 0x108u, 0u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave I Fix 3D: Release wstate -> IDLE(0) BEFORE signaling w+0x158 so WorkerMgr::sync
    // returning guarantees wstate == IDLE before the next WorkerMgr::run!
    if (w_claimed != 0u && w_slot != NULL) {
        t10_host_store_rel32(&w_slot->wstate, T10_WSTATE_IDLE);
    }
#endif
    sead_event_signal_native(c, (uint64_t)worker + 0x158ull, 0x029b77d4ull);

#ifndef GAME_HOT_HLE_STANDALONE
try_spin_latch:
    // Wave 25 / Wave L (L1) / Wave Q3: Spin-first + host-condvar wakeup latch + 3-core JQ Assist!
    // Immediately late-joins any open single-core FixedSizeJQ::run assist wave on Core 2 / idle Core 0
    // (e.g. Stage 11 0x02af3540 when Core 2 just finished Middle!) before arming the spin latch!
    if (core_pre != 0) {
        uint32_t wvt = m_ldp32(m, worker);
        if (wvt != 0u &&
            m_ld64(m, wvt + 0x88u) == 0x029b7330ull &&
            m_ld64(m, wvt + 0x98u) == 0x029b7460ull &&
            m_ld32(m, worker + 0x5cu) == 0u &&
            (uint32_t)(m_ld32(m, worker + 0xccu) - 3u) >= 2u) {
            uint32_t raw_core = (uint32_t)wiiu_current_core();
            if (__builtin_expect((t10_host_load_rlx32(&s_t10_jq_assist.gate) & T10_JQ_ASSIST_OPEN) != 0u, 0)) {
                t10_jq_assist_worker_run(c, worker, raw_core, &assist_seen_seq);
            }
            T10WorkerLatch *slot = (w_slot != NULL) ? w_slot : t10_worker_latch_get(worker);
            if (slot != NULL && t10_host_cas32(&slot->state, T10_LATCH_IDLE, T10_LATCH_ARMED) != 0u) {
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                // Wave Q3: 120 us Core 0 when GX2 idle (7460 ticks; aborts immediately on GX2!), 250 us Core 2 (15539 ticks)
                uint32_t spin_ticks = (raw_core == 0u) ? 7460u : 15539u;
                uint32_t st         = T10_LATCH_ARMED;
                if (!(raw_core == 0u && (t10_gx2_replaying() != 0u || t10_gx2_fifo_pending() != 0u))) {
                    uint32_t t_spin0 = wiiu_tb32();
                    for (uint32_t chunk = 0u; chunk < 512u; chunk++) {
                        for (uint32_t sp = 0u; sp < 512u; sp++) {
                            st = t10_host_load_rlx32(&slot->state);
                            if (__builtin_expect(st != T10_LATCH_ARMED, 0)) {
                                chunk = 512u;
                                break;
                            }
                            if (__builtin_expect(m_ld32(m, worker + 0x5cu) != 0u, 0)) {
                                chunk = 512u;
                                break;
                            }
                            __asm__ __volatile__("" ::: "memory");
                        }
                        if (chunk >= 512u) {
                            break;
                        }
                        if ((raw_core == 0u && (t10_gx2_replaying() != 0u || t10_gx2_fifo_pending() != 0u)) ||
                            (uint32_t)(wiiu_tb32() - t_spin0) >= spin_ticks) {
                            break;
                        }
                    }
                }
                st = t10_host_load_acq32(&slot->state);
                if (st == T10_LATCH_CLAIMED) {
                    t10_host_store_rel32(&slot->state, T10_LATCH_IDLE);
                    goto restart_proc;
                }
                if (st == T10_LATCH_ASSIST) {
                    t10_host_store_rel32(&slot->state, T10_LATCH_IDLE);
                    t10_jq_assist_worker_run(c, worker, raw_core, &assist_seen_seq);
                    goto try_spin_latch;
                }
                if (st == T10_LATCH_MQ_WAKE || m_ld32(m, worker + 0x5cu) != 0u ||
                    (uint32_t)(m_ld32(m, worker + 0xccu) - 3u) < 2u) {
                    if (t10_host_cas32(&slot->state, T10_LATCH_ARMED, T10_LATCH_IDLE) != 0u) {
                        return;
                    }
                    st = t10_host_load_acq32(&slot->state);
                    t10_host_store_rel32(&slot->state, T10_LATCH_IDLE);
                    if (st == T10_LATCH_CLAIMED) {
                        goto restart_proc;
                    }
                    if (st == T10_LATCH_ASSIST) {
                        t10_jq_assist_worker_run(c, worker, raw_core, &assist_seen_seq);
                        goto try_spin_latch;
                    }
                    return;
                }
                // Sleep on per-slot host condvar (SLEEPING_ON_LATCH=3; ZERO guest w->mq.csQueue / g_klock!)
                t10_wlatch_ensure_cv(slot);
                wiiu_mutex_lock(slot->mtx);
                if (t10_host_cas32(&slot->state, T10_LATCH_ARMED, T10_LATCH_SLEEPING) != 0u) {
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    KThread *kt = kernel_current_thread();
                    while (t10_host_load_acq32(&slot->state) == T10_LATCH_SLEEPING) {
                        if (__builtin_expect(__atomic_load_n(&g_rt_unwind, __ATOMIC_ACQUIRE) != 0, 0) ||
                            m_ld32(m, worker + 0x5cu) != 0u ||
                            (uint32_t)(m_ld32(m, worker + 0xccu) - 3u) < 2u) {
                            t10_host_store_rel32(&slot->state, T10_LATCH_IDLE);
                            wiiu_mutex_unlock(slot->mtx);
                            return;
                        }
                        if (kt) kt->wait_kind = WAIT_CONDVAR;
                        (void)wiiu_cond_timedwait_ns(slot->cv, slot->mtx, 50000000ull);
                        if (kt) kt->wait_kind = WAIT_NONE;
                    }
                }
                st = t10_host_load_acq32(&slot->state);
                t10_host_store_rel32(&slot->state, T10_LATCH_IDLE);
                wiiu_mutex_unlock(slot->mtx);
                if (st == T10_LATCH_CLAIMED) {
                    goto restart_proc;
                }
                if (st == T10_LATCH_ASSIST) {
                    t10_jq_assist_worker_run(c, worker, raw_core, &assist_seen_seq);
                    goto try_spin_latch;
                }
                return;
            }
        }
    }
#endif
}

// ============================================================================
// 5. 0x02c94820: sead::Delegate::invoke (12 insns, Wave M OTH-2)
//    Direct and virtual pointer-to-member delegate invoke (0-arg, preserves x[1..7]).
// 6. 0x0297a220: sead::MethodTreeNode::callRec (22 insns, 25.7% incl)
// 7. 0x0297a1d0: sead::MethodTreeNode::call (17 insns)
//    Native PPC recursion, direct hle_sead_cs_lock/unlock, inlined 0x02c94820 + direct
//    0x02a28bd0 / 0x02c805d0 dispatch, skips 0x010019c0 no-ops.
// ============================================================================

void hle_game_02c94820(Cpu *c);
ACNH_HOT void hle_game_02c94820(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t dlg = (uint32_t)c->x[0];
    uint64_t obj = m_ld64(m, dlg + 0x08u);
    if (__builtin_expect(obj == 0ull, 0)) {
        return;
    }
    uint64_t mptr    = m_ld64(m, dlg + 0x10u);
    uint64_t madj    = m_ld64(m, dlg + 0x18u);
    uint64_t is_virt = madj & 1ull;
    if (__builtin_expect((is_virt | mptr) == 0ull, 0)) {
        return;
    }
    uint64_t tp  = obj + (uint64_t)((int64_t)madj >> 1);
    uint64_t tgt = is_virt
        ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)tp) + mptr))
        : mptr;
    c->x[0] = tp;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(tgt == ACNH_EMPTY_VIRTUAL_PC, 0)) {
        return;
    }
    if (tgt == 0x02a28bd0ull) {
        hle_game_02a28bd0(c);
        return;
    }
    if (tgt == 0x02c805d0ull) {
        hle_game_02c805d0(c);
        return;
    }
#endif
    t10_tail_call(c, tgt);
}

static void ACNH_HOT method_tree_call_rec_native(Cpu *c, uint64_t node) {
    uint8_t *m = c->mem;
    if ((m_ld8(m, (uint32_t)node + 0x84u) & 1u) == 0u) {
        uint64_t dlg_va = node + 0x58ull;
        uint64_t vtbl   = m_ld64(m, (uint32_t)dlg_va);
        uint64_t fn     = m_ld64(m, (uint32_t)vtbl);
        if (__builtin_expect(fn != ACNH_EMPTY_VIRTUAL_PC, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave M (OTH-2): Fast-inline sead::Delegate::invoke (0x02c94820) and direct C
            // dispatch for 0x02a28bd0 (agl::lyr::Renderer::draw) & 0x02c805d0 (EUI draw).
            if (fn == 0x02c94820ull) {
                uint64_t obj = m_ld64(m, (uint32_t)dlg_va + 0x08u);
                if (__builtin_expect(obj != 0ull, 1)) {
                    uint64_t mptr = m_ld64(m, (uint32_t)dlg_va + 0x10u);
                    uint64_t madj = m_ld64(m, (uint32_t)dlg_va + 0x18u);
                    uint64_t is_v = madj & 1ull;
                    if (__builtin_expect((is_v | mptr) != 0ull, 1)) {
                        uint64_t tp  = obj + (uint64_t)((int64_t)madj >> 1);
                        uint64_t tgt = is_v
                            ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)tp) + mptr))
                            : mptr;
                        if (__builtin_expect(tgt != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                            c->x[0] = tp;
                            if (tgt == 0x02a28bd0ull) {
                                uint64_t slr = c->x[30];
                                c->x[30] = 0x0297a248ull;
                                hle_game_02a28bd0(c);
                                c->x[30] = slr;
                            } else if (tgt == 0x02c805d0ull) {
                                uint64_t slr = c->x[30];
                                c->x[30] = 0x0297a248ull;
                                hle_game_02c805d0(c);
                                c->x[30] = slr;
                            } else {
                                t10_call(c, tgt, 0x0297a248ull);
                            }
                        }
                    }
                }
            } else if (fn == 0x02a28bd0ull) {
                uint64_t slr = c->x[30];
                c->x[0]  = dlg_va;
                c->x[30] = 0x0297a248ull;
                hle_game_02a28bd0(c);
                c->x[30] = slr;
            } else if (fn == 0x02c805d0ull) {
                uint64_t slr = c->x[30];
                c->x[0]  = dlg_va;
                c->x[30] = 0x0297a248ull;
                hle_game_02c805d0(c);
                c->x[30] = slr;
            } else
#endif
            {
                c->x[0] = dlg_va;
                t10_call(c, fn, 0x0297a248ull);
            }
        }
    }

    uint64_t child_node = m_ld64(m, (uint32_t)node + 0x28u);
    if (child_node == 0ull) {
        return;
    }
    if ((m_ld8(m, (uint32_t)node + 0x84u) & 2u) != 0u) {
        return;
    }

    do {
        uint64_t child = m_ld64(m, (uint32_t)child_node + 0x20u);
        method_tree_call_rec_native(c, child);
        uint64_t child_after = m_ld64(m, (uint32_t)child_node + 0x20u);
        child_node = m_ld64(m, (uint32_t)child_after + 0x30u);
    } while (child_node != 0ull);
}

ACNH_HOT void hle_game_0297a220(Cpu *c) {
    method_tree_call_rec_native(c, c->x[0]);
}

ACNH_HOT void hle_game_0297a1d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t node = c->x[0];
    uint64_t cs   = m_ld64(m, (uint32_t)node + 0x78u);
    if (cs != 0ull) {
        c->x[0] = cs;
#ifdef GAME_HOT_HLE_STANDALONE
        t10_call(c, 0x029a25a0ull, 0x0297a1ecull);
#else
        hle_sead_cs_lock(c);
#endif
    }

    method_tree_call_rec_native(c, node);

    uint64_t cs_post = m_ld64(m, (uint32_t)node + 0x78u);
    if (cs_post != 0ull) {
        c->x[0] = cs_post;
#ifdef GAME_HOT_HLE_STANDALONE
        t10_tail_call(c, 0x029a25c0ull);
#else
        hle_sead_cs_unlock(c);
#endif
    }
}

// ============================================================================
// 7. 0x02a26100: agl::lyr::RenderStep::execute (60 insns, 14.9% incl)
//    Native C loop over draw methods + layer pre/post hooks (vtable[+0x50..+0x68]),
//    skipping 0x010019c0 empty virtuals in 1 branch.
// ============================================================================

ACNH_HOT void hle_game_02a26100(Cpu *c) {
    uint8_t *m           = c->mem;
    uint64_t self        = c->x[0];
    uint64_t render_info = c->x[1];

    int64_t  ctx_idx  = (int64_t)(int32_t)m_ld32(m, (uint32_t)render_info);
    uint64_t buf_arr  = m_ld64(m, (uint32_t)self + 0xb8u);
    uint32_t buf_cap  = m_ld32(m, (uint32_t)self + 0xb0u);
    uint64_t step_buf = (buf_cap > (uint32_t)ctx_idx)
        ? (buf_arr + (uint64_t)(ctx_idx * 0x820LL))
        : buf_arr;

    if ((m_ld8(m, (uint32_t)step_buf + 0x818u) & 1u) == 0u) {
        return;
    }

    uint64_t fn_pre = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)self) + 0x50u);
    if (__builtin_expect(fn_pre != ACNH_EMPTY_VIRTUAL_PC, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q4 (J4): Inline 0x02ab4090 (Layer3D::preStep — 14 insns), fast-pathing pure-leaf
        // vfn[+0x78] targets (0x0175ced0, 0x0247ab70, empty ret) + clearing draw_ctx+0x101!
        if (__builtin_expect(fn_pre == 0x02ab4090ull, 1)) {
            uint32_t ri32 = (uint32_t)render_info;
            uint32_t dctx = m_ldp32(m, ri32 + 0x50u);
            uint32_t step = m_ld32(m, ri32);
            uint32_t lvt  = m_ldp32(m, (uint32_t)self);
            uint64_t vfn  = t10_va_valid(lvt, 0x80u) ? m_ld64(m, lvt + 0x78u) : 0ull;
            if (__builtin_expect(vfn != 0ull &&
                                 vfn != ACNH_EMPTY_VIRTUAL_PC &&
                                 vfn != 0x0175ced0ull &&
                                 vfn != 0x0247ab70ull &&
                                 !t10_is_noop_ret_pc(vfn), 0)) {
                c->x[0] = self;
                c->x[1] = (uint64_t)step;
                t10_call(c, vfn, 0x02ab40b4ull);
            }
            if (__builtin_expect(dctx != 0u, 1)) {
                m_st8(m, dctx + 0x101u, 0u);
            }
        } else
#endif
        {
            c->x[0] = self;
            c->x[1] = render_info;
            t10_call(c, fn_pre, 0x02a26160ull);
        }
    }

    int64_t count = (int64_t)(int32_t)m_ld32(m, (uint32_t)step_buf + 0x08u);
    if ((uint32_t)count != 0u) {
        uint64_t ptr   = m_ld64(m, (uint32_t)step_buf + 0x10u);
        uint64_t bytes = (uint64_t)count << 3;
        // Wave W.8.2: Hoist immutable self vtable + fn_pre_m (+0x58) + fn_post_m (+0x60) out of loop!
        uint32_t self_vtbl = m_ldp32(m, (uint32_t)self);
        uint64_t fn_pre_m  = m_ld64(m, self_vtbl + 0x58u);
        uint64_t fn_post_m = m_ld64(m, self_vtbl + 0x60u);
#ifndef GAME_HOT_HLE_STANDALONE
        const int call_pre_m  = (fn_pre_m  != ACNH_EMPTY_VIRTUAL_PC && fn_pre_m  != 0x02ab40d0ull);
        const int call_post_m = (fn_post_m != ACNH_EMPTY_VIRTUAL_PC && fn_post_m != 0x02ab40e0ull);
#else
        const int call_pre_m  = (fn_pre_m  != ACNH_EMPTY_VIRTUAL_PC);
        const int call_post_m = (fn_post_m != ACNH_EMPTY_VIRTUAL_PC);
#endif
        do {
            uint64_t draw_method = m_ld64(m, (uint32_t)ptr);

            if (__builtin_expect(call_pre_m, 0)) {
                c->x[0] = self;
                c->x[1] = render_info;
                c->x[2] = draw_method;
                t10_call(c, fn_pre_m, 0x02a2618cull);
            }

            if ((m_ld8(m, (uint32_t)draw_method + 0x38u) & 1u) != 0u) {
                uint64_t dlg_va = draw_method + 0x3cull;
                uint64_t vtbl   = m_ld64(m, (uint32_t)dlg_va);
                uint64_t fn_dlg = m_ld64(m, (uint32_t)vtbl);
                if (__builtin_expect(fn_dlg != ACNH_EMPTY_VIRTUAL_PC &&
                                     fn_dlg != 0x02c78c20ull, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
                    // Wave L + Wave Q5 (B2/B4) + Wave W.8.2: Unwrap Layer3D Delegate1::invoke (0x02ab4f80),
                    // direct-call top DrawMethod HLEs BEFORE t10_is_noop_ret_pc() binary search!
                    if (fn_dlg == 0x02ab4f80ull) {
                        uint64_t obj = m_ld64(m, (uint32_t)dlg_va + 0x08u);
                        if (obj != 0ull) {
                            uint64_t mptr = m_ld64(m, (uint32_t)dlg_va + 0x10u);
                            uint64_t madj = m_ld64(m, (uint32_t)dlg_va + 0x18u);
                            uint64_t is_v = madj & 1ull;
                            if ((is_v | mptr) != 0ull) {
                                uint64_t tp  = obj + (uint64_t)((int64_t)madj >> 1);
                                uint64_t tgt = is_v
                                    ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)tp) + mptr))
                                    : mptr;
                                if (tgt == 0x02ab4980ull) {
                                    // Wave Q3: Short-circuit proven pure-ret no-op steps of real ACNH Layer3D::draw_!
                                    uint32_t tp32 = (uint32_t)tp;
                                    uint32_t lvt  = m_ldp32(m, tp32);
                                    int skip_4980 = 0;
                                    if (lvt == 0x041ae918u || lvt == 0x040815e8u || lvt == 0x041c39d0u) {
                                        uint32_t ri32 = (uint32_t)render_info;
                                        uint32_t step = m_ld32(m, ri32);
                                        if (((m_ld8(m, tp32 + 0xaa4u) & 0x10u) != 0u &&
                                             m_ld32(m, tp32 + 0x230u) != 0u) ||
                                            m_ld32(m, ri32 + 4u) != 0u ||
                                            m_ld64(m, tp32 + 0xce0u) == 0ull) {
                                            skip_4980 = 1;
                                        } else if ((m_ld8(m, tp32 + 0xd49u) & 8u) != 0u) {
                                            skip_4980 = (step != 2u) ? 1 : 0;
                                        } else if (step > 9u || (((0x2b7u >> step) & 1u) == 0u)) {
                                            skip_4980 = 1;
                                        }
                                    }
                                    if (!skip_4980) {
                                        uint64_t slr = c->x[30];
                                        c->x[0]  = tp;
                                        c->x[1]  = render_info;
                                        c->x[30] = 0x02a261a8ull;
                                        hle_game_02ab4980(c);
                                        c->x[30] = slr;
                                    }
                                } else if (!t10_try_direct_render_dm_hle(c, tp, render_info, tgt, 0x02a261a8ull) &&
                                           __builtin_expect(!t10_is_noop_ret_pc(tgt), 1)) {
                                    c->x[0] = tp;
                                    c->x[1] = render_info;
                                    t10_call(c, tgt, 0x02a261a8ull);
                                }
                            }
                        }
                    } else if (fn_dlg == 0x02ab4980ull) {
                        uint64_t slr = c->x[30];
                        c->x[0]  = dlg_va;
                        c->x[1]  = render_info;
                        c->x[30] = 0x02a261a8ull;
                        hle_game_02ab4980(c);
                        c->x[30] = slr;
                    } else if (!t10_try_direct_render_dm_hle(c, dlg_va, render_info, fn_dlg, 0x02a261a8ull) &&
                               __builtin_expect(!t10_is_noop_ret_pc(fn_dlg), 1)) {
                        c->x[0] = dlg_va;
                        c->x[1] = render_info;
                        t10_call(c, fn_dlg, 0x02a261a8ull);
                    }
#else
                    {
                        c->x[0] = dlg_va;
                        c->x[1] = render_info;
                        t10_call(c, fn_dlg, 0x02a261a8ull);
                    }
#endif
                }
            }

            if (__builtin_expect(call_post_m, 0)) {
                c->x[0] = self;
                c->x[1] = render_info;
                c->x[2] = draw_method;
                t10_call(c, fn_post_m, 0x02a261c0ull);
            }

            ptr   += 8ull;
            bytes -= 8ull;
        } while (bytes != 0ull);
    }

    uint64_t fn_post = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)self) + 0x68u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn_post != ACNH_EMPTY_VIRTUAL_PC && fn_post != 0x02ab40f0ull, 0))
#else
    if (__builtin_expect(fn_post != ACNH_EMPTY_VIRTUAL_PC, 1))
#endif
    {
        c->x[0] = self;
        c->x[1] = render_info;
        t10_tail_call(c, fn_post);
    }
}

// ============================================================================
// 8. 0x02f06900: lp::Utl::StateMachine::execute (63 insns, 0.6-1.4% self, 93 sites)
//    Native C state machine step with -1 -> next_state enter+exec transition.
// ============================================================================

ACNH_HOT void hle_game_02f06900(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t sm  = (uint32_t)c->x[0];
    uint32_t cur = m_ld32(m, sm + 0x08u);

    if (cur == 0xffffffffu) {
        if (m_ld8(m, sm + 0x20u) == 0u) {
            m_st8(m, sm + 0x21u, 0u);
            m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
            return;
        }

        uint32_t old_step = m_ld32(m, sm + 0x0cu);
        uint32_t next     = m_ld32(m, sm + 0x18u);
        m_st32(m, sm + 0x14u, old_step);
        m_st32(m, sm + 0x0cu, 0u);
        m_st32(m, sm + 0x10u, 0xffffffffu);
        m_st32(m, sm + 0x08u, next);
        m_st8(m, sm + 0x21u, 1u);

        if (next == 0xffffffffu) {
            m_st8(m, sm + 0x21u, 0u);
            m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
            return;
        }

        uint64_t arr = m_ld64(m, sm + 0x30u);
        uint32_t cap = m_ld32(m, sm + 0x28u);
        uint64_t obj = (cap > next)
            ? (arr + ((uint64_t)(int64_t)(int32_t)next << 6))
            : arr;
        uint64_t vtbl = (obj != 0ull) ? m_ld64(m, (uint32_t)obj) : 0ull;

        if (obj != 0ull && vtbl != 0ull) {
            uint64_t fn_enter = m_ld64(m, (uint32_t)vtbl);
            if (__builtin_expect(fn_enter != ACNH_EMPTY_VIRTUAL_PC &&
                                 fn_enter != 0x02c78c20ull, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(fn_enter == 0x01050110ull, 0)) {
                    c->x[0] = obj + 0x24ull;
                } else if (!t10_try_direct_sm_hle(c, obj, fn_enter, 0x02f069c8ull) &&
                           __builtin_expect(!t10_is_noop_ret_pc(fn_enter), 1)) {
                    c->x[0] = obj;
                    t10_call(c, fn_enter, 0x02f069c8ull);
                }
#else
                c->x[0] = obj;
                t10_call(c, fn_enter, 0x02f069c8ull);
#endif
            }
            m_st8(m, sm + 0x21u, 0u);
            cur = m_ld32(m, sm + 0x08u);
            if (cur == 0xffffffffu) {
                m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
                return;
            }
        } else {
            // L_02f0691c: clears +0x21 and falls through to L_02f06924 with cur = next
            m_st8(m, sm + 0x21u, 0u);
            cur = next;
        }
    } else {
        m_st8(m, sm + 0x21u, 0u);
    }

    // L_02f06924: execute current state's vtable[+0x08]
    uint64_t arr  = m_ld64(m, sm + 0x30u);
    uint32_t cap  = m_ld32(m, sm + 0x28u);
    uint64_t obj  = (cap > cur)
        ? (arr + ((uint64_t)(int64_t)(int32_t)cur << 6))
        : arr;
    uint64_t vtbl = (obj != 0ull) ? m_ld64(m, (uint32_t)obj) : 0ull;

    if (obj != 0ull && vtbl != 0ull) {
        uint64_t fn_exec = m_ld64(m, (uint32_t)vtbl + 0x08u);
        if (__builtin_expect(fn_exec != ACNH_EMPTY_VIRTUAL_PC &&
                             fn_exec != 0x02c78c20ull, 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(fn_exec == 0x01050110ull, 0)) {
                c->x[0] = obj + 0x24ull;
            } else if (!t10_try_direct_sm_hle(c, obj, fn_exec, 0x02f06954ull) &&
                       __builtin_expect(!t10_is_noop_ret_pc(fn_exec), 1)) {
                c->x[0] = obj;
                t10_call(c, fn_exec, 0x02f06954ull);
            }
#else
            c->x[0] = obj;
            t10_call(c, fn_exec, 0x02f06954ull);
#endif
        }
        if (m_ld8(m, sm + 0x21u) != 0u) {
            return;
        }
    }

    m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
}

// ============================================================================
// 9. 0x029a3970: sead::Thread::run_ (31 insns, Wave J Fix P1.4c)
//    Binds thread TLS RNG slot (0x042d2b68 -> self+0xd4), loops on
//    sead::MessageQueue::pop (0x029a2900 -> direct hle_sead_mq_pop), and
//    fast-dispatches sead::Worker::calc_ (0x029b7330) -> hle_game_029b7460!
// ============================================================================

ACNH_HOT void hle_game_029a3970(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t s19 = (uint32_t)x19;
    uint32_t s20 = s19 + 0x30u;

    uint32_t tls_slot = m_ld32(m, m_ldp32(m, 0x042d2b68u));
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)tls_slot;
    c->x[1] = x19 + 0xd4ull;
    t10_call(c, 0x0320efe0ull, 0x029a3994ull);
#else
    {
        uint32_t tp = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        m_st64(m, tp + 0x80u + (tls_slot << 3), x19 + 0xd4ull);
    }
#endif

    // First sead::MessageQueue::pop(self + 0x30, self->mBlockType)
    c->x[0] = (uint64_t)s20;
    c->x[1] = (uint64_t)m_ld32(m, s19 + 0xb8u);
#ifdef GAME_HOT_HLE_STANDALONE
    t10_call(c, 0x029a2900ull, 0x029a39a4ull);
#else
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x029a39a4ull;
        hle_sead_mq_pop(c);
        c->x[30] = saved_lr;
    }
#endif
    uint64_t msg = c->x[0];
    if (msg == m_ld64(m, s19 + 0xc0u)) {
        return;
    }

    for (;;) {
        uint64_t vtbl = m_ld64(m, s19);
        uint64_t vfn  = m_ld64(m, (uint32_t)vtbl + 0x88u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(vfn == 0x029b7330ull, 1)) {
            // Inlined 0x029b7330 (sead::Worker::calc_): if (msg == 1) tailcall vtable[+0x98]
            if (__builtin_expect(msg == 1ull, 1)) {
                uint64_t pfn = m_ld64(m, (uint32_t)vtbl + 0x98u);
                c->x[0] = x19;
                c->x[1] = pfn;
                if (__builtin_expect(pfn == 0x029b7460ull, 1)) {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x029a39c4ull;
                    hle_game_029b7460(c);
                    c->x[30] = saved_lr;
                } else {
                    t10_call(c, pfn, 0x029a39c4ull);
                }
            }
        } else
#endif
        {
            c->x[0] = x19;
            c->x[1] = msg;
            t10_call(c, vfn, 0x029a39c4ull);
        }

        c->x[0] = (uint64_t)s20;
        c->x[1] = (uint64_t)m_ld32(m, s19 + 0xb8u);
#ifdef GAME_HOT_HLE_STANDALONE
        t10_call(c, 0x029a2900ull, 0x029a39d0ull);
#else
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x029a39d0ull;
            hle_sead_mq_pop(c);
            c->x[30] = saved_lr;
        }
#endif
        msg = c->x[0];
        c->x[1] = msg;
        if (msg == m_ld64(m, s19 + 0xc0u)) {
            return;
        }
    }
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t10_table[] = {
    { 0x01028cb0u, hle_game_01028cb0, "game_01028cb0_Actor_executePhase" },
    { 0x01032970u, hle_game_01032970, "game_01032970_ActorComponentList_exec" },
    { 0x029b6550u, hle_game_029b6550, "game_029b6550_FixedSizeJQ_run" },
    { 0x029b7460u, hle_game_029b7460, "game_029b7460_Worker_proc" },
    { 0x0297a220u, hle_game_0297a220, "game_0297a220_MethodTreeNode_callRec" },
    { 0x0297a1d0u, hle_game_0297a1d0, "game_0297a1d0_MethodTreeNode_call" },
    { 0x02a26100u, hle_game_02a26100, "game_02a26100_RenderStep_execute" },
    { 0x02f06900u, hle_game_02f06900, "game_02f06900_StateMachine_execute" },
    { 0x029a3970u, hle_game_029a3970, "game_029a3970_sead_Thread_run" },
#ifndef GAME_HOT_HLE_STANDALONE
    { 0x02c94820u, hle_game_02c94820, "game_02c94820_sead_Delegate_invoke" },
#endif
};

const GameHotHleEntry *game_hot_hle_t10_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t10_table) / sizeof(g_game_hot_hle_t10_table[0]));
    }
    return g_game_hot_hle_t10_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t10_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t10_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
