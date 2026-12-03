// Native C HLE implementations of Tier-12 System / Worker / Dialogue / Field ACNH v1.0.0 hotspots.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// All atomics delegate to out-of-line ldx32/stx32/lda8 in cpu_atomics.c -> ZERO lwarx/stwcx. emitted in this TU.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t12_sys.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include <fcntl.h>
#include <unistd.h>
#include "game_hot_hle_t10.h"
#include "game_hot_hle_t11.h"
#include "kernel.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "simd.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern void acnh_p1_prof_begin(const Cpu *c);
extern void acnh_p1_prof_end(uint64_t p1_total_ns);
extern volatile uint32_t g_gx2_replaying;
extern uint32_t t10_worker_latch_try_wake(uint32_t worker_va);

// Wave 23/24 opt-in Phase-1 per-callee profiler gate (100% OFF unless /vol/external01/acnh_prof.txt exists).
// Latched once on Core 1's first ActorMultiCalc::calc -> 1 predicted-not-taken branch/frame when OFF.
static int8_t s_t12_p1_prof_state = 0; // 0=unchecked, 1=disabled, 2=enabled
static inline int t12_p1_prof_enabled(void) {
    int8_t st = s_t12_p1_prof_state;
    if (__builtin_expect(st != 0, 1)) {
        return st == 2;
    }
    st = 1;
    int fd = open("/vol/external01/acnh_prof.txt", O_RDONLY);
    if (fd >= 0) {
        unsigned char marker = 0;
        if (read(fd, &marker, 1u) == 1 && marker != 0 && marker != '0') {
            st = 2;
        }
        close(fd);
    }
    s_t12_p1_prof_state = st;
    if (st == 2) {
        LOG("[p1prof] enabled by acnh_prof.txt (Phase-1 top-16 callee breakdown every 300f)\n");
    }
    return st == 2;
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
__attribute__((weak)) volatile uint32_t g_gx2_replaying = 0u;
void guest_call(Cpu *c, uint64_t addr);
#endif

// W22: per-phase main-thread wall-clock timers (see acnh_perf_hooks.h)
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_PHASE_TIMERS) && ACNH_PHASE_TIMERS
#define T12_PHASE_TIMERS 1
#define T12_PH_T0(var) const uint64_t var = wiiu_time_ns()
#define T12_PH_ADD(idx, t0) acnh_phase_acc((idx), wiiu_time_ns() - (t0))
#else
#define T12_PHASE_TIMERS 0
#define T12_PH_T0(var) do { } while (0)
#define T12_PH_ADD(idx, t0) do { } while (0)
#endif

// ============================================================================
// Endian-safe guest memory, float, atomic, and indirect-dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FMIN (NaN quieted and propagated; -0.0 wins over +0.0)
static inline float arm_fmin_f32(float a, float b) {
    if (isnan(a)) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (isnan(b)) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return u32_to_f32(f32_to_u32(a) | f32_to_u32(b));
    }
    return (a < b) ? a : b;
}

// Exact AArch64 FMAXNM (non-NaN wins over NaN; +0.0 wins over -0.0)
static inline float arm_fmaxnm_f32(float a, float b) {
    if (isnan(a)) return isnan(b) ? u32_to_f32(f32_to_u32(a) | 0x00400000u) : b;
    if (isnan(b)) return a;
    if (a == 0.0f && b == 0.0f) {
        return u32_to_f32(f32_to_u32(a) & f32_to_u32(b));
    }
    return (a > b) ? a : b;
}

// Exact IEEE-754 single-precision sqrtf (matches ARM64 fsqrt + sqrtf fallback)
static inline float t12_sqrtf_exact(float x) {
    return sqrtf(x);
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t12_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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
// Weak fallbacks overridden by strong exports in game_hot_hle_t2.c & game_hot_hle_t23_p1.c
// when linked into acnh.rpx, while remaining self-contained for SMP unit test harnesses.
__attribute__((weak)) void hle_game_01058f00(Cpu *c) {
    t12_call(c, 0x01058f00ull, c->x[30]);
}
__attribute__((weak)) void hle_game_01044020(Cpu *c) {
    t12_call(c, 0x01044020ull, c->x[30]);
}
#endif

static inline void t12_call_01058f00(Cpu *c, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_01058f00(c);
    c->x[30] = saved_lr;
#else
    t12_call(c, 0x01058f00ull, ret_lr);
#endif
}

static inline void t12_call_01044020(Cpu *c, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    hle_game_01044020(c);
    c->x[30] = saved_lr;
#else
    t12_call(c, 0x01044020ull, ret_lr);
#endif
}

// Out-of-line ldx32/stx32/lda8 atomic RMWs (zero raw lwarx/stwcx. emitted in this TU).
static inline uint8_t t12_lda8(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    return m_ld8(c->mem, a);
#else
    return (uint8_t)lda8(c, (uint64_t)a);
#endif
}

static inline uint32_t t12_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t delta) {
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

static inline uint32_t t12_atomic_and_or32(Cpu *c, uint32_t a, uint32_t and_mask, uint32_t or_mask) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, (old & and_mask) | or_mask);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)((old & and_mask) | or_mask)) != 0u);
    return old;
#endif
}

static inline void t12_cs_lock(Cpu *c, uint64_t cs_va, uint64_t ret_lr) {
    c->x[0] = cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_lock(c);
#else
    t12_call(c, 0x029a25a0ull, ret_lr);
#endif
}

static inline void t12_cs_unlock(Cpu *c, uint64_t cs_va, uint64_t ret_lr) {
    c->x[0] = cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_unlock(c);
#else
    t12_call(c, 0x029a25c0ull, ret_lr);
#endif
}

static inline void t12_list_erase(Cpu *c, uint64_t node_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = node_va;
    t12_call(c, 0x02967c60ull, ret_lr);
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

static inline void t12_list_push_back(Cpu *c, uint64_t sent_va, uint64_t node_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sent_va;
    c->x[1] = node_va;
    t12_call(c, 0x02967c40ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m = c->mem;
    uint32_t s = (uint32_t)sent_va;
    uint32_t n = (uint32_t)node_va;
    uint64_t prev = m_ld64(m, s + 0u);
    m_st64(m, s + 0u, node_va);
    m_st64(m, n + 0u, prev);
    m_st64(m, n + 8u, sent_va);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, node_va);
    }
#endif
}

static inline void t12_spinlock_acquire(Cpu *c, uint32_t lock_addr) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, lock_addr, 1u);
#else
    uint8_t *m = c->mem;
    uint32_t spins = 0u;
    for (;;) {
        while (m_ld32(m, lock_addr) == 1u) {
            if (__builtin_expect(++spins >= 4096u, 0)) {
                spins = 0u;
#ifdef __WIIU__
                wiiu_sleep_ns(10000ull);
#else
                wiiu_thread_yield();
#endif
            } else {
                __asm__ volatile("" ::: "memory");
            }
        }
        if ((uint32_t)ldx32(c, (uint64_t)lock_addr) == 0u) {
            if (stx32(c, (uint64_t)lock_addr, 1ull) == 0u) {
                return;
            }
        }
    }
#endif
}

static inline void t12_spinlock_release(Cpu *c, uint32_t lock_addr) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, lock_addr, 0u);
#else
    stl32(c, (uint64_t)lock_addr, 0ull);
#endif
}

// sead core-number lookup: GOT 0x042d2198 -> ThreadType* at tpidrro+0x1f8 -> tls[slot].
// If tls[slot] != 0, returns (uint32_t)tls_val - 1; else falls back to nn::os::GetCurrentCoreNumber().
static inline uint32_t t12_get_sead_core_id(Cpu *c, uint64_t fallback_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    uint32_t tp       = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val  = m_ld64(m, tp + 0x80u + (slot << 3));
    if (tls_val != 0ull) {
        return (uint32_t)tls_val - 1u;
    }
#ifdef GAME_HOT_HLE_STANDALONE
    t12_call(c, 0x0320e5e0ull, fallback_lr);
    return (uint32_t)c->x[0];
#else
    (void)fallback_lr;
    return rt_current_core(c);
#endif
}

// Direct sead::Event native helpers (zero lifted glue / PLT hops on Wii U).
static inline void t12_sead_event_wait(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t12_call(c, 0x029a27d0ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_wait_light_event(c);
#endif
}

static inline void t12_sead_event_wait_timed(Cpu *c, uint64_t event_va, uint64_t ticks, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    c->x[1] = ticks;
    t12_call(c, 0x029a27e0ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va;
    c->x[1] = ticks;
    hle_sead_event_wait_timed(c);
#endif
}

static inline void t12_sead_event_signal(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t12_call(c, 0x029a2810ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_signal_light_event(c);
#endif
}

static inline void t12_sead_event_clear(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t12_call(c, 0x029a2820ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_clear_light_event(c);
#endif
}

static inline int64_t t12_sdiv10(int64_t x) {
#ifdef GAME_HOT_HLE_STANDALONE
    return x / 10LL;
#else
    int64_t hi = (int64_t)smulh64((uint64_t)x, 0x6666666666666667ull);
    return (hi >> 2) + (int64_t)((uint64_t)hi >> 63);
#endif
}

// ============================================================================
// 1. 0x02da7030 / 0x02da7150 / 0x02da7390 / 0x02da7ac0: eui::JobMgr (UIJob runner)
//    Wave 20: True 3-Core Parallel (Core 1 [core_id=0] + w1 [core_id=1] + w2 [core_id=2],
//    NEVER w0 [core_id=0]!) -> ZERO 1 ms same-core sleep collisions in 0x02da7630!
//    Plus:
//      - 0x02da7390 skips SignalLightEvent when worker bit is already set in [mgr+0x858]
//      - 0x02da7ac0 hoists ClearLightEvent out of the inner job loop (1 clear per wake!)
//      - 0x02da7150 does bounded 200-iter read-only spin on [mgr+0x858]==0 before wait_timed
// ============================================================================

static inline void eui_signal_worker_mask(Cpu *c, uint32_t mgr, uint32_t mask,
                                          uint64_t lr0, uint64_t lr1, uint64_t lr2) {
    const uint8_t *m = c->mem;
    if ((mask & 1u) != 0u) {
        t12_sead_event_signal(c, m_ld64(m, mgr + 0x00u) + 0x140ull, lr0);
    }
    if ((mask & 2u) != 0u) {
        t12_sead_event_signal(c, m_ld64(m, mgr + 0x08u) + 0x140ull, lr1);
    }
    if ((mask & 4u) != 0u) {
        t12_sead_event_signal(c, m_ld64(m, mgr + 0x10u) + 0x140ull, lr2);
    }
}

ACNH_HOT void hle_game_02da7390(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)mgr;
    t12_call(c, 0x02da7630ull, 0x02da73a4ull);
    uint64_t job = c->x[0];
    if (job == 0ull) {
        c->x[0] = 1ull;
        return;
    }

    c->x[0] = job;
    t12_call(c, 0x02da6870ull, 0x02da73b0ull);
    c->x[0] = job;
    t12_call(c, 0x02da6970ull, 0x02da73b8ull);
    c->x[0] = job;
    t12_call(c, 0x02da6a10ull, 0x02da73c0ull);

    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t mask = m_ld32(m, mgr + 0x854u);
#ifndef GAME_HOT_HLE_STANDALONE
        // Atomically set active bits in [mgr+0x858] and ONLY signal workers whose bit was 0
        // (workers already awake & draining skip redundant OS SignalLightEvent calls!).
        uint32_t prev_busy = t12_atomic_and_or32(c, mgr + 0x858u, 0xffffffffu, mask);
        uint32_t to_wake   = mask & ~prev_busy;
        if (to_wake != 0u) {
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            eui_signal_worker_mask(c, mgr, to_wake, 0x02da7414ull, 0x02da7424ull, 0x02da73e8ull);
        }
#else
        m_st32(m, mgr + 0x858u, mask);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        eui_signal_worker_mask(c, mgr, mask, 0x02da7414ull, 0x02da7424ull, 0x02da73e8ull);
#endif
    }

    c->x[0] = 0ull;
}

ACNH_HOT void hle_game_02da7ac0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t worker  = (uint32_t)c->x[0];
    uint64_t ev_wake = (uint64_t)worker + 0x140ull;

    for (;;) {
        uint32_t mgr = m_ldp32(m, worker + 0x120u);
        uint32_t wid = m_ld32(m, worker + 0x118u);
        uint32_t bit = 1u << (wid & 31u);

        if ((m_ld32(m, mgr + 0x854u) & m_ld32(m, mgr + 0x858u) & bit) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave 20: Hoist ClearLightEvent OUT of the inner job loop (1 clear per wake instead of 1 per job!)
            for (;;) {
                t12_sead_event_clear(c, ev_wake, 0x02da7b04ull);
                do {
                    c->x[0] = m_ld64(m, worker + 0x120u);
                    hle_game_02da7390(c);
                } while ((c->x[0] & 1ull) == 0ull);

                uint32_t cur_mgr = m_ldp32(m, worker + 0x120u);
                uint32_t cur_bit = 1u << (m_ld32(m, worker + 0x118u) & 31u);
                t12_atomic_and_or32(c, cur_mgr + 0x858u, ~cur_bit, 0u);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);

                // Race-free re-check: if a child job was pushed right before we cleared our bit
                // (so the pusher saw our bit still set and skipped signaling), drain it immediately!
                if (__builtin_expect((m_ld32(m, cur_mgr + 0x850u) & 0xff00u) != 0u &&
                                     (m_ld32(m, cur_mgr + 0x854u) & cur_bit) != 0u, 0)) {
                    t12_atomic_and_or32(c, cur_mgr + 0x858u, 0xffffffffu, cur_bit);
                    continue;
                }
                break;
            }
#else
            do {
                t12_sead_event_clear(c, ev_wake, 0x02da7b04ull);
                c->x[0] = m_ld64(m, worker + 0x120u);
                t12_call(c, 0x02da7390ull, 0x02da7b0cull);
            } while ((c->x[0] & 1ull) == 0ull);

            uint32_t cur_mgr = m_ldp32(m, worker + 0x120u);
            uint32_t cur_bit = 1u << (m_ld32(m, worker + 0x118u) & 31u);
            t12_atomic_and_or32(c, cur_mgr + 0x858u, ~cur_bit, 0u);
#endif
        }

        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        t12_sead_event_signal(c, m_ld64(m, worker + 0x120u) + 0x18ull, 0x02da7b44ull);
        t12_sead_event_wait(c, ev_wake, 0x02da7b4cull);

        uint32_t chk_mgr = m_ldp32(m, worker + 0x120u);
        if (m_ld32(m, chk_mgr + 0x48u) == 4u) {
            break;
        }
    }
}

ACNH_HOT void hle_game_02da7030(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];
    if (m_ld32(m, mgr + 0x48u) != 1u) {
        return;
    }
    m_st32(m, mgr + 0x48u, 2u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20: True 3-core parallel (Core 1 [core_id=0] + w1 [core_id=1] + w2 [core_id=2]).
    // NEVER wake w0 (bit 0, core_id=0) so AcnhMain (core_id=0) NEVER collides with w0 on
    // [mgr+0x850] (which triggers a 1 ms OS sleep in 0x02da7630!).
    uint32_t mask = 0u;
    uint64_t w1 = m_ld64(m, mgr + 0x08u);
    if (w1 != 0ull && m_ld8(m, (uint32_t)w1 + 0x104u) != 0u) {
        mask |= 2u;
    }
    uint64_t w2 = m_ld64(m, mgr + 0x10u);
    if (w2 != 0ull && m_ld8(m, (uint32_t)w2 + 0x104u) != 0u) {
        mask |= 4u;
    }
    m_st32(m, mgr + 0x854u, mask);
    m_st32(m, mgr + 0x858u, mask);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    eui_signal_worker_mask(c, mgr, mask, 0x02da711cull, 0x02da712cull, c->x[30]);
#else
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    c->x[0] = (uint64_t)slot;
    t12_call(c, 0x0320e5c0ull, 0x02da7064ull);
    uint32_t core;
    if (c->x[0] == 0ull) {
        t12_call(c, 0x0320e5e0ull, 0x02da709cull);
        core = (uint32_t)c->x[0];
    } else {
        core = (uint32_t)c->x[0] - 1u;
    }

    uint64_t w0 = m_ld64(m, mgr + 0x00u);
    if (w0 != 0ull && core != 0u && m_ld8(m, (uint32_t)w0 + 0x104u) != 0u) {
        m_st32(m, mgr + 0x854u, m_ld32(m, mgr + 0x854u) | 1u);
    }
    uint64_t w1 = m_ld64(m, mgr + 0x08u);
    if (w1 != 0ull && core != 1u && m_ld8(m, (uint32_t)w1 + 0x104u) != 0u) {
        m_st32(m, mgr + 0x854u, m_ld32(m, mgr + 0x854u) | 2u);
    }
    uint64_t w2 = m_ld64(m, mgr + 0x10u);
    if (w2 != 0ull && core != 2u && m_ld8(m, (uint32_t)w2 + 0x104u) != 0u) {
        m_st32(m, mgr + 0x854u, m_ld32(m, mgr + 0x854u) | 4u);
    }

    uint32_t mask = m_ld32(m, mgr + 0x854u);
    m_st32(m, mgr + 0x858u, mask);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    eui_signal_worker_mask(c, mgr, mask, 0x02da711cull, 0x02da712cull, c->x[30]);
#endif
}

ACNH_HOT void hle_game_02da7150(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];
    uint32_t mode = m_ld32(m, mgr + 0x48u);

    if (mode == 5u || mode == 0u) {
        do {
            c->x[0] = (uint64_t)mgr;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_02da7390(c);
#else
            t12_call(c, 0x02da7390ull, 0x02da718cull);
#endif
        } while ((c->x[0] & 1ull) == 0ull);
        return;
    }
    if (mode != 2u) {
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20: 3-Core Parallel (Core 1 [core_id=0] + w1 [core_id=1] + w2 [core_id=2]).
    // NEVER wake w0 (bit 0)! Ensure w1 & w2 are active, immediately drain on Core 1 in parallel
    // with w1 & w2, then do a bounded 200-iter read-only spin on [mgr+0x858]==0 before wait_timed!
    {
        uint32_t any_added = 0u;
        uint64_t w1 = m_ld64(m, mgr + 0x08u);
        if (w1 != 0ull && m_ld8(m, (uint32_t)w1 + 0x104u) != 0u) {
            uint32_t active = m_ld32(m, mgr + 0x854u);
            if ((active & 2u) == 0u) {
                m_st32(m, mgr + 0x854u, (active & ~1u) | 2u);
                any_added = 1u;
            }
        }
        uint64_t w2 = m_ld64(m, mgr + 0x10u);
        if (w2 != 0ull && m_ld8(m, (uint32_t)w2 + 0x104u) != 0u) {
            uint32_t active = m_ld32(m, mgr + 0x854u);
            if ((active & 4u) == 0u) {
                m_st32(m, mgr + 0x854u, (active & ~1u) | 4u);
                any_added = 1u;
            }
        }
        if (any_added != 0u) {
            uint32_t mask = m_ld32(m, mgr + 0x854u) & ~1u;
            m_st32(m, mgr + 0x854u, mask);
            t12_atomic_and_or32(c, mgr + 0x858u, 0xffffffffu, mask);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            eui_signal_worker_mask(c, mgr, mask, 0x02da7370ull, 0x02da7380ull, 0x02da7254ull);
        }

        // Immediately drain ready jobs on Core 1 (core_id=0) in parallel with w1 (1) & w2 (2)
        do {
            c->x[0] = (uint64_t)mgr;
            hle_game_02da7390(c);
        } while ((c->x[0] & 1ull) == 0ull);

        uint32_t freq_va     = m_ldp32(m, 0x042d1150u);
        int64_t  timeout_val = t12_sdiv10((int64_t)m_ld64(m, freq_va));
        uint64_t ev_va       = (uint64_t)mgr + 0x18ull;
        uint32_t prev_gen    = 0xffffffffu;

        for (;;) {
            // Bounded 200-iter read-only spin waiting for w1 & w2 to clear [mgr+0x858]
            for (uint32_t sp = 0u; sp < 200u; sp++) {
                if (m_ld32(m, mgr + 0x858u) == 0u || (m_ld32(m, mgr + 0x850u) & 0xff00u) != 0u) {
                    break;
                }
                __asm__ __volatile__("" ::: "memory");
            }

            // If w1/w2 spawned new ready child jobs, help drain them immediately on Core 1!
            if ((m_ld32(m, mgr + 0x850u) & 0xff00u) != 0u) {
                c->x[0] = (uint64_t)mgr;
                hle_game_02da7390(c);
                if ((c->x[0] & 1ull) == 0ull) {
                    continue;
                }
            }

            if (m_ld32(m, mgr + 0x858u) == 0u) {
                uint32_t qstate = m_ld32(m, mgr + 0x850u);
                if ((qstate & 0xff00u) == 0u) {
                    break;
                }
                uint32_t gen = qstate >> 20;
                if (gen != prev_gen) {
                    t12_sead_event_clear(c, ev_va, 0x02da72d0ull);
                    uint32_t mask = m_ld32(m, mgr + 0x854u) & ~1u;
                    m_st32(m, mgr + 0x858u, mask);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    eui_signal_worker_mask(c, mgr, mask, 0x02da7328ull, 0x02da7338ull, 0x02da72f4ull);
                    prev_gen = gen;
                }
                continue;
            }

            if (__builtin_expect((t12_lda8(c, 0x04a90e28u) & 1u) == 0u, 0)) {
                c->x[0] = 0x04a90e28ull;
                t12_call(c, 0x0320e3e0ull, 0x02da7308ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, 0x04a90e20u, (uint64_t)timeout_val);
                    c->x[0] = 0x04a90e28ull;
                    t12_call(c, 0x0320e3f0ull, 0x02da7318ull);
                }
            }

            // Clear completion event before re-checking [mgr+0x858] so wait_timed sleeps cleanly
            t12_sead_event_clear(c, ev_va, 0x02da72d0ull);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if (m_ld32(m, mgr + 0x858u) == 0u) {
                continue;
            }
            uint64_t timeout = m_ld64(m, 0x04a90e20u);
            t12_sead_event_wait_timed(c, ev_va, timeout, 0x02da72a8ull);
        }

        m_st32(m, mgr + 0x854u, 0u);
        m_st32(m, mgr + 0x48u, 1u);
        return;
    }
#else
    uint32_t any_added = 0u;
    uint64_t w0 = m_ld64(m, mgr + 0x00u);
    if (w0 != 0ull && m_ld8(m, (uint32_t)w0 + 0x104u) != 0u) {
        uint32_t active = m_ld32(m, mgr + 0x854u);
        if ((active & 1u) == 0u) {
            m_st32(m, mgr + 0x854u, active | 1u);
            any_added = 1u;
        }
    }
    uint64_t w1 = m_ld64(m, mgr + 0x08u);
    if (w1 != 0ull && m_ld8(m, (uint32_t)w1 + 0x104u) != 0u) {
        uint32_t active = m_ld32(m, mgr + 0x854u);
        if ((active & 2u) == 0u) {
            m_st32(m, mgr + 0x854u, active | 2u);
            any_added = 1u;
        }
    }
    uint64_t w2 = m_ld64(m, mgr + 0x10u);
    if (w2 != 0ull && m_ld8(m, (uint32_t)w2 + 0x104u) != 0u) {
        uint32_t active = m_ld32(m, mgr + 0x854u);
        if ((active & 4u) == 0u) {
            m_st32(m, mgr + 0x854u, active | 4u);
            any_added = 1u;
        }
    }

    if (any_added != 0u) {
        uint32_t mask = m_ld32(m, mgr + 0x854u);
        m_st32(m, mgr + 0x858u, mask);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        eui_signal_worker_mask(c, mgr, mask, 0x02da7370ull, 0x02da7380ull, 0x02da7254ull);
    }

    uint32_t freq_va     = m_ldp32(m, 0x042d1150u);
    int64_t  timeout_val = t12_sdiv10((int64_t)m_ld64(m, freq_va));
    uint64_t ev_va       = (uint64_t)mgr + 0x18ull;
    uint32_t prev_gen    = 0xffffffffu;

    for (;;) {
        if (m_ld32(m, mgr + 0x858u) == 0u) {
            uint32_t qstate = m_ld32(m, mgr + 0x850u);
            if ((qstate & 0xff00u) == 0u) {
                break;
            }
            uint32_t gen = qstate >> 20;
            if (gen != prev_gen) {
                t12_sead_event_clear(c, ev_va, 0x02da72d0ull);
                uint32_t mask = m_ld32(m, mgr + 0x854u);
                m_st32(m, mgr + 0x858u, mask);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                eui_signal_worker_mask(c, mgr, mask, 0x02da7328ull, 0x02da7338ull, 0x02da72f4ull);
                prev_gen = gen;
            }
        }

        if (__builtin_expect((t12_lda8(c, 0x04a90e28u) & 1u) == 0u, 0)) {
            c->x[0] = 0x04a90e28ull;
            t12_call(c, 0x0320e3e0ull, 0x02da7308ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, 0x04a90e20u, (uint64_t)timeout_val);
                c->x[0] = 0x04a90e28ull;
                t12_call(c, 0x0320e3f0ull, 0x02da7318ull);
            }
        }

        uint64_t timeout = m_ld64(m, 0x04a90e20u);
        t12_sead_event_wait_timed(c, ev_va, timeout, 0x02da72a8ull);
    }

    m_st32(m, mgr + 0x854u, 0u);
    m_st32(m, mgr + 0x48u, 1u);
#endif
}

// ============================================================================
// 22. 0x02dd43b0: eui::Calc (~63 lines)
//     Direct C calls to hle_game_02da7030 and hle_game_02da7150 (zero rt_dispatch overhead).
// ============================================================================

ACNH_HOT void hle_game_02dd43b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
#if T12_PHASE_TIMERS
    // W22: eui::Calc entry -> exit wall time (timed on the main thread only)
    const int      ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
    const uint64_t ph_t0   = ph_main ? wiiu_time_ns() : 0ull;
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = m_ld64(m, self + 0x400u);
    t12_call(c, 0x02d9f660ull, 0x02dd43ccull);

    c->x[0] = m_ld64(m, self + 0x428u);
    t12_call(c, 0x02dd3b00ull, 0x02dd43d4ull);

    uint32_t x21 = m_ldp32(m, m_ldp32(m, 0x042e79d8u));
    if ((m_ld8(m, x21 + 0x242u) & 3u) == 3u) {
        c->x[0] = m_ld64(m, self + 0x430u);
    } else {
        uint32_t g = m_ldp32(m, m_ldp32(m, 0x0431b518u));
        c->x[0] = m_ld64(m, g + 0x438u);
    }
    t12_call(c, 0x02b73f80ull, 0x02dd440cull);

    uint64_t ctx = (uint64_t)self + 0x468ull;
    m_st64(m, sp_va + 8u, ctx);
    c->x[0] = m_ld64(m, self + 0x448u);
    c->x[1] = ctx;
    c->x[2] = (uint64_t)sp_va + 8ull;
    t12_call(c, 0x02da4cd0ull, 0x02dd4424ull);

    c->x[0] = ctx;
    t12_call(c, 0x02da6600ull, 0x02dd442cull);

    c->x[0] = m_ld64(m, self + 0x420u);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02da7030(c);
#else
    t12_call(c, 0x02da7030ull, 0x02dd4434ull);
#endif

    c->x[0] = m_ld64(m, self + 0x420u);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02da7150(c);
#else
    t12_call(c, 0x02da7150ull, 0x02dd443cull);
#endif

    uint32_t slot_va;
    if ((m_ld8(m, x21 + 0x242u) & 3u) == 3u) {
        slot_va = self + 0x430u;
        c->x[0] = m_ld64(m, slot_va);
        t12_call(c, 0x02b73ff0ull, 0x02dd4458ull);
    } else {
        uint32_t got_va = m_ldp32(m, 0x0431b518u);
        uint32_t g      = m_ldp32(m, got_va);
        c->x[0] = m_ld64(m, g + 0x438u);
        t12_call(c, 0x02b73ff0ull, 0x02dd4470ull);
        slot_va = m_ldp32(m, got_va) + 0x438u;
    }

    uint32_t obj = m_ldp32(m, slot_va);
    m_st8(m, obj + 0x1c8u, (uint8_t)(1u - m_ld8(m, obj + 0x1c8u)));

    c->sp = saved_sp;
#if T12_PHASE_TIMERS
    if (ph_main) {
        acnh_phase_acc(ACNH_PH_EUI, wiiu_time_ns() - ph_t0);
        g_acnh_phase_timers.eui_calls++;
    } else {
        g_acnh_phase_timers.eui_nm_calls++;
    }
#endif
}

// ============================================================================
// 2. 0x029b6e40: sead::WorkerMgr::sync
//    Calls hle_game_029b7460 directly for worker[0] and hle_nn_os_wait_light_event
//    directly for remaining workers; eliminates the 45-insn dead stripped assert loop.
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Weak hook overridden strongly by game_hot_hle_t22_render_smp.c: returns non-zero while
// a background worker is executing a multi-wave RenderStep fan-out so Core 1's prio-14
// WorkerMgr::sync spin yields immediately to AcnhRndSmp1 (prio 16 on Core 1, 2 MiB L2).
__attribute__((weak)) uint32_t game_hot_hle_t22_in_layer_fanout(void) {
    return 0u;
}
#endif

ACNH_HOT void hle_game_029b6e40(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t warr = m_ldp32(m, self + 0x70u);

    uint32_t start_idx;
    if (m_ld8(m, self + 0x8du) != 0u) {
        start_idx = 0u;
    } else {
        if (m_ld8(m, self + 0x8cu) == 0u) {
            uint64_t w0  = m_ld64(m, warr);
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)w0) + 0x98u);
            c->x[0] = w0;
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(vfn == 0x029b7460ull, 1)) {
                hle_game_029b7460(c);
            } else
#endif
            {
                t12_call(c, vfn, 0x029b6ea0ull);
            }
        }
        start_idx = 1u;
    }

    uint32_t n = m_ld32(m, self + 0x68u);
    if (start_idx != n) {
        uint32_t p   = warr + (start_idx << 3);
        uint64_t rem = (uint64_t)n - (uint64_t)start_idx;
        do {
            uint64_t w = m_ld64(m, p);
            p += 8u;
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave 25: Time-bounded 200 us read-only spin (zero lwarx, zero WAIT_ARBITER)
            // before falling back to OS LightEvent sleep. Skips t12_sead_event_wait entirely
            // once manual-clear event at w+0x158 is signaled (state == 2, isAutoClear == 0).
            {
                uint32_t ev_va32 = (uint32_t)w + 0x158u;
                int      signaled = (m_ld32(m, ev_va32 + 0x20u) == 2u);
                if (!signaled && game_hot_hle_t22_in_layer_fanout() == 0u) {
                    uint64_t t0 = wiiu_time_ns();
                    for (uint32_t chunk = 0u; chunk < 256u; chunk++) {
                        for (uint32_t sp = 0u; sp < 512u; sp++) {
                            if (m_ld32(m, ev_va32 + 0x20u) == 2u) {
                                signaled = 1;
                                break;
                            }
                            __asm__ __volatile__("" ::: "memory");
                        }
                        if (signaled || game_hot_hle_t22_in_layer_fanout() != 0u ||
                            (wiiu_time_ns() - t0) >= 200000ull) {
                            break;
                        }
                    }
                }
                if (signaled && m_ld8(m, ev_va32 + 0x24u) == 0u) {
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    rem--;
                    continue;
                }
            }
#endif
            t12_sead_event_wait(c, w + 0x158ull, 0x029b6ec4ull);
            rem--;
        } while (rem != 0ull);
    }

    m_st32(m, self + 0x88u, 0u);
}

// ============================================================================
// 3. 0x029b6c90: sead::WorkerMgr::run
//    Multi-threaded path: bumps counter/tick and wakes workers via inlined 0x029b7410
//    (direct hle_nn_os_clear_light_event + vtable[+0x18]).
//    Single-threaded path: runs JQs via direct hle_game_029b6550 + inlined 0x029b64d0/0x029b72e0.
// ============================================================================

static inline void t12_jq_on_worker_finish(Cpu *c, uint64_t jq, uint32_t core_idx) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = jq;
    c->x[1] = (uint64_t)core_idx;
    t12_call(c, 0x029b64d0ull, 0x029b6d6cull);
#else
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
        c->x[0] = jq;
        t12_call(c, fn_is_done, 0x029b6528ull);
        if ((c->x[0] & 1ull) == 0ull) {
            t12_sead_event_wait(c, jq + 0x28ull, 0x029b6540ull);
        }
    }
#endif
}

ACNH_HOT void hle_game_029b6c90(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    if (m_ld8(m, self + 0x8cu) != 0u) {
        // Single-threaded synchronous fallback mode
        uint32_t num_jqs = m_ld32(m, self + 0x88u);
        if (num_jqs == 0u) {
            return;
        }
        c->sp -= 16ull;
        uint32_t out_cnt_va = (uint32_t)c->sp + 0x0cu;
        uint32_t i = 0u;
        do {
            uint32_t cap = m_ld32(m, self + 0x78u);
            uint32_t arr = m_ldp32(m, self + 0x80u);
            uint64_t jq  = m_ld64(m, arr + ((cap > i) ? (i << 3) : 0u));
            uint64_t fn0 = m_ld64(m, m_ldp32(m, (uint32_t)jq));
            c->x[0] = jq;
            t12_call(c, fn0, 0x029b6ce8ull);

            m_st32(m, out_cnt_va, 0u);
            cap = m_ld32(m, self + 0x78u);
            arr = m_ldp32(m, self + 0x80u);
            jq  = m_ld64(m, arr + ((cap > i) ? (i << 3) : 0u));
#ifndef GAME_HOT_HLE_STANDALONE
            {
                // Inlined 0x029b6460(jq, out_cnt_va) with direct hle_game_029b6550 fast path
                uint64_t vtbl       = m_ld64(m, (uint32_t)jq);
                uint64_t fn_get_num = m_ld64(m, (uint32_t)vtbl + 0x10u);
                uint32_t njobs;
                if (__builtin_expect(fn_get_num == 0x029b67c0ull, 1)) {
                    njobs = m_ld32(m, (uint32_t)jq + 0xc0u);
                } else {
                    c->x[0] = jq;
                    t12_call(c, fn_get_num, 0x029b6484ull);
                    njobs = (uint32_t)c->x[0];
                }
                m_st32(m, out_cnt_va, 0u);
                uint32_t tmp_va = (uint32_t)c->sp + 0x04u;
                uint32_t done_bit;
                do {
                    m_st32(m, tmp_va, 0u);
                    uint64_t fn_run = m_ld64(m, m_ldp32(m, (uint32_t)jq) + 0x08u);
                    c->x[0] = jq;
                    c->x[1] = (uint64_t)njobs;
                    c->x[2] = (uint64_t)tmp_va;
                    c->x[3] = 0ull;
                    if (__builtin_expect(fn_run == 0x029b6550ull, 1)) {
                        hle_game_029b6550(c);
                    } else {
                        t12_call(c, fn_run, 0x029b64acull);
                    }
                    done_bit = (uint32_t)c->x[0] & 1u;
                    m_st32(m, out_cnt_va, m_ld32(m, out_cnt_va) + m_ld32(m, tmp_va));
                } while (done_bit == 0u);
            }
#else
            c->x[0] = jq;
            c->x[1] = (uint64_t)out_cnt_va;
            t12_call(c, 0x029b6460ull, 0x029b6d08ull);
#endif

            cap = m_ld32(m, self + 0x78u);
            arr = m_ldp32(m, self + 0x80u);
            jq  = m_ld64(m, arr + ((cap > i) ? (i << 3) : 0u));
            uint32_t ran = m_ld32(m, out_cnt_va);
            t12_atomic_fetch_add32(c, (uint32_t)jq + 0x70u, ran);

            cap = m_ld32(m, self + 0x78u);
            arr = m_ldp32(m, self + 0x80u);
            jq  = m_ld64(m, arr + ((cap > i) ? (i << 3) : 0u));
            uint32_t cid = t12_get_sead_core_id(c, 0x029b6d60ull);
            t12_jq_on_worker_finish(c, jq, cid);

            int32_t nw = (int32_t)m_ld32(m, self + 0x68u);
            if (nw >= 1) {
                int64_t k = 0;
                do {
                    uint32_t warr = m_ldp32(m, self + 0x70u);
                    uint64_t w = m_ld64(m, warr + (((uint64_t)k < (uint64_t)(uint32_t)nw) ? ((uint32_t)k << 3) : 0u));
                    // Inlined 0x029b72e0(w): spinlock_acquire(w+0x130), *(u64*)(w+0x124)=0, spinlock_release
                    t12_spinlock_acquire(c, (uint32_t)w + 0x130u);
                    m_st64(m, (uint32_t)w + 0x124u, 0ull);
                    t12_spinlock_release(c, (uint32_t)w + 0x130u);
                    nw = (int32_t)m_ld32(m, self + 0x68u);
                    k++;
                } while (k < (int64_t)nw);
            }

            num_jqs = m_ld32(m, self + 0x88u);
            i++;
        } while (i < num_jqs);

        c->sp += 16ull;
        return;
    }

    // Hot multi-threaded path
    m_st32(m, self + 0x90u, m_ld32(m, self + 0x90u) + 1u);
#ifdef GAME_HOT_HLE_STANDALONE
    t12_call(c, 0x0320e420ull, 0x029b6dccull);
    uint64_t tick = c->x[0];
#else
    uint64_t tick = rt_ticks();
#endif
    m_st64(m, self + 0x98u, tick);

    int32_t nw = (int32_t)m_ld32(m, self + 0x68u);
    if (nw >= 1) {
        int64_t k = 0;
        do {
            uint32_t warr = m_ldp32(m, self + 0x70u);
            uint64_t w    = m_ld64(m, warr + (((uint64_t)k < (uint64_t)(uint32_t)nw) ? ((uint32_t)k << 3) : 0u));
            if (m_ld32(m, (uint32_t)w + 0x104u) != 0u || m_ld8(m, self + 0x8du) != 0u) {
                // Inlined 0x029b7410(w, 1)
                if (m_ld32(m, (uint32_t)w + 0x128u) != 0u) {
                    t12_sead_event_clear(c, w + 0x158ull, 0x029b7434ull);
                    m_st32(m, (uint32_t)w + 0x108u, 1u);
                    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)w) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
                    // Wave 25: Lock-free spin-first worker wakeup latch (0x029a3a00 fast path).
                    // If the background worker is spinning at the end of hle_game_029b7460,
                    // atomically hand it the wave (1 -> 2) and skip hle_sead_mq_push / g_klock / OSCond!
                    // Otherwise fall back 100% identically to hle_sead_mq_push.
                    if (__builtin_expect(vfn == 0x029a3a00ull, 1)) {
                        uint32_t wst = m_ld32(m, (uint32_t)w + 0xccu);
                        if ((uint32_t)(wst - 3u) >= 2u && m_ld64(m, (uint32_t)w + 0xc0u) != 1ull) {
                            uint32_t wvt = m_ldp32(m, (uint32_t)w);
                            __atomic_thread_fence(__ATOMIC_SEQ_CST);
                            if (__builtin_expect(
                                    m_ld32(m, (uint32_t)w + 0x104u) != 0u &&
                                    wvt != 0u &&
                                    m_ld64(m, wvt + 0x88u) == 0x029b7330ull &&
                                    m_ld64(m, wvt + 0x98u) == 0x029b7460ull &&
                                    t10_worker_latch_try_wake((uint32_t)w) != 0u, 1)) {
                                // Handed off directly to spinning worker in <1 us!
                            } else {
                                c->x[0] = w + 0x30ull;
                                c->x[1] = 1ull;
                                c->x[2] = 1ull;
                                hle_sead_mq_push(c);
                            }
                        }
                    } else
#endif
                    {
                        c->x[0] = w;
                        c->x[1] = 1ull;
                        c->x[2] = 1ull;
                        t12_call(c, vfn, 0x029b6e0cull);
                    }
                }
                nw = (int32_t)m_ld32(m, self + 0x68u);
            }
            k++;
        } while (k < (int64_t)nw);
    }
}

// ============================================================================
// 4. 0x010d3d80: 3-thread barrier (30 insns, upgrades T8 with direct LightEvent)
// 5. 0x01049f90: ActorMultiCalc inner loop (Wave 20: 3-core parallel + spin-first
//                generation barrier + pre-scanned priority groups + 1-shot kick!)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// PPC32 rA == 0 host-atomic helpers (ZERO rA != 0 lwarx/stwcx. hazards on Cemu/Espresso!)
#ifdef __WIIU__
static inline uint32_t t12_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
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

static inline uint32_t t12_host_cas32_val(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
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
    return old;
}

static inline uint32_t t12_host_load_acq32(const volatile uint32_t *ptr) {
    uint32_t v = *ptr;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
}

static inline void t12_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *ptr = v;
}
#else
static inline uint32_t t12_host_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_ACQ_REL);
}

static inline uint32_t t12_host_cas32_val(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t exp = expected;
    __atomic_compare_exchange_n(ptr, &exp, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    return exp;
}

static inline uint32_t t12_host_load_acq32(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline void t12_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELEASE);
}
#endif

// Cache-line aligned host-atomic spin-first dynamic 1/2/3-thread generation barrier (W27C).
// Packed single-word state: (gen << 8) | (expected << 4) | arrived
//   - Allows Core 0 (GX2-shared worker) to cleanly leave Phase 2/3 when g_gx2_replaying != 0
//     (decrementing expected 3 -> 2, and releasing waiters if arrived >= new_expected) so Core 1
//     and Core 2 NEVER stall across multi-group barriers during a 4.5+ ms GX2 replay!
//   - Core-aware time-bounded read-only spin (lwz on state, ZERO lwarx bus traffic):
//       * Core 1 (main): spins up to 200 us (avoids OSWaitCond + waking Core-0 g_ctimer_thread)
//       * Core 2 (dedicated worker): spins up to 120 us (higher-prio audio preempts instantly)
//       * Core 0 (GX2-shared): spins up to 25 us, aborts IMMEDIATELY if g_gx2_replaying != 0
//   - Then 2x OSYieldThread(), and ONLY then sleeps on WiiuCond (Dekker-race-free on PPC750CL).
typedef struct __attribute__((aligned(64))) T12FastBarrier {
    volatile uint32_t state;    // (gen[23:0] << 8) | (expected[3:0] << 4) | arrived[3:0]
    volatile uint32_t sleepers;
    uint32_t          _pad0[14];
    WiiuMutex        *mtx;
    WiiuCond         *cv;
    volatile uint32_t init_done;
} T12FastBarrier;

static void t12_fast_barrier_ensure_init(T12FastBarrier *b) {
    if (__builtin_expect(t12_host_load_acq32(&b->init_done) != 0u, 1)) {
        return;
    }
    wiiu_atomic_lock(60u);
    if (b->init_done == 0u) {
        b->mtx = wiiu_mutex_create();
        b->cv  = wiiu_cond_create();
        t12_host_store_rel32(&b->init_done, 1u);
    }
    wiiu_atomic_unlock(60u);
}

static inline void t12_fast_barrier_set_expected(T12FastBarrier *b, uint32_t exp) {
    uint32_t cur = t12_host_load_acq32(&b->state);
    t12_host_store_rel32(&b->state, (cur & 0xffffff00u) | ((exp & 0xfu) << 4));
}

static inline void t12_fast_barrier_wake_sleepers(T12FastBarrier *b) {
    // SEQ_CST fence + atomic RMW read of b->sleepers eliminates PPC750CL / Apple Silicon
    // Dekker store-load reordering 100%.
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t sl = t12_host_fetch_add32(&b->sleepers, 0u);
    if (__builtin_expect(sl != 0u, 0)) {
        t12_fast_barrier_ensure_init(b);
        wiiu_mutex_lock(b->mtx);
        uint32_t wake_n = b->sleepers;
        if (wake_n < 2u) wake_n = 2u;
        for (uint32_t wi = 0u; wi < wake_n; wi++) {
            wiiu_cond_broadcast(b->cv);
        }
        wiiu_mutex_unlock(b->mtx);
    }
}

static inline void t12_fast_barrier_leave(T12FastBarrier *b,
                                          uint8_t *opt_m, uint32_t opt_phase_va, uint32_t opt_phase_val) {
    uint32_t cur = t12_host_load_acq32(&b->state);
    for (;;) {
        uint32_t arr = cur & 0xfu;
        uint32_t exp = (cur >> 4) & 0xfu;
        uint32_t gen = cur >> 8;
        if (exp <= 1u) {
            return;
        }
        uint32_t new_exp = exp - 1u;
        uint32_t des;
        int      released = 0;
        if (arr >= new_exp) {
            if (opt_m != NULL) {
                m_st32(opt_m, opt_phase_va, opt_phase_val);
            }
            uint32_t next_gen = (gen + 1u) & 0xffffffu;
            des = (next_gen << 8) | (new_exp << 4);
            released = 1;
        } else {
            des = (gen << 8) | (new_exp << 4) | arr;
        }
        uint32_t got = t12_host_cas32_val(&b->state, cur, des);
        if (__builtin_expect(got == cur, 1)) {
            if (released) {
                t12_fast_barrier_wake_sleepers(b);
            }
            return;
        }
        cur = got;
    }
}

static inline uint32_t t12_fast_barrier_3(T12FastBarrier *b, int is_main,
                                          uint8_t *opt_m, uint32_t opt_phase_va, uint32_t opt_phase_val) {
    uint32_t my_gen = 0u;
    uint32_t cur    = t12_host_load_acq32(&b->state);
    for (;;) {
        uint32_t arr = cur & 0xfu;
        uint32_t exp = (cur >> 4) & 0xfu;
        uint32_t gen = cur >> 8;
        if (__builtin_expect(exp == 0u, 0)) {
            exp = 3u;
        }
        if (arr + 1u >= exp) {
            if (opt_m != NULL) {
                m_st32(opt_m, opt_phase_va, opt_phase_val);
            }
            uint32_t next_gen = (gen + 1u) & 0xffffffu;
            uint32_t des      = (next_gen << 8) | (exp << 4);
            uint32_t got      = t12_host_cas32_val(&b->state, cur, des);
            if (__builtin_expect(got == cur, 1)) {
                t12_fast_barrier_wake_sleepers(b);
                return 1u;
            }
            cur = got;
        } else {
            uint32_t des = (gen << 8) | (exp << 4) | (arr + 1u);
            uint32_t got = t12_host_cas32_val(&b->state, cur, des);
            if (__builtin_expect(got == cur, 1)) {
                my_gen = gen;
                break;
            }
            cur = got;
        }
    }

    // 1. Fast read-only spin (400 iters ~1.3 us, zero timer read on instant hits)
    for (uint32_t i = 0u; i < 400u; i++) {
        if ((b->state >> 8) != my_gen) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return 0u;
        }
        __asm__ __volatile__("" ::: "memory");
    }

    // 1b. Core-aware extended read-only spin before touching WiiuCond / Core-0 g_ctimer_thread
    uint32_t raw_core = is_main ? 1u : (uint32_t)wiiu_current_core();
    if (!(raw_core == 0u && g_gx2_replaying != 0u)) {
        uint64_t spin_ns = (raw_core == 1u) ? 200000ull :
                           (raw_core == 2u) ? 120000ull : 25000ull;
        uint64_t t0 = wiiu_time_ns();
        for (uint32_t chunk = 0u; chunk < 256u; chunk++) {
            for (uint32_t sp = 0u; sp < 512u; sp++) {
                if ((b->state >> 8) != my_gen) {
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    return 0u;
                }
                __asm__ __volatile__("" ::: "memory");
            }
            if ((raw_core == 0u && g_gx2_replaying != 0u) ||
                (wiiu_time_ns() - t0) >= spin_ns) {
                break;
            }
        }
    }

    // 2. 2x OSYieldThread()
    for (uint32_t i = 0u; i < 2u; i++) {
        if ((b->state >> 8) != my_gen) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return 0u;
        }
        wiiu_thread_yield();
    }

    // 3. Slow fallback: sleep on WiiuCond (100% Dekker-race-free via atomic RMWs + mutex)
    t12_fast_barrier_ensure_init(b);
    wiiu_mutex_lock(b->mtx);
    t12_host_fetch_add32(&b->sleepers, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    KThread *kt = kernel_current_thread();
    uint32_t _to_cnt = 0u;
    while ((t12_host_fetch_add32(&b->state, 0u) >> 8) == my_gen) {
        if (kt) kt->wait_kind = WAIT_CONDVAR;
        bool ok = wiiu_cond_timedwait_ns(b->cv, b->mtx, 50000000ull);
        if (kt) kt->wait_kind = WAIT_NONE;
        if (!ok) {
            _to_cnt++;
            if (_to_cnt >= 4u && _to_cnt <= 6u) {
                uint32_t st = b->state;
                wiiu_log("[T12-BAR-TO] core=%d arrived=%u exp=%u gen=%u my_gen=%u sleepers=%u\n",
                         wiiu_current_core(), st & 0xfu, (st >> 4) & 0xfu, st >> 8, my_gen, b->sleepers);
            }
        }
    }
    t12_host_fetch_add32(&b->sleepers, (uint32_t)-1);
    wiiu_mutex_unlock(b->mtx);
    return 0u;
}

#define T12_AMC_MAX_ACTORS    2048u
#define T12_AMC_P1_PAR_MAX    256u
#define T12_AMC_C2_COMP_MAX   16u
#define T12_HEAVY_HT_SIZE     256u
#define T12_HEAVY_HT_MASK     (T12_HEAVY_HT_SIZE - 1u)
#define T12_HEAVY_THRESH_NS   120000ull // >= 120 us -> heavy actor (Villager/cloth/model)
#define T12_LIGHT_DECAY_NS    60000ull  // <  60 us -> clear heavy mark if previously heavy

typedef struct T12PrioGroup {
    uint32_t start;
    uint32_t end;
} T12PrioGroup;

typedef struct __attribute__((aligned(64))) T12ActorMultiState {
    T12FastBarrier    barrier;
    volatile uint32_t active_self;
    volatile uint32_t frame_id;
    volatile uint32_t go_gen;
    volatile uint32_t go_init_done;
    WiiuMutex        *go_mtx;
    WiiuCond         *go_cv;
    volatile uint32_t cursor_p0;          // W27C: host-atomic Phase-0 cursor
    volatile uint32_t c2_helper_active;   // W27C: 1 iff a Core-2 worker claimed helper role in Phase 0
    volatile uint32_t p1_seq;             // W27C: monotonic Core-2 wave sequence (Phase 1 + Phase-2 grp)
    volatile uint32_t p1_done_seq;        // W27C: last wave sequence completed by Core 2
    volatile uint32_t p1_c2_sleeping;     // W27C: Core 2 sleeping on go_cv
    volatile uint32_t p1_main_sleeping;   // W27C: Core 1 sleeping on go_cv waiting for Core 2 wave
    volatile uint32_t grp_done_gen;       // W27C: monotonic completed Phase-2/3 sz<=1 run id
    uint32_t          grp_base_id;        // W27C: snapshot of grp_done_gen before Phase 2 starts
    uint64_t          grp_c2_enable_mask; // W30: bit sl==1 iff sz<=1 run sl enters c2_service_until this frame
    uint64_t          grp_c2_hit_mask;    // W30: bit sl set when run sl requests >=2-item Core-2 fanout
    uint32_t          grp_c2_cur_slot;    // W30: active sz<=1 run slot on Core 1 (~0u outside grp)
    uint32_t          grp_c2_prev_ng;     // W30: detect priority-group count change -> reset cooldowns
    uint32_t          grp_c2_slot_actor[64]; // W30: first actor VA per slot (detect actor change)
    uint32_t          grp_c2_slot_node[64];  // W30: phase list head node VA per slot (detect comp list change)
    uint8_t           grp_c2_miss[64];    // W30: consecutive 0-fanout probe frames per slot (0..3)
    uint8_t           grp_c2_cooldown[64];// W30: frames to bypass c2_service_until before re-probe (0..60)
    volatile uint32_t c2_wave_cursor;     // W27C: atomic item cursor for active Core-2 wave
    uint32_t          c2_wave_kind;       // W27C/W28: 1=Phase-1 actors, 2=Phase-2 Cloth comps, 3=Intra-hclWorld cloth insts
    uint32_t          c2_wave_count;      // W27C: item count for active Core-2 wave
    uint64_t          c2_wave_arg1;       // W27C: saved x[1] arg for component wave
    void            (*c2_cloth_fn)(Cpu *c, uint32_t idx, void *user); // W28: intra-hclWorld cloth callback
    void             *c2_cloth_user;      // W28: intra-hclWorld cloth batch context
    volatile uint32_t c2_hk_tls_router;   // W28/W29: Core-2 Havok hkMemoryRouter* snapshot (distinct-TLS guard)
    uint32_t          p1_par_actors[T12_AMC_P1_PAR_MAX];
    uint64_t          c2_comp_this[T12_AMC_C2_COMP_MAX];
    uint64_t          c2_comp_target[T12_AMC_C2_COMP_MAX];
    uint64_t          c2_comp_lr[T12_AMC_C2_COMP_MAX];
    uint32_t          use_groups;
    uint32_t          use_lpt;
    uint32_t          num_groups;
    int32_t           count;
    uint64_t          arr;
    T12PrioGroup      groups[128];
    volatile uint32_t cursor_p2[128];
    volatile uint32_t cursor_p3[128];
    volatile uint32_t range_p2[128];      // (front << 16) | back for double-ended LPT
    volatile uint32_t range_p3[128];      // (front << 16) | back for double-ended LPT
    uint32_t          heavy_end_p2[128];  // [start, heavy_end) = heavy actors sorted desc
    uint32_t          heavy_end_p3[128];
    uint32_t          order_p2[T12_AMC_MAX_ACTORS];
    uint32_t          order_p3[T12_AMC_MAX_ACTORS];
    uint32_t          heavy_p2[T12_HEAVY_HT_SIZE]; // single-word (actor_va & ~0xf) | tier(1..15)
    uint32_t          heavy_p3[T12_HEAVY_HT_SIZE];
} T12ActorMultiState;

static T12ActorMultiState s_amc;
// Exported strongly to override weak definition in game_hot_hle_t10.c: non-NULL only while
// Core 1 is inside a Phase-2 sz<=1 (grp) run with an active Core-2 helper ready for Cloth fan-out.
const Cpu *volatile g_t12_amc_grp_p2_cpu = NULL;

// W28/W29: Lightweight 600-frame [p1-smp] + [grp-prof] telemetry (zero hot-path overhead;
// grp timestamps only run on ~6 sz==1 actors/f = <0.2 us/f!).
#define T12_PROF_REJ_SLOTS 32u
#define T12_PROF_GRP_SLOTS 24u

enum {
    T12_P1_REJ_NONE    = 0u,
    T12_P1_REJ_FLAG2   = 1u,
    T12_P1_REJ_POST_CB = 2u,
    T12_P1_REJ_EMPTY   = 3u,
    T12_P1_REJ_NOOP    = 4u,
    T12_P1_REJ_MULTI   = 5u,
    T12_P1_REJ_PC      = 6u,
};

typedef struct T12SmpProf {
    uint32_t          frames;
    volatile uint32_t p1_par_c1;
    volatile uint32_t p1_par_c2;
    uint32_t          p1_ser;
    uint32_t          p1_ser_flag2;
    uint32_t          p1_ser_post_cb;
    uint32_t          p1_ser_empty;
    uint32_t          p1_ser_noop;
    uint32_t          p1_ser_multi;
    uint32_t          p1_ser_rej;
    uint32_t          p1_rej_pc[T12_PROF_REJ_SLOTS];
    uint32_t          p1_rej_cnt[T12_PROF_REJ_SLOTS];
    volatile uint32_t cloth_c2_insts;
    uint32_t          cloth_tot_insts;
    uint32_t          cloth_can_ok;
    uint32_t          cloth_can_notls;
    uint32_t          grp_vt[T12_PROF_GRP_SLOTS];
    uint32_t          grp_pc[T12_PROF_GRP_SLOTS];
    uint64_t          grp_ns[T12_PROF_GRP_SLOTS];
    uint32_t          grp_calls[T12_PROF_GRP_SLOTS];
    uint8_t           grp_phase[T12_PROF_GRP_SLOTS];
} T12SmpProf;

static T12SmpProf s_smp_prof;

static inline void t12_prof_record_p1_rej(uint32_t pc, uint32_t reason) {
    switch (reason) {
        case T12_P1_REJ_FLAG2:   s_smp_prof.p1_ser_flag2++;   return;
        case T12_P1_REJ_POST_CB: s_smp_prof.p1_ser_post_cb++; break;
        case T12_P1_REJ_EMPTY:   s_smp_prof.p1_ser_empty++;   return;
        case T12_P1_REJ_NOOP:    s_smp_prof.p1_ser_noop++;    return;
        case T12_P1_REJ_MULTI:   s_smp_prof.p1_ser_multi++;   return;
        case T12_P1_REJ_PC:      s_smp_prof.p1_ser_rej++;     break;
        default:                 return;
    }
    if (pc == 0u) return;
    for (uint32_t i = 0u; i < T12_PROF_REJ_SLOTS; i++) {
        if (s_smp_prof.p1_rej_pc[i] == pc) {
            s_smp_prof.p1_rej_cnt[i]++;
            return;
        }
        if (s_smp_prof.p1_rej_pc[i] == 0u) {
            s_smp_prof.p1_rej_pc[i]  = pc;
            s_smp_prof.p1_rej_cnt[i] = 1u;
            return;
        }
    }
}

static inline void t12_prof_record_grp(uint32_t phase, uint32_t vt, uint32_t pc, uint64_t dt_ns) {
    uint32_t min_idx = 0u;
    uint64_t min_ns  = ~0ull;
    uint8_t  ph8     = (uint8_t)phase;
    for (uint32_t i = 0u; i < T12_PROF_GRP_SLOTS; i++) {
        if (s_smp_prof.grp_calls[i] != 0u && s_smp_prof.grp_phase[i] == ph8 &&
            s_smp_prof.grp_vt[i] == vt && s_smp_prof.grp_pc[i] == pc) {
            s_smp_prof.grp_ns[i] += dt_ns;
            s_smp_prof.grp_calls[i]++;
            return;
        }
        if (s_smp_prof.grp_calls[i] == 0u) {
            s_smp_prof.grp_phase[i] = ph8;
            s_smp_prof.grp_vt[i]    = vt;
            s_smp_prof.grp_pc[i]    = pc;
            s_smp_prof.grp_ns[i]    = dt_ns;
            s_smp_prof.grp_calls[i] = 1u;
            return;
        }
        if (s_smp_prof.grp_ns[i] < min_ns) {
            min_ns  = s_smp_prof.grp_ns[i];
            min_idx = i;
        }
    }
    if (dt_ns > min_ns) {
        s_smp_prof.grp_phase[min_idx] = ph8;
        s_smp_prof.grp_vt[min_idx]    = vt;
        s_smp_prof.grp_pc[min_idx]    = pc;
        s_smp_prof.grp_ns[min_idx]    = dt_ns;
        s_smp_prof.grp_calls[min_idx] = 1u;
    }
}

static void t12_prof_maybe_flush(void) {
    uint32_t f = ++s_smp_prof.frames;
    if (__builtin_expect(f < 600u, 1)) {
        return;
    }
    // Top-5 Phase-1 rejection PCs
    uint32_t top_pc[5]  = { 0u, 0u, 0u, 0u, 0u };
    uint32_t top_cnt[5] = { 0u, 0u, 0u, 0u, 0u };
    for (uint32_t i = 0u; i < T12_PROF_REJ_SLOTS; i++) {
        uint32_t c = s_smp_prof.p1_rej_cnt[i];
        uint32_t p = s_smp_prof.p1_rej_pc[i];
        if (c == 0u) continue;
        for (uint32_t k = 0u; k < 5u; k++) {
            if (c > top_cnt[k]) {
                for (uint32_t s = 4u; s > k; s--) {
                    top_cnt[s] = top_cnt[s - 1u];
                    top_pc[s]  = top_pc[s - 1u];
                }
                top_cnt[k] = c;
                top_pc[k]  = p;
                break;
            }
        }
    }
    wiiu_log("[p1-smp] f=%u par_c1=%u par_c2=%u ser=%u(f2=%u,pcb=%u,emp=%u,nop=%u,mul=%u,rej=%u)"
             " top5=0x%08x(%u),0x%08x(%u),0x%08x(%u),0x%08x(%u),0x%08x(%u)"
             " | cloth_c2=%u/%u(ok=%u,notls=%u)\n",
             f, s_smp_prof.p1_par_c1, s_smp_prof.p1_par_c2, s_smp_prof.p1_ser,
             s_smp_prof.p1_ser_flag2, s_smp_prof.p1_ser_post_cb,
             s_smp_prof.p1_ser_empty, s_smp_prof.p1_ser_noop,
             s_smp_prof.p1_ser_multi, s_smp_prof.p1_ser_rej,
             top_pc[0], top_cnt[0], top_pc[1], top_cnt[1], top_pc[2], top_cnt[2],
             top_pc[3], top_cnt[3], top_pc[4], top_cnt[4],
             s_smp_prof.cloth_c2_insts, s_smp_prof.cloth_tot_insts,
             s_smp_prof.cloth_can_ok, s_smp_prof.cloth_can_notls);

    // Top-6 grp (sz==1) actors across BOTH Phase 2 & Phase 3 sorted by total ns
    uint32_t order[T12_PROF_GRP_SLOTS];
    uint32_t n_used = 0u;
    for (uint32_t i = 0u; i < T12_PROF_GRP_SLOTS; i++) {
        if (s_smp_prof.grp_calls[i] != 0u) {
            order[n_used++] = i;
        }
    }
    if (n_used > 0u) {
        for (uint32_t i = 0u; i < n_used && i < 6u; i++) {
            uint32_t best = i;
            for (uint32_t j = i + 1u; j < n_used; j++) {
                if (s_smp_prof.grp_ns[order[j]] > s_smp_prof.grp_ns[order[best]]) {
                    best = j;
                }
            }
            uint32_t tmp = order[i]; order[i] = order[best]; order[best] = tmp;
        }
        uint32_t k = (n_used < 6u) ? n_used : 6u;
        double inv_f = 1.0 / ((double)f * 1000000.0);
        uint32_t i0 = order[0];
        uint32_t i1 = (k > 1u) ? order[1] : i0;
        uint32_t i2 = (k > 2u) ? order[2] : i0;
        uint32_t i3 = (k > 3u) ? order[3] : i0;
        uint32_t i4 = (k > 4u) ? order[4] : i0;
        uint32_t i5 = (k > 5u) ? order[5] : i0;
        wiiu_log("[grp-prof] f=%u top%u:"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)"
                 " P%u:0x%08x/vt=%08x(%.2fms,n=%u)\n",
                 f, k,
                 (uint32_t)s_smp_prof.grp_phase[i0], s_smp_prof.grp_pc[i0], s_smp_prof.grp_vt[i0], (double)s_smp_prof.grp_ns[i0] * inv_f, s_smp_prof.grp_calls[i0],
                 (k > 1u) ? (uint32_t)s_smp_prof.grp_phase[i1] : 0u, (k > 1u) ? s_smp_prof.grp_pc[i1] : 0u, (k > 1u) ? s_smp_prof.grp_vt[i1] : 0u,
                 (k > 1u) ? (double)s_smp_prof.grp_ns[i1] * inv_f : 0.0, (k > 1u) ? s_smp_prof.grp_calls[i1] : 0u,
                 (k > 2u) ? (uint32_t)s_smp_prof.grp_phase[i2] : 0u, (k > 2u) ? s_smp_prof.grp_pc[i2] : 0u, (k > 2u) ? s_smp_prof.grp_vt[i2] : 0u,
                 (k > 2u) ? (double)s_smp_prof.grp_ns[i2] * inv_f : 0.0, (k > 2u) ? s_smp_prof.grp_calls[i2] : 0u,
                 (k > 3u) ? (uint32_t)s_smp_prof.grp_phase[i3] : 0u, (k > 3u) ? s_smp_prof.grp_pc[i3] : 0u, (k > 3u) ? s_smp_prof.grp_vt[i3] : 0u,
                 (k > 3u) ? (double)s_smp_prof.grp_ns[i3] * inv_f : 0.0, (k > 3u) ? s_smp_prof.grp_calls[i3] : 0u,
                 (k > 4u) ? (uint32_t)s_smp_prof.grp_phase[i4] : 0u, (k > 4u) ? s_smp_prof.grp_pc[i4] : 0u, (k > 4u) ? s_smp_prof.grp_vt[i4] : 0u,
                 (k > 4u) ? (double)s_smp_prof.grp_ns[i4] * inv_f : 0.0, (k > 4u) ? s_smp_prof.grp_calls[i4] : 0u,
                 (k > 5u) ? (uint32_t)s_smp_prof.grp_phase[i5] : 0u, (k > 5u) ? s_smp_prof.grp_pc[i5] : 0u, (k > 5u) ? s_smp_prof.grp_vt[i5] : 0u,
                 (k > 5u) ? (double)s_smp_prof.grp_ns[i5] * inv_f : 0.0, (k > 5u) ? s_smp_prof.grp_calls[i5] : 0u);
    }

    memset(&s_smp_prof, 0, sizeof(s_smp_prof));
}

static inline uint32_t t12_heavy_hash(uint32_t actor_va) {
    return ((actor_va >> 4) * 2654435761u) & T12_HEAVY_HT_MASK;
}

static inline uint32_t t12_heavy_lookup_tier(const uint32_t *ht, uint32_t actor_va) {
    uint32_t e = ht[t12_heavy_hash(actor_va)];
    if (__builtin_expect((e & 0xfffffff0u) == (actor_va & 0xfffffff0u), 0)) {
        return e & 0xfu;
    }
    return 0u;
}

static inline void t12_heavy_record(uint32_t *ht, uint32_t actor_va, uint64_t dt_ns, int was_heavy) {
    if (__builtin_expect(dt_ns >= T12_HEAVY_THRESH_NS, 0)) {
        uint32_t tier = (uint32_t)(dt_ns >> 17); // ~dt_us / 131
        if (tier == 0u) tier = 1u;
        if (tier > 15u) tier = 15u;
        ht[t12_heavy_hash(actor_va)] = (actor_va & 0xfffffff0u) | tier;
    } else if (__builtin_expect(was_heavy && dt_ns < T12_LIGHT_DECAY_NS, 0)) {
        uint32_t h = t12_heavy_hash(actor_va);
        if ((ht[h] & 0xfffffff0u) == (actor_va & 0xfffffff0u)) {
            ht[h] = 0u;
        }
    }
}

// Single-pass LPT partition for one equal-priority group [start, end):
// Places heavy actors at [start, h_end) sorted heaviest-first (insertion sort on up to 32 heavy
// actors) and light actors at [h_end, end) -> exact bijection of [start, end) with zero copies!
static void t12_amc_build_lpt_group(const uint8_t *m, uint64_t arr, uint32_t start, uint32_t end,
                                    const uint32_t *ht, uint32_t *order, uint32_t *out_heavy_end) {
    uint32_t h_end = start;
    uint32_t l_pos = end;
    uint8_t  h_tiers[32];

    for (uint32_t k = start; k < end; k++) {
        uint32_t ava  = (uint32_t)m_ld64(m, (uint32_t)(arr + ((uint64_t)k << 3)));
        uint32_t tier = t12_heavy_lookup_tier(ht, ava);
        if (__builtin_expect(tier != 0u, 0)) {
            uint32_t nh = h_end - start;
            if (nh < 32u) {
                uint32_t pos = nh;
                while (pos > 0u && h_tiers[pos - 1u] < (uint8_t)tier) {
                    order[start + pos] = order[start + pos - 1u];
                    h_tiers[pos]       = h_tiers[pos - 1u];
                    pos--;
                }
                order[start + pos] = ava;
                h_tiers[pos]       = (uint8_t)tier;
            } else {
                order[h_end] = ava;
            }
            h_end++;
        } else {
            order[--l_pos] = ava;
        }
    }
    *out_heavy_end = h_end;
}

static void t12_amc_ensure_go_init(void) {
    if (__builtin_expect(t12_host_load_acq32(&s_amc.go_init_done) != 0u, 1)) {
        return;
    }
    wiiu_atomic_lock(59u);
    if (s_amc.go_init_done == 0u) {
        s_amc.go_mtx = wiiu_mutex_create();
        s_amc.go_cv  = wiiu_cond_create();
        t12_host_store_rel32(&s_amc.go_init_done, 1u);
    }
    wiiu_atomic_unlock(59u);
}

// Workers sleep cleanly on Phase2_Go during Core 1's single-threaded Phase 1,
// leaving Core 0 100% free for GX2!
static void t12_amc_wait_phase2_go(uint32_t my_frame) {
    if ((int32_t)(t12_host_load_acq32(&s_amc.go_gen) - my_frame) >= 0) {
        return;
    }
    t12_amc_ensure_go_init();
    wiiu_mutex_lock(s_amc.go_mtx);
    KThread *kt = kernel_current_thread();
    uint32_t _to_cnt = 0u;
    while ((int32_t)(t12_host_load_acq32(&s_amc.go_gen) - my_frame) < 0) {
        if (kt) kt->wait_kind = WAIT_CONDVAR;
        bool ok = wiiu_cond_timedwait_ns(s_amc.go_cv, s_amc.go_mtx, 200000000ull);
        if (kt) kt->wait_kind = WAIT_NONE;
        if (!ok) {
            if (++_to_cnt <= 3u) {
                wiiu_log("[T12-GO-TO] core=%d go_gen=%u my_frame=%u frame_id=%u active=0x%08x\n",
                         wiiu_current_core(), s_amc.go_gen, my_frame, s_amc.frame_id, s_amc.active_self);
            }
        }
    }
    wiiu_mutex_unlock(s_amc.go_mtx);
}

static void t12_amc_signal_phase2_go(uint32_t f_id) {
    t12_amc_ensure_go_init();
    wiiu_mutex_lock(s_amc.go_mtx);
    t12_host_store_rel32(&s_amc.go_gen, f_id);
    wiiu_cond_broadcast(s_amc.go_cv);
    wiiu_mutex_unlock(s_amc.go_mtx);
}
#endif

static inline uint32_t t12_barrier_wait(Cpu *c, uint64_t barrier_va) {
    uint8_t *m   = c->mem;
    uint32_t b32 = (uint32_t)barrier_va;
    uint32_t old = t12_atomic_fetch_add32(c, b32, 1u);
    int32_t  lim = (int32_t)(m_ld32(m, b32 + 0x38u) - 1u);

    if ((int32_t)old < lim) {
        t12_sead_event_wait(c, barrier_va + 8ull, 0x010d3db8ull);
        return 0u;
    }

    uint64_t cb = m_ld64(m, b32 + 0x40u);
    if (cb != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)cb));
        c->x[0] = cb;
        c->x[1] = barrier_va;
        t12_call(c, fn, 0x010d3de0ull);
    }
    t12_sead_event_signal(c, barrier_va + 8ull, 0x010d3de8ull);
    return 1u;
}

ACNH_HOT void hle_game_t12_010d3d80(Cpu *c) {
    c->x[0] = (uint64_t)t12_barrier_wait(c, c->x[0]);
}

static inline void t12_call_actor_exec_phase(Cpu *c, uint64_t actor, uint64_t phase, uint64_t ret_lr) {
    c->x[0] = actor;
    c->x[1] = phase;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_game_01028cb0(c);
#else
    t12_call(c, 0x01028cb0ull, ret_lr);
#endif
}

static inline void t12_barrier_reset(Cpu *c, uint64_t barrier_va, uint64_t ret_lr) {
    m_st32(c->mem, (uint32_t)barrier_va, 0u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    t12_sead_event_clear(c, barrier_va + 8ull, ret_lr);
}

#ifndef GAME_HOT_HLE_STANDALONE
// W22/W25: T12FastBarrier wrapper that accumulates the main thread's barrier spin/wait time.
// Barrier semantics (atomic arrived/gen/sleepers, 3rd-arriver opt store) are untouched.
static inline uint32_t t12_amc_bar(int is_main, uint8_t *opt_m, uint32_t opt_phase_va, uint32_t opt_phase_val) {
#if T12_PHASE_TIMERS
    if (is_main) {
        const uint64_t t0 = wiiu_time_ns();
        uint32_t r = t12_fast_barrier_3(&s_amc.barrier, 1, opt_m, opt_phase_va, opt_phase_val);
        acnh_phase_acc(ACNH_PH_BAR, wiiu_time_ns() - t0);
        return r;
    }
#endif
    return t12_fast_barrier_3(&s_amc.barrier, is_main, opt_m, opt_phase_va, opt_phase_val);
}

// W27C: Verified single-instruction `ret` (0xd65f03c0) ComponentBase & Actor PCs
// (same audited sorted table as t10.c) used by the Phase-1 parallel-actor classifier.
static const uint32_t k_t12_p1_noop_ret_pcs[] = {
    0x010019c0u, 0x010260e0u, 0x010260f0u, 0x01026100u, 0x01026110u, 0x01026120u,
    0x010264c0u, 0x010264d0u, 0x010264e0u, 0x010264f0u, 0x010272c0u, 0x01029cc0u,
    0x01029cd0u, 0x01029ce0u, 0x01031520u, 0x01031c10u, 0x01032630u, 0x01032640u,
    0x01032650u, 0x01032660u, 0x01033d90u, 0x01033da0u, 0x01033db0u, 0x01033dc0u,
    0x01035d90u, 0x010382f0u, 0x0103ed40u, 0x01040040u, 0x010696f0u, 0x0106bec0u, 0x0106cb70u,
    0x0106d780u, 0x01071cd0u, 0x01071ce0u, 0x010d50f0u, 0x010d6e20u, 0x010d9ed0u,
    0x011535a0u, 0x01198190u, 0x01198290u, 0x01198cb0u, 0x01198cc0u, 0x01199e10u,
    0x01199e20u, 0x01199e30u, 0x01199e40u, 0x0119afb0u, 0x0119b0f0u, 0x0119b100u,
    0x011a0430u, 0x011a0440u, 0x011f7530u, 0x01487400u, 0x0148f6f0u, 0x015869d0u,
    0x0158b470u, 0x0158c900u, 0x0158ea40u, 0x0158fad0u, 0x015908f0u, 0x01592b70u,
    0x015949a0u, 0x015958d0u, 0x01596b20u, 0x015cdbf0u, 0x015cdc00u, 0x01615790u,
    0x01625080u, 0x01654970u, 0x0165e400u, 0x01804270u, 0x01807d20u, 0x01813310u,
    0x018167c0u, 0x01828430u, 0x0184ad40u, 0x0184b3f0u, 0x018cef10u, 0x018e0fc0u,
    0x018e1260u, 0x018e1270u, 0x019bb130u, 0x019bb140u, 0x01b37360u, 0x01b37370u,
    0x01b37380u, 0x01b4bdb0u, 0x01b4bdc0u, 0x01b4bdd0u, 0x01bcf940u, 0x01bcf950u,
    0x01bf7570u, 0x01c907d0u, 0x01cdbe20u, 0x01cdd1c0u, 0x01d51d00u, 0x01d51d10u,
    0x01d60400u, 0x01e9f920u, 0x01ea02f0u, 0x01ea2280u, 0x01ea3030u, 0x020027c0u,
    0x02074c20u, 0x02084130u, 0x020e8d60u, 0x020e8d70u, 0x020f53a0u, 0x020f53b0u,
    0x020f84f0u, 0x020fa170u, 0x02650550u,
};

#define T12_P1_NOOP_RET_COUNT ((uint32_t)(sizeof(k_t12_p1_noop_ret_pcs) / sizeof(k_t12_p1_noop_ret_pcs[0])))

static inline int t12_p1_is_noop_ret_pc(uint64_t pc) {
    if (__builtin_expect((pc >> 32) != 0ull, 0)) {
        return 0;
    }
    uint32_t pc32 = (uint32_t)pc;
    if (pc32 < 0x010019c0u || pc32 > 0x02650550u || (pc32 & 0xfu) != 0u) {
        return 0;
    }
    if (pc32 == 0x010019c0u || pc32 == 0x01026110u || pc32 == 0x01026120u ||
        pc32 == 0x010272c0u || pc32 == 0x010264e0u || pc32 == 0x010264f0u ||
        pc32 == 0x01029ce0u || pc32 == 0x01031c10u || pc32 == 0x010264d0u ||
        pc32 == 0x01071cd0u || pc32 == 0x01071ce0u) {
        return 1;
    }
    uint32_t lo = 0u;
    uint32_t hi = T12_P1_NOOP_RET_COUNT;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        uint32_t v   = k_t12_p1_noop_ret_pcs[mid];
        if (v == pc32) return 1;
        if (v < pc32) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return 0;
}

// W27C/W28 Strictly Audited Pure-Disjoint Phase-1 Target Whitelist:
//   - 0x01586800: FishComponent::calcPhase1 (read-only ground/water/bobber queries + per-fish writes;
//                 0 ActorMgr CS locks, 0 spawns/deletes)
//   - 0x015aa2b0: FishActor::calcPhase1     (read-only spawner/bobber queries + atomic actor+0x248 flag;
//                 0 ActorMgr CS locks, 0 spawns)
//   - 0x0149a6e0: FieldObj::calcWindSway    (pure read-only wind getter + trig/angle math leaf;
//                 0 ActorMgr CS locks, 0 shared writes)
//   - 0x01bf66a0: NpcActionComp::calcPhase1 (read-only ground/schedule queries + per-NPC state writes;
//                 0 ActorMgr CS locks, 0 FieldTouch bitset writes, 0 spawns/deletes)
// W28 Guarded Villager Phase-1 Targets (unlocked by atomic 0x014ddf40/0x014de080 HLEs + runtime state guards!):
//   - 0x01bec1f0: NpcPlayerBase::calcPhase1 (requires active/visible bit 3 in +0x5ac, unique npc_id < 10 in +0x448,
//                 non-talking/non-event state (st-3)>=5, no conv/talk flags (0x33d9&8==0, 0x33da&0x20==0),
//                 no pending SM transition (+0x7780==0), no pending 0x017ee340 react ([react+8]==0) -> 0 races!)
//   - 0x01c64a00: PlayerItemEquip::calcPhase1 (requires [owner+0x224]!=1, [comp+0x9b4]==0, and all 8 equip slots
//                 idle ([slot+0xec]==0) -> skips 0x0106a370 spawns & 0x01c64f90 completely -> 0 races!)
// STILL STRICTLY SERIAL:
//   - 0x01da93c0 (PlayerBase), 0x01599e10 (Spawner), 0x01619280 (FieldGridCull), 0x01069670 (generic StateMachine)
static inline int t12_p1_is_audited_par_pc(uint64_t pc) {
    return (pc == 0x01586800ull ||
            pc == 0x015aa2b0ull ||
            pc == 0x0149a6e0ull ||
            pc == 0x01bf66a0ull);
}

// W28: Exact forensic safety precondition for NpcPlayerBase::calcPhase1 (0x01bec1f0).
static inline int t12_p1_npc_is_parallel_safe(const uint8_t *m, uint32_t npc_va,
                                              uint32_t seen_npc_ids, uint32_t *out_npc_bit) {
    if (npc_va == 0u) return 0;
    // Must be active/visible from previous frame (skips 0x01be66d0/0x01be65d0 warp & 0x01bec420 destroy)
    if ((m_ld32(m, npc_va + 0x5acu) & 8u) == 0u) {
        return 0;
    }
    // Unique per-NPC index 0..9 guarantees disjoint slots in 0x04584520 (0x01d1cb80) & 0x045e2ab0 (0x01ef2f30)
    uint32_t npc_id = m_ld32(m, npc_va + 0x448u);
    if (npc_id >= 10u) {
        return 0;
    }
    uint32_t bit = 1u << npc_id;
    if ((seen_npc_ids & bit) != 0u) {
        return 0;
    }
    // NpcAct* at +0x2f8 must exist and be in normal roaming/idle state (not talking/event/transitioning)
    uint64_t act64 = m_ld64(m, npc_va + 0x2f8u);
    if (act64 == 0ull || (act64 >> 32) != 0ull) {
        return 0;
    }
    uint32_t act = (uint32_t)act64;
    uint32_t x22 = act + 0x7768u;
    if ((uint32_t)(m_ld32(m, x22) - 3u) < 5u) {
        return 0; // States 3..7 = talking/conversation/cutscene/event -> keep serial
    }
    if ((m_ld8(m, x22 + 0x33d9u) & 0x08u) != 0u) {
        return 0; // Active group/conversation callback -> keep serial
    }
    if ((m_ld8(m, x22 + 0x33dau) & 0x20u) != 0u) {
        return 0; // Active talk/interact trigger -> keep serial
    }
    if (m_ld8(m, act + 0x7760u + 0x20u) != 0u) {
        return 0; // Pending StateMachine state transition -> keep serial
    }
    // Reaction queue at +0x310 (0x017ee340) must be empty
    uint64_t react64 = m_ld64(m, npc_va + 0x310u);
    if (react64 != 0ull) {
        if ((react64 >> 32) != 0ull || m_ld32(m, (uint32_t)react64 + 8u) != 0u) {
            return 0;
        }
    }
    *out_npc_bit = bit;
    return 1;
}

// W28: Exact forensic safety precondition for PlayerItemEquip::calcPhase1 (0x01c64a00).
static inline int t12_p1_equip_is_parallel_safe(const uint8_t *m, uint32_t comp_va) {
    if (comp_va == 0u) return 0;
    uint64_t owner64 = m_ld64(m, comp_va + 0x48u);
    if (owner64 == 0ull || (owner64 >> 32) != 0ull) {
        return 0;
    }
    if (m_ld8(m, (uint32_t)owner64 + 0x224u) == 1u) {
        return 0; // Would call 0x01c64f90
    }
    if (m_ld32(m, comp_va + 0x9b4u) != 0u) {
        return 0; // Non-idle 0x017d1f10 path
    }
    static const uint32_t k_slot_offs[8] = {
        0x0bb0u, 0x0bb8u, 0x0bc0u,
        0x4a68u, 0x4a70u, 0x4a78u, 0x4a80u, 0x4a88u
    };
    for (uint32_t s = 0u; s < 8u; s++) {
        uint64_t sl64 = m_ld64(m, comp_va + k_slot_offs[s]);
        if (sl64 != 0ull) {
            if ((sl64 >> 32) != 0ull || m_ld8(m, (uint32_t)sl64 + 0xecu) != 0u) {
                return 0; // Pending equipment spawn/change (0x017f4180 -> 0x0106a370) -> keep serial!
            }
        }
    }
    return 1;
}

// Resolve first active (non-noop) component target PC for an actor in a given phase (used by [grp-prof]).
static uint32_t t12_actor_first_active_pc(const uint8_t *m, uint64_t actor, uint32_t phase) {
    if (actor == 0ull || (actor >> 32) != 0ull || phase > 3u) return 0u;
    uint32_t a32        = (uint32_t)actor;
    uint32_t list_va    = a32 + 0xc0u + (phase << 5);
    uint64_t sentinel   = (uint64_t)list_va + 0x08ull;
    uint64_t first_node = m_ld64(m, list_va + 0x10u);
    if (first_node == 0ull || (first_node >> 32) != 0ull || first_node == sentinel) {
        return 0u;
    }
    int64_t  off     = (int64_t)(int32_t)m_ld32(m, list_va + 0x1cu);
    uint64_t end_obj = sentinel - (uint64_t)off;
    uint64_t cur_obj = first_node - (uint64_t)off;
    uint32_t steps   = 0u;
    do {
        if (++steps > 32u || cur_obj == 0ull || (cur_obj >> 32) != 0ull) return 0u;
        uint64_t vtbl = m_ld64(m, (uint32_t)cur_obj);
        if (vtbl == 0ull || (vtbl >> 32) != 0ull) return 0u;
        uint64_t fn     = m_ld64(m, (uint32_t)vtbl);
        uint64_t target = fn;
        int      active = 1;
        if (__builtin_expect(fn == 0x01032490ull, 1)) {
            uint64_t comp = m_ld64(m, (uint32_t)cur_obj + 0x08u);
            uint64_t mptr = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            uint64_t madj = m_ld64(m, (uint32_t)cur_obj + 0x18u);
            uint64_t is_v = madj & 1ull;
            if (comp == 0ull || (is_v | mptr) == 0ull) {
                active = 0;
            } else {
                uint64_t this_ptr = comp + (uint64_t)((int64_t)madj >> 1);
                if (this_ptr == 0ull || (this_ptr >> 32) != 0ull) return 0u;
                if (is_v) {
                    uint64_t tvt = m_ld64(m, (uint32_t)this_ptr);
                    if (tvt == 0ull || (tvt >> 32) != 0ull) return 0u;
                    target = m_ld64(m, (uint32_t)(tvt + mptr));
                } else {
                    target = mptr;
                }
                if (target >= 0x010320e0ull && target <= 0x01032110ull && (target & 0xfull) == 0ull) {
                    uint32_t cph = (uint32_t)((target - 0x010320e0ull) >> 4);
                    uint64_t cvt = m_ld64(m, (uint32_t)this_ptr);
                    if (cvt == 0ull || (cvt >> 32) != 0ull) return 0u;
                    target = m_ld64(m, (uint32_t)cvt + 0x68u + (cph << 3));
                    if (target >= 0x0102a210ull && target <= 0x0102a240ull && (target & 0xfull) == 0ull) {
                        uint32_t aoff  = 0x68u + (uint32_t)((target - 0x0102a210ull) >> 1);
                        uint64_t owner = m_ld64(m, (uint32_t)this_ptr + 0x48u);
                        if (owner == 0ull || (owner >> 32) != 0ull) return 0u;
                        uint64_t avt   = m_ld64(m, (uint32_t)owner);
                        if (avt == 0ull || (avt >> 32) != 0ull) return 0u;
                        target = m_ld64(m, (uint32_t)avt + aoff);
                    }
                }
            }
        }
        if (active && !t12_p1_is_noop_ret_pc(target)) {
            return (uint32_t)target;
        }
        uint64_t link_va = cur_obj + (uint64_t)off;
        if (link_va == 0ull || (link_va >> 32) != 0ull) return 0u;
        uint64_t next_node = m_ld64(m, (uint32_t)link_va + 0x08u);
        if (next_node == 0ull || (next_node >> 32) != 0ull) return 0u;
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);
    return 0u;
}

// W29: Exact forensic safety guards for 0x017f95b0 (ItemEquipChildActor::calcPhase1) &
// 0x014dca10 (SyncAnimFieldActor::calcPhase1):
//   - 0x017f95b0: ldrb w8, [x0, #0x280]; cbz w8, init; ret -> 100% pure no-op when [x0+0x280] != 0!
//   - 0x014dca10: skips 0x010295b0 destroy iff (([x0+0x248] & 0x80) != 0 || [x0+0x275] == 0),
//                 and skips shared [0x1565070()->0xb8+0x6d0] write iff [x0+0x274] == 0 -> 100% pure no-op!
static inline int t12_p1_017f95b0_is_noop(const uint8_t *m, uint32_t this_va) {
    return (this_va != 0u && m_ld8(m, this_va + 0x280u) != 0u) ? 1 : 0;
}

static inline int t12_p1_014dca10_is_noop(const uint8_t *m, uint32_t this_va) {
    if (this_va == 0u) return 0;
    if ((m_ld32(m, this_va + 0x248u) & 0x80u) == 0u && m_ld8(m, this_va + 0x275u) != 0u) {
        return 0; // Would tail-call 0x010295b0 (destroy) -> keep serial
    }
    if (m_ld8(m, this_va + 0x274u) != 0u) {
        return 0; // Master sync actor writing shared [0x1565070()->0xb8 + 0x6d0] -> keep serial
    }
    return 1; // 100% pure no-op (0 writes, 0 calls, 0 locks)
}

// W30: Exact forensic safety guards for 0x01954ad0, 0x020806d0, and 0x020785b0:
//   - 0x01954ad0: calls 0x0194f210 (1-insn ret) + 0x01953ec0 (read-only ActorHandle::lock + RTTI check;
//                 only writes/destroys via 0x010295b0 iff [this+0x300]!=0 && [[this+0x300]+0x293]!=0 &&
//                 [[this+0x300]+0x2e9]==0) + optional 0x011995d0 iff [this+0x2ec]!=0 && [this+0x300]!=0.
//                 When cxa_guard [0x042dba78]&1!=0 and neither branch fires -> 100% pure no-op!
//   - 0x020806d0: ldr w8, [x0, #0x2a0]; orr w8, w8, #2; cmp w8, #6; b.ne ret ->
//                 100% pure 4-insn no-op when (([this+0x2a0] | 2) != 6)!
//   - 0x020785b0: b 0x020783e0 -> ldrsw x21, [x0, #0x28c]; cmn w21, #1; b.eq ret ->
//                 100% pure 3-insn no-op when [this+0x28c] == -1 (0xffffffff)!
// STILL STRICTLY SERIAL (NEVER UNLOCK):
//   - 0x020d37a0: calls generic 0x01069670 (StateMachine) + 0x020d3610 (non-atomic shared *(0x042d5028)+0x17d0 bitset)
//   - 0x015fcab0: calls 0x02f06900 (StateMachine) + arbitrary virtual [this+0xa10]->vfn_100()
static inline int t12_p1_01954ad0_is_noop(const uint8_t *m, uint32_t this_va) {
    if (this_va == 0u) return 0;
    uint32_t guard_va = m_ldp32(m, 0x042dba78u);
    if (guard_va == 0u || (m_ld8(m, guard_va) & 1u) == 0u) {
        return 0; // One-time cxa_guard init not yet complete -> keep serial
    }
    uint64_t p300 = m_ld64(m, this_va + 0x300u);
    if (p300 == 0ull) {
        return 1; // Skips both 0x010295b0 destroy and 0x011995d0 -> 100% pure no-op
    }
    if ((p300 >> 32) != 0ull) {
        return 0;
    }
    uint32_t p300_32 = (uint32_t)p300;
    if (m_ld8(m, p300_32 + 0x293u) != 0u && m_ld8(m, p300_32 + 0x2e9u) == 0u) {
        return 0; // Would write [this+0x2fc]=1 and call 0x010295b0 destroy -> keep serial
    }
    if (m_ld8(m, this_va + 0x2ecu) != 0u) {
        return 0; // Would call 0x011995d0 and clear [this+0x2ec] -> keep serial
    }
    return 1; // 0 writes, 0 locks, 0 destroys -> 100% pure no-op
}

static inline int t12_p1_020806d0_is_noop(const uint8_t *m, uint32_t this_va) {
    return (this_va != 0u && ((m_ld32(m, this_va + 0x2a0u) | 2u) != 6u)) ? 1 : 0;
}

static inline int t12_p1_020785b0_is_noop(const uint8_t *m, uint32_t this_va) {
    return (this_va != 0u && m_ld32(m, this_va + 0x28cu) == 0xffffffffu) ? 1 : 0;
}

static int t12_p1_actor_is_parallel_safe(const uint8_t *m, uint64_t actor,
                                         uint32_t *io_seen_npc_ids,
                                         int *out_is_heavy,
                                         uint32_t *out_reject_pc,
                                         uint32_t *out_reason) {
    *out_is_heavy  = 0;
    *out_reject_pc = 0u;
    *out_reason    = T12_P1_REJ_NONE;
    if (__builtin_expect(actor == 0ull || (actor >> 32) != 0ull, 0)) {
        *out_reason = T12_P1_REJ_MULTI;
        return 0;
    }
    uint32_t a32 = (uint32_t)actor;
    if ((m_ld32(m, a32 + 0x248u) & 0x2u) != 0u) {
        *out_reason = T12_P1_REJ_FLAG2;
        return 0;
    }
    if (m_ld8(m, a32 + 0x260u) != 0u) {
        *out_reject_pc = 0x01028da0u;
        *out_reason    = T12_P1_REJ_POST_CB;
        return 0; // Has Phase-1 post-callback 0x01028da0 -> keep serial
    }

    uint32_t list_va    = a32 + 0xe0u; // actor + 0xc0 + (1 << 5)
    uint64_t sentinel   = (uint64_t)list_va + 0x08ull;
    uint64_t first_node = m_ld64(m, list_va + 0x10u);
    if (first_node == 0ull || (first_node >> 32) != 0ull || first_node == sentinel) {
        *out_reason = T12_P1_REJ_EMPTY;
        return 0;
    }

    int64_t  off          = (int64_t)(int32_t)m_ld32(m, list_va + 0x1cu);
    uint64_t end_obj      = sentinel - (uint64_t)off;
    uint64_t cur_obj      = first_node - (uint64_t)off;
    uint32_t audited      = 0u;
    uint32_t steps        = 0u;
    uint32_t local_npc_bm = 0u;
    int      is_heavy     = 0;

    do {
        if (++steps > 32u || cur_obj == 0ull || (cur_obj >> 32) != 0ull) {
            *out_reason = T12_P1_REJ_MULTI;
            return 0;
        }
        uint64_t vtbl = m_ld64(m, (uint32_t)cur_obj);
        if (vtbl == 0ull || (vtbl >> 32) != 0ull) {
            *out_reason = T12_P1_REJ_MULTI;
            return 0;
        }
        uint64_t fn          = m_ld64(m, (uint32_t)vtbl);
        uint64_t target      = fn;
        uint64_t target_this = cur_obj;
        int      active      = 1;

        if (__builtin_expect(fn == 0x01032490ull, 1)) {
            uint64_t comp = m_ld64(m, (uint32_t)cur_obj + 0x08u);
            if (comp == 0ull) {
                active = 0;
            } else {
                uint64_t mptr    = m_ld64(m, (uint32_t)cur_obj + 0x10u);
                uint64_t madj    = m_ld64(m, (uint32_t)cur_obj + 0x18u);
                uint64_t is_virt = madj & 1ull;
                if ((is_virt | mptr) == 0ull) {
                    active = 0;
                } else {
                    uint64_t this_ptr = comp + (uint64_t)((int64_t)madj >> 1);
                    if (this_ptr == 0ull || (this_ptr >> 32) != 0ull) {
                        *out_reason = T12_P1_REJ_MULTI;
                        return 0;
                    }
                    target_this = this_ptr;
                    if (is_virt) {
                        uint64_t tvt = m_ld64(m, (uint32_t)this_ptr);
                        if (tvt == 0ull || (tvt >> 32) != 0ull) {
                            *out_reason = T12_P1_REJ_MULTI;
                            return 0;
                        }
                        target = m_ld64(m, (uint32_t)(tvt + mptr));
                    } else {
                        target = mptr;
                    }
                    if (target >= 0x010320e0ull && target <= 0x01032110ull &&
                        (target & 0xfull) == 0ull) {
                        uint32_t comp_phase = (uint32_t)((target - 0x010320e0ull) >> 4);
                        uint64_t comp_vtbl  = m_ld64(m, (uint32_t)this_ptr);
                        if (comp_vtbl == 0ull || (comp_vtbl >> 32) != 0ull) {
                            *out_reason = T12_P1_REJ_MULTI;
                            return 0;
                        }
                        target = m_ld64(m, (uint32_t)comp_vtbl + 0x68u + (comp_phase << 3));
                        if (target >= 0x0102a210ull && target <= 0x0102a240ull &&
                            (target & 0xfull) == 0ull) {
                            uint32_t actor_off = 0x68u + (uint32_t)((target - 0x0102a210ull) >> 1);
                            uint64_t owner     = m_ld64(m, (uint32_t)this_ptr + 0x48u);
                            if (owner == 0ull || (owner >> 32) != 0ull) {
                                *out_reason = T12_P1_REJ_MULTI;
                                return 0;
                            }
                            uint64_t act_vtbl  = m_ld64(m, (uint32_t)owner);
                            if (act_vtbl == 0ull || (act_vtbl >> 32) != 0ull) {
                                *out_reason = T12_P1_REJ_MULTI;
                                return 0;
                            }
                            target      = m_ld64(m, (uint32_t)act_vtbl + actor_off);
                            target_this = owner;
                        }
                    }
                }
            }
        }

        if (active) {
            if (t12_p1_is_audited_par_pc(target)) {
                audited++;
                if (target == 0x01bf66a0ull) {
                    is_heavy = 1;
                }
            } else if (target == 0x01bec1f0ull) {
                uint32_t nbit = 0u;
                if (!t12_p1_npc_is_parallel_safe(m, (uint32_t)target_this,
                                                 (*io_seen_npc_ids) | local_npc_bm, &nbit)) {
                    *out_reject_pc = 0x01bec1f0u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                local_npc_bm |= nbit;
                is_heavy      = 1;
                audited++;
            } else if (target == 0x01c64a00ull) {
                if (!t12_p1_equip_is_parallel_safe(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x01c64a00u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                audited++;
            } else if (target == 0x017f95b0ull) {
                if (!t12_p1_017f95b0_is_noop(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x017f95b0u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                // Pure 6-insn no-op when [this+0x280]!=0 -> safe alongside audited comps!
            } else if (target == 0x014dca10ull) {
                if (!t12_p1_014dca10_is_noop(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x014dca10u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                // Pure 10-insn no-op when non-destroying & non-master -> safe alongside audited comps!
            } else if (target == 0x01954ad0ull) {
                if (!t12_p1_01954ad0_is_noop(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x01954ad0u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                // Pure read-only no-op when cxa_guard init'd & non-destroying & [this+0x2ec]==0!
            } else if (target == 0x020806d0ull) {
                if (!t12_p1_020806d0_is_noop(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x020806d0u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                // Pure 4-insn no-op when (([this+0x2a0] | 2) != 6)!
            } else if (target == 0x020785b0ull) {
                if (!t12_p1_020785b0_is_noop(m, (uint32_t)target_this)) {
                    *out_reject_pc = 0x020785b0u;
                    *out_reason    = T12_P1_REJ_PC;
                    return 0;
                }
                // Pure 3-insn no-op when [this+0x28c] == -1!
            } else if (!t12_p1_is_noop_ret_pc(target)) {
                *out_reject_pc = (uint32_t)target;
                *out_reason    = T12_P1_REJ_PC;
                return 0;
            }
        }

        uint64_t link_va = cur_obj + (uint64_t)off;
        if (link_va == 0ull || (link_va >> 32) != 0ull) {
            *out_reason = T12_P1_REJ_MULTI;
            return 0;
        }
        uint64_t next_node = m_ld64(m, (uint32_t)link_va + 0x08u);
        if (next_node == 0ull || (next_node >> 32) != 0ull) {
            *out_reason = T12_P1_REJ_MULTI;
            return 0;
        }
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);

    if (audited > 0u) {
        *io_seen_npc_ids |= local_npc_bm;
        *out_is_heavy     = is_heavy;
        return 1;
    }
    *out_reason = T12_P1_REJ_NOOP;
    return 0;
}

// W27C/W28: Unified 2-core (Core 1 + Core 2) wave executor for:
//   kind=1: Phase-1 audited actors (Villagers + Fish + FieldObj, LPT heavy-first)
//   kind=2: Phase-2 grp ClothComponent fan-out
//   kind=3: Intra-hclWorld::step / PhiveCloth multi-instance Core-2 fan-out
static void t12_amc_exec_c2_wave(Cpu *c, int is_main) {
    uint32_t kind  = s_amc.c2_wave_kind;
    uint32_t count = s_amc.c2_wave_count;
    if (kind == 1u) {
        uint32_t ran = 0u;
        for (;;) {
            uint32_t idx = t12_host_fetch_add32(&s_amc.c2_wave_cursor, 1u);
            if (idx >= count) {
                break;
            }
            uint64_t actor = (uint64_t)s_amc.p1_par_actors[idx];
            t12_call_actor_exec_phase(c, actor, 1ull, 0x01049e1cull);
            ran++;
        }
        if (ran != 0u) {
            if (is_main) {
                t12_host_fetch_add32(&s_smp_prof.p1_par_c1, ran);
            } else {
                t12_host_fetch_add32(&s_smp_prof.p1_par_c2, ran);
            }
        }
    } else if (kind == 2u) {
        uint64_t arg1 = s_amc.c2_wave_arg1;
        for (;;) {
            uint32_t idx = t12_host_fetch_add32(&s_amc.c2_wave_cursor, 1u);
            if (idx >= count) {
                break;
            }
            c->x[0] = s_amc.c2_comp_this[idx];
            c->x[1] = arg1;
            t12_call(c, s_amc.c2_comp_target[idx], s_amc.c2_comp_lr[idx]);
        }
    } else if (kind == 3u) {
        void (*fn)(Cpu *, uint32_t, void *) = s_amc.c2_cloth_fn;
        void *user = s_amc.c2_cloth_user;
        uint32_t ran = 0u;
        for (;;) {
            uint32_t idx = t12_host_fetch_add32(&s_amc.c2_wave_cursor, 1u);
            if (idx >= count) {
                break;
            }
            fn(c, idx, user);
            ran++;
        }
        if (!is_main && ran != 0u) {
            t12_host_fetch_add32(&s_smp_prof.cloth_c2_insts, ran);
        }
    }
}

// Core 2 helper service loop: executes submitted Core-2 waves (Phase-1 actors or Phase-2 grp
// ClothComponents) until *stop_gen >= stop_target. Uses bounded 120 us read-only spin ->
// 2x yield -> Dekker-safe WiiuCond timedwait (ZERO infinite spin, ZERO priority inversion!).
static void t12_amc_c2_service_until(Cpu *c, uint32_t *seen_seq,
                                     const volatile uint32_t *stop_gen, uint32_t stop_target) {
    KThread *kt = kernel_current_thread();
    for (;;) {
        uint32_t cur_seq = s_amc.p1_seq;
        if (cur_seq == *seen_seq && (int32_t)(*stop_gen - stop_target) < 0) {
            // Fast 120 us read-only spin (lwz, zero lwarx bus traffic)
            uint64_t t0 = wiiu_time_ns();
            for (uint32_t chunk = 0u; chunk < 128u; chunk++) {
                for (uint32_t sp = 0u; sp < 512u; sp++) {
                    if (s_amc.p1_seq != *seen_seq || (int32_t)(*stop_gen - stop_target) >= 0) {
                        chunk = 128u;
                        break;
                    }
                    __asm__ __volatile__("" ::: "memory");
                }
                if (chunk >= 128u || (wiiu_time_ns() - t0) >= 120000ull) {
                    break;
                }
            }
        }

        cur_seq = t12_host_load_acq32(&s_amc.p1_seq);
        if (cur_seq != *seen_seq) {
            *seen_seq = cur_seq;
            t12_amc_exec_c2_wave(c, 0);
            t12_host_store_rel32(&s_amc.p1_done_seq, cur_seq);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if (__builtin_expect(t12_host_fetch_add32(&s_amc.p1_main_sleeping, 0u) != 0u, 0)) {
                t12_amc_ensure_go_init();
                wiiu_mutex_lock(s_amc.go_mtx);
                wiiu_cond_broadcast(s_amc.go_cv);
                wiiu_mutex_unlock(s_amc.go_mtx);
            }
            continue;
        }

        if ((int32_t)(t12_host_load_acq32(stop_gen) - stop_target) >= 0) {
            return;
        }

        for (uint32_t y = 0u; y < 2u; y++) {
            if (s_amc.p1_seq != *seen_seq || (int32_t)(*stop_gen - stop_target) >= 0) {
                break;
            }
            wiiu_thread_yield();
        }
        if (s_amc.p1_seq != *seen_seq || (int32_t)(*stop_gen - stop_target) >= 0) {
            continue;
        }

        t12_amc_ensure_go_init();
        wiiu_mutex_lock(s_amc.go_mtx);
        t12_host_fetch_add32(&s_amc.p1_c2_sleeping, 1u);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        while (t12_host_load_acq32(&s_amc.p1_seq) == *seen_seq &&
               (int32_t)(t12_host_load_acq32(stop_gen) - stop_target) < 0) {
            if (kt) kt->wait_kind = WAIT_CONDVAR;
            (void)wiiu_cond_timedwait_ns(s_amc.go_cv, s_amc.go_mtx, 50000000ull);
            if (kt) kt->wait_kind = WAIT_NONE;
        }
        t12_host_fetch_add32(&s_amc.p1_c2_sleeping, (uint32_t)-1);
        wiiu_mutex_unlock(s_amc.go_mtx);
    }
}

// Core 1 wave submit + participate + Dekker-safe join with Core 2 helper.
static void t12_amc_run_c2_wave(Cpu *c, uint32_t kind, uint32_t count, uint64_t arg1) {
    s_amc.c2_wave_kind   = kind;
    s_amc.c2_wave_count  = count;
    s_amc.c2_wave_arg1   = arg1;
    s_amc.c2_wave_cursor = 0u;

    uint32_t new_seq = s_amc.p1_seq + 1u;
    t12_host_store_rel32(&s_amc.p1_seq, new_seq);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(t12_host_fetch_add32(&s_amc.p1_c2_sleeping, 0u) != 0u, 0)) {
        t12_amc_ensure_go_init();
        wiiu_mutex_lock(s_amc.go_mtx);
        wiiu_cond_broadcast(s_amc.go_cv);
        wiiu_mutex_unlock(s_amc.go_mtx);
    }

    // Core 1 drains alongside Core 2 so even if Core 2 is momentarily preempted by audio,
    // all items still finish promptly!
    t12_amc_exec_c2_wave(c, 1);

    // Wait for Core 2 to finish its last claimed item (200 us read-only spin -> 2x yield -> condvar)
    if (t12_host_load_acq32(&s_amc.p1_done_seq) == new_seq) {
        return;
    }
    for (uint32_t i = 0u; i < 400u; i++) {
        if (s_amc.p1_done_seq == new_seq) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return;
        }
        __asm__ __volatile__("" ::: "memory");
    }
    uint64_t t0 = wiiu_time_ns();
    for (uint32_t chunk = 0u; chunk < 256u; chunk++) {
        for (uint32_t sp = 0u; sp < 512u; sp++) {
            if (s_amc.p1_done_seq == new_seq) {
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                return;
            }
            __asm__ __volatile__("" ::: "memory");
        }
        if ((wiiu_time_ns() - t0) >= 200000ull) {
            break;
        }
    }
    for (uint32_t y = 0u; y < 2u; y++) {
        if (s_amc.p1_done_seq == new_seq) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            return;
        }
        wiiu_thread_yield();
    }

    t12_amc_ensure_go_init();
    wiiu_mutex_lock(s_amc.go_mtx);
    t12_host_fetch_add32(&s_amc.p1_main_sleeping, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    KThread *kt = kernel_current_thread();
    while (t12_host_load_acq32(&s_amc.p1_done_seq) != new_seq) {
        if (kt) kt->wait_kind = WAIT_CONDVAR;
        (void)wiiu_cond_timedwait_ns(s_amc.go_cv, s_amc.go_mtx, 50000000ull);
        if (kt) kt->wait_kind = WAIT_NONE;
    }
    t12_host_fetch_add32(&s_amc.p1_main_sleeping, (uint32_t)-1);
    wiiu_mutex_unlock(s_amc.go_mtx);
}

static inline void t12_amc_signal_grp_done(uint32_t run_id) {
    t12_host_store_rel32(&s_amc.grp_done_gen, run_id);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(t12_host_fetch_add32(&s_amc.p1_c2_sleeping, 0u) != 0u, 0)) {
        t12_amc_ensure_go_init();
        wiiu_mutex_lock(s_amc.go_mtx);
        wiiu_cond_broadcast(s_amc.go_cv);
        wiiu_mutex_unlock(s_amc.go_mtx);
    }
}

// Exported strongly to override weak stub in game_hot_hle_t10.c:
// Fans out >= 2 consecutive ClothComponent::calcPhase2 (0x01030fe0 / 0x010317f0) components
// inside a Phase-2 sz<=1 (grp) actor across Core 1 + idle Core 2.
uint32_t t12_amc_try_fanout_p2_cloth(Cpu *c,
                                     const uint64_t *this_ptrs,
                                     const uint64_t *targets,
                                     const uint64_t *ret_lrs,
                                     uint64_t arg1,
                                     uint32_t count) {
    if (count >= 2u && count <= T12_AMC_C2_COMP_MAX) {
        uint32_t sl = s_amc.grp_c2_cur_slot;
        if (sl < 64u) {
            s_amc.grp_c2_hit_mask |= (1ull << sl);
        }
    }
    if (__builtin_expect(g_t12_amc_grp_p2_cpu != c || count < 2u ||
                         count > T12_AMC_C2_COMP_MAX || s_amc.c2_helper_active == 0u, 0)) {
        return 0u;
    }
    // Clear gate while running wave so nested component calls cannot re-enter fan-out.
    g_t12_amc_grp_p2_cpu = NULL;
    for (uint32_t i = 0u; i < count; i++) {
        s_amc.c2_comp_this[i]   = this_ptrs[i];
        s_amc.c2_comp_target[i] = targets[i];
        s_amc.c2_comp_lr[i]     = ret_lrs[i];
    }
    t12_amc_run_c2_wave(c, 2u, count, arg1);
    g_t12_amc_grp_p2_cpu = c;
    return 1u;
}

static inline uint32_t t12_read_hk_tls_router(const Cpu *c) {
    if (c == NULL || c->tpidrro == 0ull) {
        return 0u;
    }
    const uint8_t *m = c->mem;
    uint32_t key_ptr = m_ldp32(m, 0x043276f8u);
    if (key_ptr == 0u) {
        return 0u;
    }
    uint32_t tp = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    if (tp == 0u) {
        return 0u;
    }
    uint32_t slot = m_ld32(m, 0x04aa4094u);
    uint32_t arr  = m_ldp32(m, tp + 0x80u + (slot << 3));
    if (arr == 0u) {
        return 0u;
    }
    uint16_t key = m_ld16(m, key_ptr);
    return m_ldp32(m, arr + ((uint32_t)key << 3));
}

// W28/W29: Exported strongly to override weak stubs in game_hot_hle_t17_cloth.c & t23_phive.c.
// Returns 1 iff Core 1 is currently inside a Phase-2 OR Phase-3 grp (sz<=1) actor while Core 2
// is idling in t12_amc_c2_service_until ready to step Havok cloth instances concurrently.
uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    if (g_t12_amc_grp_p2_cpu != c || s_amc.c2_helper_active == 0u) {
        return 0u;
    }
    if (c->tpidrro != 0ull) {
        uint32_t c1_r = t12_read_hk_tls_router(c);
        uint32_t c2_r = t12_host_load_acq32(&s_amc.c2_hk_tls_router);
        if (c1_r == 0u || c2_r == 0u || c1_r == c2_r) {
            s_smp_prof.cloth_can_notls++;
            return 0u;
        }
    }
    s_smp_prof.cloth_can_ok++;
    return 1u;
}

// W28: Fans out `count` (>= 2) independent cloth instances inside hclWorld::step / PhiveCloth
// across Core 1 + idle Core 2, with a hard Dekker-safe join barrier before returning.
uint32_t t12_amc_try_fanout_cloth_insts(Cpu *c,
                                        uint32_t count,
                                        void (*fn)(Cpu *c, uint32_t idx, void *user),
                                        void *user) {
    if (count >= 2u && fn != NULL) {
        uint32_t sl = s_amc.grp_c2_cur_slot;
        if (sl < 64u) {
            s_amc.grp_c2_hit_mask |= (1ull << sl);
        }
    }
    if (__builtin_expect(g_t12_amc_grp_p2_cpu != c || count < 2u ||
                         s_amc.c2_helper_active == 0u || fn == NULL, 0)) {
        return 0u;
    }
    // Clear gate while running wave so nested cloth calls cannot re-enter fan-out.
    g_t12_amc_grp_p2_cpu = NULL;
    s_amc.c2_cloth_fn    = fn;
    s_amc.c2_cloth_user  = user;
    s_smp_prof.cloth_tot_insts += count;
    t12_amc_run_c2_wave(c, 3u, count, 0ull);
    s_amc.c2_cloth_fn    = NULL;
    s_amc.c2_cloth_user  = NULL;
    g_t12_amc_grp_p2_cpu = c;
    return 1u;
}

static void t12_amc_run_phase0(Cpu *c, uint32_t self, int is_main, uint32_t raw_core) {
    uint8_t *m     = c->mem;
    int32_t  count = (int32_t)m_ld32(m, self + 0x260u);
    if (count >= 1) {
        uint64_t arr = m_ld64(m, self + 0x268u);
        if (is_main) {
            for (;;) {
                // W25/W27C: Host-atomic cursor_p0 (zero guest ldx32/stx32 overhead per claim),
                // Core 1 claims 4 -> 2 -> 1 so it never hoards a heavy tail ahead of Core 2/0.
                int32_t  peek  = (int32_t)s_amc.cursor_p0;
                int32_t  rem   = count - peek;
                uint32_t batch = (rem > 48) ? 4u : ((rem > 16) ? 2u : 1u);
                uint32_t base  = t12_host_fetch_add32(&s_amc.cursor_p0, batch);
                if ((int32_t)base >= count) {
                    break;
                }
                uint32_t end = base + batch;
                if ((int32_t)end > count) {
                    end = (uint32_t)count;
                }
                for (uint32_t i = base; i < end; i++) {
                    uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)i << 3)));
                    t12_call_actor_exec_phase(c, actor, 0ull, 0x0104a168ull);
                }
            }
        } else {
            // W27C: GX2-Aware Core-0 Claim Guard! If AcnhGx2Owner (prio 10) is replaying on
            // Core 0, exit the claim loop BEFORE claiming a new actor and go straight to
            // t12_amc_bar so Core 1 + Core 2 drain the remaining actors with zero 4.6 ms stall!
            for (;;) {
                if (__builtin_expect(raw_core == 0u && g_gx2_replaying != 0u, 0)) {
                    break;
                }
                int32_t  peek  = (int32_t)s_amc.cursor_p0;
                uint32_t batch = (raw_core == 0u)
                    ? 1u
                    : ((count - peek > 32) ? 4u : 1u);
                uint32_t base  = t12_host_fetch_add32(&s_amc.cursor_p0, batch);
                if ((int32_t)base >= count) {
                    break;
                }
                uint32_t end = base + batch;
                if ((int32_t)end > count) {
                    end = (uint32_t)count;
                }
                for (uint32_t i = base; i < end; i++) {
                    uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)i << 3)));
                    t12_call_actor_exec_phase(c, actor, 0ull, 0x0104a168ull);
                }
            }
        }
    }
    t12_amc_bar(is_main, m, self + 0x25cu, (uint32_t)(count > 0 ? count : 0));
}

// Returns 1 iff a Core-0 worker parked early via t12_fast_barrier_leave during GX2 replay.
static int t12_amc_run_grouped_phase(Cpu *c, uint64_t phase,
                                     volatile uint32_t *cursors,
                                     volatile uint32_t *ranges,
                                     const uint32_t *heavy_ends,
                                     const uint32_t *order,
                                     uint32_t *heavy_ht,
                                     int is_main, uint32_t raw_core,
                                     int is_c2_helper, uint32_t *c2_seen_seq,
                                     uint32_t *io_grp_runs,
                                     uint8_t *opt_m, uint32_t opt_phase_va, uint32_t opt_phase_val) {
    uint8_t *m               = c->mem;
    uint32_t ng              = s_amc.num_groups;
    uint64_t arr             = s_amc.arr;
    uint32_t use_lpt         = s_amc.use_lpt;
    int      can_gx2_leave   = (!is_main && !is_c2_helper && raw_core == 0u);
    int      had_small       = 0;

    for (uint32_t g = 0u; g < ng; g++) {
        uint32_t start = s_amc.groups[g].start;
        uint32_t end   = s_amc.groups[g].end;
        uint32_t sz    = end - start;

        if (sz <= 1u) {
            // Wave 23/27C/29: Consecutive single-actor groups (sz == 1) coalesce and run directly
            // on Core 1 (prio 14, 2 MiB L2, never preempted by GX2) with ZERO intermediate barriers.
            // In BOTH Phase 2 AND Phase 3 (where ModelComponent::calcPhase3 -> ClothComponent::calcCloth
            // -> PhiveCloth -> hclWorld::step runs!), Core 2 (is_c2_helper) services cloth fan-out waves
            // inside any sz==1 actor while Core 0 skips straight to the next barrier (or leaves on GX2).
            uint32_t g_last = g;
            while (g_last + 1u < ng &&
                   (s_amc.groups[g_last + 1u].end - s_amc.groups[g_last + 1u].start) <= 1u) {
                g_last++;
            }
#if T12_PHASE_TIMERS
            if (is_main) {
                g_acnh_phase_timers.grp_runs++;
            }
#endif
            uint32_t slot   = (*io_grp_runs)++;
            int      use_c2 = ((phase == 2ull || phase == 3ull) &&
                               s_amc.c2_helper_active != 0u &&
                               slot < 64u &&
                               ((s_amc.grp_c2_enable_mask >> slot) & 1ull) != 0ull) ? 1 : 0;
            if (use_c2) {
                uint32_t run_id = s_amc.grp_base_id + slot + 1u;
                if (is_main) {
#if T12_PHASE_TIMERS
                    const uint64_t ph_t0 = wiiu_time_ns();
#endif
                    s_amc.grp_c2_cur_slot = slot;
                    g_t12_amc_grp_p2_cpu  = c;
                    for (uint32_t gg = g; gg <= g_last; gg++) {
                        uint32_t gs = s_amc.groups[gg].start;
                        uint32_t ge = s_amc.groups[gg].end;
                        for (uint32_t i = gs; i < ge; i++) {
                            uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)i << 3)));
                            uint64_t gt0   = wiiu_time_ns();
                            t12_call_actor_exec_phase(c, actor, phase, 0x0104a128ull);
                            uint64_t gdt   = wiiu_time_ns() - gt0;
                            uint32_t gvt   = (actor != 0ull && (actor >> 32) == 0ull) ? m_ldp32(m, (uint32_t)actor) : 0u;
                            uint32_t gpc   = t12_actor_first_active_pc(m, actor, (uint32_t)phase);
                            t12_prof_record_grp((uint32_t)phase, gvt, gpc, gdt);
                        }
                    }
                    g_t12_amc_grp_p2_cpu  = NULL;
                    s_amc.grp_c2_cur_slot = ~0u;
                    t12_amc_signal_grp_done(run_id);
#if T12_PHASE_TIMERS
                    acnh_phase_acc(ACNH_PH_GRP, wiiu_time_ns() - ph_t0);
                    g_acnh_phase_timers.grp_claims++;
#endif
                } else if (is_c2_helper) {
                    if (__builtin_expect(t12_host_load_acq32(&s_amc.c2_hk_tls_router) == 0u, 0)) {
                        uint32_t hk_r = t12_read_hk_tls_router(c);
                        if (hk_r != 0u) {
                            t12_host_store_rel32(&s_amc.c2_hk_tls_router, hk_r);
                        }
                    }
                    t12_amc_c2_service_until(c, c2_seen_seq, &s_amc.grp_done_gen, run_id);
                }
            } else if (is_main) {
#if T12_PHASE_TIMERS
                const uint64_t ph_t0 = wiiu_time_ns();
#endif
                s_amc.grp_c2_cur_slot = slot;
                for (uint32_t gg = g; gg <= g_last; gg++) {
                    uint32_t gs = s_amc.groups[gg].start;
                    uint32_t ge = s_amc.groups[gg].end;
                    for (uint32_t i = gs; i < ge; i++) {
                        uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)i << 3)));
                        uint64_t gt0   = wiiu_time_ns();
                        t12_call_actor_exec_phase(c, actor, phase, 0x0104a128ull);
                        uint64_t gdt   = wiiu_time_ns() - gt0;
                        if (phase == 2ull || phase == 3ull) {
                            uint32_t gvt = (actor != 0ull && (actor >> 32) == 0ull) ? m_ldp32(m, (uint32_t)actor) : 0u;
                            uint32_t gpc = t12_actor_first_active_pc(m, actor, (uint32_t)phase);
                            t12_prof_record_grp((uint32_t)phase, gvt, gpc, gdt);
                        }
                    }
                }
                s_amc.grp_c2_cur_slot = ~0u;
#if T12_PHASE_TIMERS
                acnh_phase_acc(ACNH_PH_GRP, wiiu_time_ns() - ph_t0);
                g_acnh_phase_timers.grp_claims++;
#endif
            }
            had_small = 1;
            g = g_last;
            continue;
        }

        if (had_small) {
            if (__builtin_expect(can_gx2_leave && g_gx2_replaying != 0u, 0)) {
                t12_fast_barrier_leave(&s_amc.barrier, NULL, 0u, 0u);
                return 1;
            }
            t12_amc_bar(is_main, NULL, 0u, 0u);
            had_small = 0;
        }

        if (__builtin_expect(use_lpt != 0u, 1)) {
            // Wave 25/27C: Double-Ended Heavy-First (LPT) claiming on packed range (front<<16)|back!
            //   - Core 1 (main) & Core 2 (dedicated worker) claim from FRONT (heaviest-first).
            //   - Core 0 (GX2-shared) claims 1 at a time from BACK (light actors) AND checks
            //     g_gx2_replaying != 0u BEFORE every claim: if GX2 replay is active on Core 0,
            //     Core 0 leaves cleanly via t12_fast_barrier_leave (expected 3 -> 2) so Core 1
            //     and Core 2 drain ALL remaining groups with ZERO 4.6 ms preemption tail!
            volatile uint32_t *rangep = &ranges[g];
            uint32_t           h_end  = heavy_ends[g];

            if (raw_core == 0u) {
                for (;;) {
                    if (__builtin_expect(g_gx2_replaying != 0u, 0)) {
                        if (can_gx2_leave) {
                            t12_fast_barrier_leave(&s_amc.barrier,
                                                   (g + 1u < ng) ? NULL : opt_m,
                                                   opt_phase_va, opt_phase_val);
                            return 1;
                        }
                        break;
                    }
                    uint32_t cur = *rangep;
                    uint32_t idx = 0u;
                    int      done = 0;
                    for (;;) {
                        uint32_t f = cur >> 16;
                        uint32_t b = cur & 0xffffu;
                        if (f >= b) {
                            done = 1;
                            break;
                        }
                        uint32_t nb  = b - 1u;
                        uint32_t des = (f << 16) | nb;
                        uint32_t got = t12_host_cas32_val(rangep, cur, des);
                        if (__builtin_expect(got == cur, 1)) {
                            idx = nb;
                            break;
                        }
                        cur = got;
                    }
                    if (done) {
                        break;
                    }
                    uint32_t actor_va = order[idx];
                    uint64_t at0      = wiiu_time_ns();
                    t12_call_actor_exec_phase(c, (uint64_t)actor_va, phase, 0x0104a128ull);
                    t12_heavy_record(heavy_ht, actor_va, wiiu_time_ns() - at0, idx < h_end);
                }
            } else {
                for (;;) {
                    uint32_t cur  = *rangep;
                    uint32_t base = 0u;
                    uint32_t stop = 0u;
                    int      done = 0;
                    for (;;) {
                        uint32_t f = cur >> 16;
                        uint32_t b = cur & 0xffffu;
                        if (f >= b) {
                            done = 1;
                            break;
                        }
                        uint32_t rem   = b - f;
                        uint32_t batch = 1u;
                        if (f >= h_end) {
                            if (!is_main) {
                                if (rem > 32u) {
                                    batch = 4u;
                                } else if (rem > 12u) {
                                    batch = 2u;
                                }
                            } else if (rem > 24u) {
                                batch = 2u;
                            }
                        }
                        if (batch > rem) {
                            batch = rem;
                        }
                        uint32_t nf  = f + batch;
                        uint32_t des = (nf << 16) | b;
                        uint32_t got = t12_host_cas32_val(rangep, cur, des);
                        if (__builtin_expect(got == cur, 1)) {
                            base = f;
                            stop = nf;
                            break;
                        }
                        cur = got;
                    }
                    if (done) {
                        break;
                    }
                    for (uint32_t i = base; i < stop; i++) {
                        uint32_t actor_va = order[i];
                        uint64_t at0      = wiiu_time_ns();
                        t12_call_actor_exec_phase(c, (uint64_t)actor_va, phase, 0x0104a128ull);
                        t12_heavy_record(heavy_ht, actor_va, wiiu_time_ns() - at0, i < h_end);
                    }
                }
            }
        } else {
            // Fallback for ultra-large count > T12_AMC_MAX_ACTORS (2048): front-only host-atomic cursor
            volatile uint32_t *curp = &cursors[g];
            uint32_t wbatch;
            if (sz < 16u) {
                wbatch = 1u;
            } else if (sz < 48u) {
                wbatch = 2u;
            } else {
                wbatch = 4u;
            }
            uint32_t cap_b = is_main ? ((wbatch > 2u) ? 2u : wbatch) : wbatch;

            for (;;) {
                if (__builtin_expect(raw_core == 0u && g_gx2_replaying != 0u, 0)) {
                    if (can_gx2_leave) {
                        t12_fast_barrier_leave(&s_amc.barrier,
                                               (g + 1u < ng) ? NULL : opt_m,
                                               opt_phase_va, opt_phase_val);
                        return 1;
                    }
                    break;
                }
                uint32_t batch = 1u;
                if (cap_b > 1u && raw_core != 0u) {
                    uint32_t peek = *curp;
                    if (peek < end && (end - peek) > 16u) {
                        batch = cap_b;
                    }
                }
                uint32_t base = t12_host_fetch_add32(curp, batch);
                if (base >= end) {
                    break;
                }
                uint32_t stop = base + batch;
                if (stop > end) {
                    stop = end;
                }
                for (uint32_t i = base; i < stop; i++) {
                    uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)i << 3)));
                    t12_call_actor_exec_phase(c, actor, phase, 0x0104a128ull);
                }
            }
        }

        // End of sz >= 2 group: ONE generation barrier (if another group follows; last group shares end-of-phase barrier)
        if (g + 1u < ng) {
            if (__builtin_expect(can_gx2_leave && g_gx2_replaying != 0u, 0)) {
                t12_fast_barrier_leave(&s_amc.barrier, NULL, 0u, 0u);
                return 1;
            }
            t12_amc_bar(is_main, NULL, 0u, 0u);
        }
    }

    // End-of-phase barrier (for Phase 2, last arriver also stores self+0x270 = 3u before releasing!)
    if (__builtin_expect(can_gx2_leave && g_gx2_replaying != 0u, 0)) {
        t12_fast_barrier_leave(&s_amc.barrier, opt_m, opt_phase_va, opt_phase_val);
        return 1;
    }
    t12_amc_bar(is_main, opt_m, opt_phase_va, opt_phase_val);
    return 0;
}

static void t12_amc_run_orig_prio_loop(Cpu *c, uint32_t self, uint64_t phase) {
    static const uint32_t k_other_a[3] = { 2u, 2u, 1u };
    static const uint32_t k_other_b[3] = { 1u, 0u, 0u };
    uint8_t *m       = c->mem;
    uint32_t core_id = t12_get_sead_core_id(c, 0x01049fd4ull);
    int32_t  count   = (int32_t)m_ld32(m, self + 0x260u);
    uint32_t idx     = t12_atomic_fetch_add32(c, self + 0x25cu, 1u);

    if (count >= 1) {
        int32_t limit = count + 2;
        if (limit > (int32_t)idx) {
            int32_t  last_idx = count - 1;
            int32_t  cur_prio = -1;
            uint32_t oa = (core_id <= 2u) ? k_other_a[core_id] : 0u;
            uint32_t ob = (core_id <= 2u) ? k_other_b[core_id] : 0u;

            do {
                uint64_t arr   = m_ld64(m, self + 0x268u);
                int64_t  pick  = (count > (int32_t)idx) ? (int64_t)(int32_t)idx : (int64_t)last_idx;
                uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)pick << 3)));
                int32_t  prio  = (int32_t)m_ld32(m, (uint32_t)actor + 0x24cu);

                if (prio != cur_prio) {
                    uint32_t my_slot = (uint32_t)((int64_t)self + 0x250LL + ((int64_t)(int32_t)core_id << 2));
                    m_st32(m, my_slot, (uint32_t)prio);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);

                    uint8_t lagging;
                    do {
                        int32_t  b_idx = (int32_t)m_ld32(m, self + 0x278u);
                        uint64_t b_va  = ((uint32_t)b_idx < 2u)
                            ? ((uint64_t)self + 0x280ull + (uint64_t)((int64_t)b_idx * 0x48LL))
                            : ((uint64_t)self + 0x280ull);
                        t12_barrier_wait(c, b_va);

                        int32_t pa = (int32_t)m_ld32(m, self + 0x250u + (oa << 2));
                        int32_t pb = (int32_t)m_ld32(m, self + 0x250u + (ob << 2));
                        lagging = (uint8_t)((pa < prio) | (pb < prio));

                        b_idx = (int32_t)m_ld32(m, self + 0x278u);
                        b_va  = ((uint32_t)b_idx < 2u)
                            ? ((uint64_t)self + 0x280ull + (uint64_t)((int64_t)b_idx * 0x48LL))
                            : ((uint64_t)self + 0x280ull);
                        t12_barrier_wait(c, b_va);
                    } while (lagging != 0u);

                    cur_prio = prio;
                }

                if (count > (int32_t)idx) {
                    t12_call_actor_exec_phase(c, actor, phase, 0x0104a128ull);
                }
                idx = t12_atomic_fetch_add32(c, self + 0x25cu, 1u);
            } while (limit > (int32_t)idx);
        }
    }

    uint32_t my_slot = (uint32_t)((int64_t)self + 0x250LL + ((int64_t)(int32_t)core_id << 2));
    m_st32(m, my_slot, 0x7fffffffu);
}

static void t12_amc_run_phase23(Cpu *c, uint32_t self, int is_main,
                                uint32_t raw_core, int is_c2_helper, uint32_t *c2_seen_seq) {
    uint8_t *m = c->mem;
    if (__builtin_expect(s_amc.use_groups != 0u, 1)) {
        uint32_t grp_runs = 0u;
        if (t12_amc_run_grouped_phase(c, 2ull, s_amc.cursor_p2, s_amc.range_p2,
                                      s_amc.heavy_end_p2, s_amc.order_p2, s_amc.heavy_p2,
                                      is_main, raw_core, is_c2_helper, c2_seen_seq, &grp_runs,
                                      m, self + 0x270u, 3u) != 0) {
            return;
        }
        (void)t12_amc_run_grouped_phase(c, 3ull, s_amc.cursor_p3, s_amc.range_p3,
                                        s_amc.heavy_end_p3, s_amc.order_p3, s_amc.heavy_p3,
                                        is_main, raw_core, is_c2_helper, c2_seen_seq, &grp_runs,
                                        NULL, 0u, 0u);
    } else {
        t12_amc_run_orig_prio_loop(c, self, 2ull);
        t12_amc_bar(is_main, NULL, 0u, 0u);
        if (is_main) {
            t12_barrier_reset(c, (uint64_t)self + 0x280ull, 0x010d3f20ull);
            t12_barrier_reset(c, (uint64_t)self + 0x2c8ull, 0x01049d1cull);
            m_st32(m, self + 0x270u, 3u);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            m_st32(m, self + 0x258u, 0xffffffffu);
            m_st64(m, self + 0x250u, 0xffffffffffffffffull);
            m_st32(m, self + 0x25cu, 0u);
        }
        t12_amc_bar(is_main, NULL, 0u, 0u);
        t12_amc_run_orig_prio_loop(c, self, 3ull);
        t12_amc_bar(is_main, NULL, 0u, 0u);
    }
}
#endif

ACNH_HOT void hle_game_01049f90(Cpu *c) {
    static const uint32_t k_other_a[3] = { 2u, 2u, 1u }; // rodata 0x039d6f90
    static const uint32_t k_other_b[3] = { 1u, 0u, 0u }; // rodata 0x039d6fa8

    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20/27C 1-shot worker entry: ActorCalcSub0 / ActorCalcSub1 enter here ONCE at Phase 0:
    //   - Phase 0 (3-core, Core 0 breaks immediately if g_gx2_replaying != 0)
    //   - Phase 1: Core 0 sleeps cleanly on Phase2_Go (100% free for GX2!), while Core 2
    //     (first raw_core != 0u worker) services audited disjoint Phase-1 actor sub-waves!
    //   - Phase 2 -> fast barrier -> Phase 3 -> fast barrier (Core 0 leaves cleanly if GX2
    //     replay begins; Core 2 services Phase-2 sz<=1 ClothComponent fan-out!).
    if (__builtin_expect(t12_host_load_acq32(&s_amc.active_self) == self, 1)) {
        uint32_t my_frame     = s_amc.frame_id;
        uint32_t c2_seen_seq  = s_amc.p1_seq;
        uint32_t raw_core     = (uint32_t)wiiu_current_core();
        int      is_c2_helper = (raw_core != 0u &&
                                 t12_host_cas32_val(&s_amc.c2_helper_active, 0u, 1u) == 0u) ? 1 : 0;
        if (is_c2_helper) {
            t12_host_store_rel32(&s_amc.c2_hk_tls_router, t12_read_hk_tls_router(c));
        }

        t12_amc_run_phase0(c, self, 0, raw_core);
        if (is_c2_helper) {
            t12_amc_c2_service_until(c, &c2_seen_seq, &s_amc.go_gen, my_frame);
        } else {
            t12_amc_wait_phase2_go(my_frame);
        }
        t12_amc_run_phase23(c, self, 0, raw_core, is_c2_helper, &c2_seen_seq);
        c->x[0] = 0ull;
        return;
    }
#endif

    uint32_t core_id = t12_get_sead_core_id(c, 0x01049fd4ull);
    int32_t  count   = (int32_t)m_ld32(m, self + 0x260u);
    int64_t  phase   = (int64_t)(int32_t)m_ld32(m, self + 0x270u);

    uint32_t idx = t12_atomic_fetch_add32(c, self + 0x25cu, 1u);

    if (count >= 1) {
        int32_t limit = count + 2;
        if (limit > (int32_t)idx) {
            if ((uint32_t)phase == 0u) {
                do {
                    if (count > (int32_t)idx) {
                        uint64_t arr   = m_ld64(m, self + 0x268u);
                        uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)(int64_t)(int32_t)idx << 3)));
                        t12_call_actor_exec_phase(c, actor, 0ull, 0x0104a168ull);
                    }
                    idx = t12_atomic_fetch_add32(c, self + 0x25cu, 1u);
                } while (limit > (int32_t)idx);
            } else {
                int32_t last_idx = count - 1;
                int32_t cur_prio = -1;
                uint32_t oa = (core_id <= 2u) ? k_other_a[core_id] : 0u;
                uint32_t ob = (core_id <= 2u) ? k_other_b[core_id] : 0u;

                do {
                    uint64_t arr   = m_ld64(m, self + 0x268u);
                    int64_t  pick  = (count > (int32_t)idx) ? (int64_t)(int32_t)idx : (int64_t)last_idx;
                    uint64_t actor = m_ld64(m, (uint32_t)(arr + ((uint64_t)pick << 3)));
                    int32_t  prio  = (int32_t)m_ld32(m, (uint32_t)actor + 0x24cu);

                    if (prio != cur_prio) {
                        uint32_t my_slot = (uint32_t)((int64_t)self + 0x250LL + ((int64_t)(int32_t)core_id << 2));
                        m_st32(m, my_slot, (uint32_t)prio);
                        __atomic_thread_fence(__ATOMIC_SEQ_CST);

                        uint8_t lagging;
                        do {
                            int32_t  b_idx = (int32_t)m_ld32(m, self + 0x278u);
                            uint64_t b_va  = ((uint32_t)b_idx < 2u)
                                ? ((uint64_t)self + 0x280ull + (uint64_t)((int64_t)b_idx * 0x48LL))
                                : ((uint64_t)self + 0x280ull);
                            t12_barrier_wait(c, b_va);

                            int32_t pa = (int32_t)m_ld32(m, self + 0x250u + (oa << 2));
                            int32_t pb = (int32_t)m_ld32(m, self + 0x250u + (ob << 2));
                            lagging = (uint8_t)((pa < prio) | (pb < prio));

                            b_idx = (int32_t)m_ld32(m, self + 0x278u);
                            b_va  = ((uint32_t)b_idx < 2u)
                                ? ((uint64_t)self + 0x280ull + (uint64_t)((int64_t)b_idx * 0x48LL))
                                : ((uint64_t)self + 0x280ull);
                            t12_barrier_wait(c, b_va);
                        } while (lagging != 0u);

                        cur_prio = prio;
                    }

                    if (count > (int32_t)idx) {
                        t12_call_actor_exec_phase(c, actor, (uint64_t)phase, 0x0104a128ull);
                    }
                    idx = t12_atomic_fetch_add32(c, self + 0x25cu, 1u);
                } while (limit > (int32_t)idx);
            }
        }
    }

    uint32_t my_slot = (uint32_t)((int64_t)self + 0x250LL + ((int64_t)(int32_t)core_id << 2));
    m_st32(m, my_slot, 0x7fffffffu);

    uint64_t end_b = ((uint32_t)phase < 4u)
        ? ((uint64_t)self + 0x330ull + (uint64_t)(phase * 0x48LL))
        : ((uint64_t)self + 0x330ull);
    c->x[0] = (uint64_t)t12_barrier_wait(c, end_b);
}

// ============================================================================
// 17. 0x01049cd0: ActorMultiCalc::calc (170L, 1.88% self)
//     Wave 20: 3-Core Parallel Phase 0/2/3 + Pre-Scanned Priority Groups +
//              Spin-First Generation Barrier + 1-Shot Worker Kick (6 -> 2 kicks!)
// ============================================================================

static inline void t12_actor_multi_submit_pair(Cpu *c, uint32_t self, uint32_t desc_va,
                                               uint64_t vtbl_str,
                                               uint64_t lr_a, uint64_t lr_b) {
    uint8_t *m = c->mem;

    // Worker A: self + 0x1f8 -> *(u64*)(self + 0x240)
    m_st32(m, desc_va + 0x00u, 1u);
    m_st64(m, desc_va + 0x08u, (uint64_t)self + 0x1f8ull);
    m_st64(m, desc_va + 0x10u, 0ull);
    m_st64(m, desc_va + 0x18u, 0ull);
    m_st64(m, desc_va + 0x20u, 0ull);
    m_st64(m, desc_va + 0x28u, vtbl_str);
    m_st64(m, desc_va + 0x30u, 0x03973e4eull); // "ActorMultiCalc"
    c->x[0] = m_ld64(m, self + 0x240u);
    c->x[1] = (uint64_t)desc_va;
    t12_call(c, 0x010d45c0ull, lr_a);

    // Worker B: self + 0x218 -> *(u64*)(self + 0x248)
    m_st32(m, desc_va + 0x00u, 1u);
    m_st64(m, desc_va + 0x08u, (uint64_t)self + 0x218ull);
    m_st64(m, desc_va + 0x10u, 0ull);
    m_st64(m, desc_va + 0x18u, 0ull);
    m_st64(m, desc_va + 0x20u, 0ull);
    m_st64(m, desc_va + 0x28u, vtbl_str);
    m_st64(m, desc_va + 0x30u, 0x03973e4eull);
    c->x[0] = m_ld64(m, self + 0x248u);
    c->x[1] = (uint64_t)desc_va;
    t12_call(c, 0x010d45c0ull, lr_b);
}

static inline void t12_call_actor_multi_loop(Cpu *c, uint32_t self, uint64_t ret_lr) {
    c->x[0] = (uint64_t)self;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_game_01049f90(c);
#else
    t12_call(c, 0x01049f90ull, ret_lr);
#endif
}

ACNH_HOT void hle_game_01049cd0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    uint32_t desc_va  = sp_va + 0x10u; // 0x38 bytes
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl_str = m_ld64(m, 0x042d0668u) + 0x10ull;

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(m_ld32(m, self + 0x330u + 0x38u) == 3u &&
                         m_ld64(m, self + 0x240u) != 0ull &&
                         m_ld64(m, self + 0x248u) != 0ull, 1)) {
        // ---- Phase 0 (3-core parallel, 1-shot worker kick for Phases 0, 2, AND 3!)
        m_st32(m, self + 0x270u, 0u);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        m_st32(m, self + 0x258u, 0xffffffffu);
        m_st64(m, self + 0x250u, 0xffffffffffffffffull);
        m_st32(m, self + 0x25cu, 0u);

        uint32_t f_id = s_amc.frame_id + 1u;
        s_amc.frame_id         = f_id;
        s_amc.cursor_p0        = 0u;
        s_amc.c2_helper_active = 0u;
        s_amc.c2_hk_tls_router = 0u;
        t12_fast_barrier_set_expected(&s_amc.barrier, 3u);
        t12_host_store_rel32(&s_amc.active_self, self);

        T12_PH_T0(ph_p0);
        t12_actor_multi_submit_pair(c, self, desc_va, vtbl_str, 0x01049da4ull, 0x01049ddcull);
        t12_amc_run_phase0(c, self, 1, 1u);
        T12_PH_ADD(ACNH_PH_P0, ph_p0);

        // ---- Phase 1 (under sead::CriticalSection at self + 0x128; Core 0 sleeps cleanly
        //               on Phase2_Go leaving Core 0 100% free for GX2! W27C: audited pure-disjoint
        //               actors run first in parallel across Core 1 + Core 2 with a hard join
        //               barrier before the remaining serial Phase-1 actors execute on Core 1!)
        T12_PH_T0(ph_p1);
        int      p1_prof_on = t12_p1_prof_enabled();
        uint64_t p1_prof_t0 = 0ull;
        if (__builtin_expect(p1_prof_on, 0)) {
            p1_prof_t0 = wiiu_time_ns();
            acnh_p1_prof_begin(c);
        }
        m_st32(m, self + 0x270u, 1u);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        c->x[0] = (uint64_t)self + 0x128ull;
        hle_sead_cs_lock(c);

        uint64_t sent = (uint64_t)self + 0x110ull;
        uint64_t node = m_ld64(m, self + 0x118u);
        if (node != sent) {
            int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0x124u);
            uint64_t neg_off   = 0ull - (uint64_t)off;
            uint64_t end_actor = sent - (uint64_t)off;

            uint32_t p1_skip_bits[64];
            uint32_t n_par = 0u;
            if (__builtin_expect(s_amc.c2_helper_active != 0u && !p1_prof_on, 1)) {
                memset(p1_skip_bits, 0, sizeof(p1_skip_bits));
                uint32_t p1_heavy[T12_AMC_P1_PAR_MAX];
                uint32_t p1_light[T12_AMC_P1_PAR_MAX];
                uint32_t n_heavy      = 0u;
                uint32_t n_light      = 0u;
                uint32_t seen_npc_ids = 0u;
                uint64_t scan_a       = node - (uint64_t)off;
                uint32_t pos          = 0u;
                do {
                    if (pos < 2048u && (n_heavy + n_light) < T12_AMC_P1_PAR_MAX) {
                        int      is_heavy = 0;
                        uint32_t rej_pc   = 0u;
                        uint32_t rej_rsn  = T12_P1_REJ_NONE;
                        if (t12_p1_actor_is_parallel_safe(m, scan_a, &seen_npc_ids,
                                                          &is_heavy, &rej_pc, &rej_rsn)) {
                            if (is_heavy) {
                                p1_heavy[n_heavy++] = (uint32_t)scan_a;
                            } else {
                                p1_light[n_light++] = (uint32_t)scan_a;
                            }
                            p1_skip_bits[pos >> 5] |= (1u << (pos & 31u));
                        } else {
                            t12_prof_record_p1_rej(rej_pc, rej_rsn);
                        }
                    } else {
                        t12_prof_record_p1_rej(0u, T12_P1_REJ_MULTI);
                    }
                    uint64_t next_node = m_ld64(m, (uint32_t)(scan_a + (uint64_t)off) + 8u);
                    scan_a = next_node + neg_off;
                    pos++;
                } while (scan_a != end_actor);

                n_par = n_heavy + n_light;
                if (n_par >= 2u) {
                    // W28 LPT heavy-first ordering: heavy Villagers first so Core 1 & Core 2
                    // start on ~1.5 ms Villagers at t=0 and drain light Fish/FieldObj at the tail!
                    for (uint32_t k = 0u; k < n_heavy; k++) {
                        s_amc.p1_par_actors[k] = p1_heavy[k];
                    }
                    for (uint32_t k = 0u; k < n_light; k++) {
                        s_amc.p1_par_actors[n_heavy + k] = p1_light[k];
                    }
                    t12_amc_run_c2_wave(c, 1u, n_par, 0ull);
                } else {
                    n_par = 0u; // < 2 audited actors: run everything inline with zero wake overhead
                }
            }

            uint64_t actor = node - (uint64_t)off;
            if (n_par >= 2u) {
                uint32_t pos = 0u;
                do {
                    if (pos >= 2048u || (p1_skip_bits[pos >> 5] & (1u << (pos & 31u))) == 0u) {
                        uint32_t ph = m_ld32(m, self + 0x270u);
                        t12_call_actor_exec_phase(c, actor, (uint64_t)ph, 0x01049e1cull);
                        s_smp_prof.p1_ser++;
                    }
                    uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off) + 8u);
                    actor = next_node + neg_off;
                    pos++;
                } while (actor != end_actor);
            } else {
                do {
                    uint32_t ph = m_ld32(m, self + 0x270u);
                    t12_call_actor_exec_phase(c, actor, (uint64_t)ph, 0x01049e1cull);
                    s_smp_prof.p1_ser++;
                    uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off) + 8u);
                    actor = next_node + neg_off;
                } while (actor != end_actor);
            }
        }

        c->x[0] = (uint64_t)self + 0x128ull;
        hle_sead_cs_unlock(c);
        if (__builtin_expect(p1_prof_on, 0)) {
            acnh_p1_prof_end(wiiu_time_ns() - p1_prof_t0);
        }
        T12_PH_ADD(ACNH_PH_P1, ph_p1);

        // ---- Pre-scan priority groups ONCE on Core 1 before Phase 2 (for both Phase 2 & Phase 3)
        // Wave 25: Also builds per-group Heavy-First (LPT) dispatch order & packed [front, back)
        // ranges when count <= T12_AMC_MAX_ACTORS (2048) so heavy Villagers/models start at t=0 on
        // Core 1 & Core 2 while Core 0 drains light actors from the back!
        T12_PH_T0(ph_pre);
        int32_t  count   = (int32_t)m_ld32(m, self + 0x260u);
        uint64_t arr     = m_ld64(m, self + 0x268u);
        uint32_t do_lpt  = (count > 0 && count <= (int32_t)T12_AMC_MAX_ACTORS) ? 1u : 0u;
        uint32_t ng      = 0u;
        int32_t  i       = 0;
        while (i < count) {
            if (ng >= 128u) {
                ng = 129u;
                break;
            }
            uint64_t a0 = m_ld64(m, (uint32_t)(arr + ((uint64_t)(uint32_t)i << 3)));
            int32_t  p0 = (int32_t)m_ld32(m, (uint32_t)a0 + 0x24cu);
            int32_t  j  = i + 1;
            while (j < count) {
                uint64_t aj = m_ld64(m, (uint32_t)(arr + ((uint64_t)(uint32_t)j << 3)));
                int32_t  pj = (int32_t)m_ld32(m, (uint32_t)aj + 0x24cu);
                if (pj != p0) {
                    break;
                }
                j++;
            }
            uint32_t gs = (uint32_t)i;
            uint32_t ge = (uint32_t)j;
            s_amc.groups[ng].start = gs;
            s_amc.groups[ng].end   = ge;
            s_amc.cursor_p2[ng]    = gs;
            s_amc.cursor_p3[ng]    = gs;
            if (do_lpt != 0u && (ge - gs) >= 2u) {
                uint32_t packed = (gs << 16) | ge;
                s_amc.range_p2[ng] = packed;
                s_amc.range_p3[ng] = packed;
                t12_amc_build_lpt_group(m, arr, gs, ge, s_amc.heavy_p2,
                                        s_amc.order_p2, &s_amc.heavy_end_p2[ng]);
                t12_amc_build_lpt_group(m, arr, gs, ge, s_amc.heavy_p3,
                                        s_amc.order_p3, &s_amc.heavy_end_p3[ng]);
            }
            ng++;
            i = j;
        }

        s_amc.count = count;
        s_amc.arr   = arr;
        if (__builtin_expect(ng <= 128u, 1)) {
            s_amc.num_groups = ng;
            s_amc.use_groups = 1u;
            s_amc.use_lpt    = do_lpt;
        } else {
            // Fallback if > 128 distinct priority groups
            s_amc.num_groups = 0u;
            s_amc.use_groups = 0u;
            s_amc.use_lpt    = 0u;
            t12_barrier_reset(c, (uint64_t)self + 0x280ull, 0x010d3f20ull);
            t12_barrier_reset(c, (uint64_t)self + 0x2c8ull, 0x01049d1cull);
            m_st32(m, self + 0x258u, 0xffffffffu);
            m_st64(m, self + 0x250u, 0xffffffffffffffffull);
            m_st32(m, self + 0x25cu, 0u);
        }

        s_amc.grp_base_id = s_amc.grp_done_gen;
        // W30: Compute deterministic per-slot grp_c2_enable_mask BEFORE waking Core 2 so Core 1 & Core 2
        // ALWAYS agree on which sz<=1 runs enter t12_amc_c2_service_until (eliminates 6x/f go_cv wake+join
        // stalls when a sz<=1 run has 0 multi-instance cloth fan-outs -> cuts bar from 1.44 to <= 0.65 ms!).
        if (__builtin_expect(s_amc.use_groups != 0u, 1)) {
            if (ng != s_amc.grp_c2_prev_ng) {
                memset(s_amc.grp_c2_miss, 0, sizeof(s_amc.grp_c2_miss));
                memset(s_amc.grp_c2_cooldown, 0, sizeof(s_amc.grp_c2_cooldown));
                memset(s_amc.grp_c2_slot_actor, 0, sizeof(s_amc.grp_c2_slot_actor));
                memset(s_amc.grp_c2_slot_node, 0, sizeof(s_amc.grp_c2_slot_node));
                s_amc.grp_c2_prev_ng = ng;
            }
            uint32_t small_actors[32];
            uint32_t n_small = 0u;
            for (uint32_t gg = 0u; gg < ng; gg++) {
                if ((s_amc.groups[gg].end - s_amc.groups[gg].start) <= 1u) {
                    uint32_t gs = s_amc.groups[gg].start;
                    uint32_t ge = s_amc.groups[gg].end;
                    uint32_t a0 = (gs < ge) ? (uint32_t)m_ld64(m, (uint32_t)(arr + ((uint64_t)gs << 3))) : 0u;
                    if (n_small < 32u) {
                        small_actors[n_small++] = a0;
                    }
                    while (gg + 1u < ng &&
                           (s_amc.groups[gg + 1u].end - s_amc.groups[gg + 1u].start) <= 1u) {
                        gg++;
                    }
                }
            }
            uint64_t enable_mask = 0ull;
            for (uint32_t ph_i = 0u; ph_i < 2u; ph_i++) {
                uint32_t list_off = (ph_i == 0u) ? 0x110u : 0x130u; // 0xc0 + (phase<<5) + 0x10
                for (uint32_t r = 0u; r < n_small; r++) {
                    uint32_t sl = ph_i * n_small + r;
                    if (sl >= 64u) break;
                    uint32_t a0 = small_actors[r];
                    uint32_t hd = (a0 != 0u) ? m_ldp32(m, a0 + list_off) : 0u;
                    if (s_amc.grp_c2_slot_actor[sl] != a0 || s_amc.grp_c2_slot_node[sl] != hd) {
                        s_amc.grp_c2_slot_actor[sl] = a0;
                        s_amc.grp_c2_slot_node[sl]  = hd;
                        s_amc.grp_c2_miss[sl]       = 0u;
                        s_amc.grp_c2_cooldown[sl]   = 0u;
                    }
                    if (s_amc.grp_c2_cooldown[sl] == 0u) {
                        enable_mask |= (1ull << sl);
                    } else {
                        s_amc.grp_c2_cooldown[sl]--;
                    }
                }
            }
            s_amc.grp_c2_enable_mask = enable_mask;
        } else {
            s_amc.grp_c2_enable_mask = 0ull;
        }
        s_amc.grp_c2_hit_mask = 0ull;
        s_amc.grp_c2_cur_slot = ~0u;
        m_st32(m, self + 0x270u, 2u);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        T12_PH_ADD(ACNH_PH_PRE, ph_pre);

        // Wake workers for Phase 2 -> fast barrier -> Phase 3 -> fast barrier
        T12_PH_T0(ph_p23);
        t12_amc_signal_phase2_go(f_id);
        t12_amc_run_phase23(c, self, 1, 1u, 0, NULL);
        T12_PH_ADD(ACNH_PH_P23, ph_p23);

        // W30: Update per-slot adaptive grp_c2 probe state after Phase 2+3 join (all workers idle).
        if (__builtin_expect(s_amc.use_groups != 0u, 1)) {
            uint64_t enabled = s_amc.grp_c2_enable_mask;
            uint64_t hits    = s_amc.grp_c2_hit_mask;
            uint64_t active  = enabled | hits;
            while (active != 0ull) {
                uint32_t sl  = (uint32_t)__builtin_ctzll(active);
                uint64_t bit = 1ull << sl;
                active &= ~bit;
                if ((hits & bit) != 0ull) {
                    s_amc.grp_c2_miss[sl]     = 0u;
                    s_amc.grp_c2_cooldown[sl] = 0u;
                } else if ((enabled & bit) != 0ull) {
                    if (++s_amc.grp_c2_miss[sl] >= 3u) {
                        s_amc.grp_c2_miss[sl]     = 3u;
                        s_amc.grp_c2_cooldown[sl] = 60u;
                    }
                }
            }
        }

        t12_host_store_rel32(&s_amc.active_self, 0u);

        m_st32(m, self + 0x25cu, (uint32_t)(count > 0 ? count : 0));
        m_st32(m, self + 0x250u, 0x7fffffffu);
        m_st32(m, self + 0x254u, 0x7fffffffu);
        m_st32(m, self + 0x258u, 0x7fffffffu);
        m_st32(m, self + 0x270u, 0xffffffffu);
        t12_prof_maybe_flush();
        c->sp = saved_sp;
        return;
    }
#endif

    // Reset 4 phase barriers (inlined 0x010d3d70) + double-buffered priority barrier (inlined 0x010d3f00)
    t12_barrier_reset(c, (uint64_t)self + 0x330ull, 0x01049cfcull);
    t12_barrier_reset(c, (uint64_t)self + 0x378ull, 0x01049d04ull);
    t12_barrier_reset(c, (uint64_t)self + 0x3c0ull, 0x01049d0cull);
    t12_barrier_reset(c, (uint64_t)self + 0x408ull, 0x01049d14ull);
    t12_barrier_reset(c, (uint64_t)self + 0x280ull, 0x010d3f20ull);
    t12_barrier_reset(c, (uint64_t)self + 0x2c8ull, 0x01049d1cull);

    // ---- Phase 0 (multi-threaded)
    m_st32(m, self + 0x270u, 0u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m_st32(m, self + 0x258u, 0xffffffffu);
    m_st64(m, self + 0x250u, 0xffffffffffffffffull);
    m_st32(m, self + 0x25cu, 0u);
    t12_actor_multi_submit_pair(c, self, desc_va, vtbl_str, 0x01049da4ull, 0x01049ddcull);
    t12_call_actor_multi_loop(c, self, 0x01049de4ull);

    // ---- Phase 1 (single-threaded on AcnhMain under sead::CriticalSection at self + 0x128)
    m_st32(m, self + 0x270u, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c->x[0] = (uint64_t)self + 0x128ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_lock(c);
#else
    t12_call(c, 0x029a25a0ull, 0x01049df4ull);
#endif

    uint64_t sent = (uint64_t)self + 0x110ull;
    uint64_t node = m_ld64(m, self + 0x118u);
    if (node != sent) {
        int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0x124u);
        uint64_t neg_off   = 0ull - (uint64_t)off;
        uint64_t end_actor = sent - (uint64_t)off;
        uint64_t actor     = node - (uint64_t)off;
        do {
            uint32_t ph = m_ld32(m, self + 0x270u);
            t12_call_actor_exec_phase(c, actor, (uint64_t)ph, 0x01049e1cull);
            uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off) + 8u);
            actor = next_node + neg_off;
        } while (actor != end_actor);
    }

    c->x[0] = (uint64_t)self + 0x128ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_unlock(c);
#else
    t12_call(c, 0x029a25c0ull, 0x01049e38ull);
#endif

    // ---- Phase 2 (multi-threaded)
    m_st32(m, self + 0x270u, 2u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m_st32(m, self + 0x258u, 0xffffffffu);
    m_st64(m, self + 0x250u, 0xffffffffffffffffull);
    m_st32(m, self + 0x25cu, 0u);
    t12_actor_multi_submit_pair(c, self, desc_va, vtbl_str, 0x01049ea0ull, 0x01049ed4ull);
    t12_call_actor_multi_loop(c, self, 0x01049edcull);

    // ---- Phase 3 (multi-threaded)
    m_st32(m, self + 0x270u, 3u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    m_st32(m, self + 0x258u, 0xffffffffu);
    m_st64(m, self + 0x250u, 0xffffffffffffffffull);
    m_st32(m, self + 0x25cu, 0u);
    t12_actor_multi_submit_pair(c, self, desc_va, vtbl_str, 0x01049f2cull, 0x01049f5cull);
    t12_call_actor_multi_loop(c, self, 0x01049f64ull);

    m_st32(m, self + 0x270u, 0xffffffffu);
    c->sp = saved_sp;
}

// ============================================================================
// 23. 0x0104a1d0: ActorMgr::calc (419 lines in lifted C)
//     Exact native C HLE of all 4 actor-list loops with direct hle_sead_cs_lock/unlock,
//     inlined doubly-linked list ops (on Wii U), and direct hle_game_01049cd0(c).
// ============================================================================

static inline void t12_actor_mgr_submit_delete(Cpu *c, uint32_t self, uint64_t actor,
                                               uint32_t sp_va, uint64_t vtbl_str,
                                               uint64_t empty_str,
                                               uint64_t lr_copy, uint64_t lr_sub) {
    uint8_t *m       = c->mem;
    uint32_t desc_va = sp_va + 0x80u;
    uint32_t str_va  = sp_va + 0x70u;

    m_st32(m, desc_va + 0x00u, 1u);
    m_st64(m, desc_va + 0x08u, 0ull);
    m_st64(m, desc_va + 0x10u, 0ull);
    m_st64(m, desc_va + 0x18u, 0ull);
    m_st64(m, desc_va + 0x20u, 0ull);
    m_st64(m, desc_va + 0x28u, vtbl_str);
    m_st64(m, desc_va + 0x30u, empty_str);

    m_st64(m, str_va + 0x00u, vtbl_str);
    m_st64(m, str_va + 0x08u, 0x0393305bull);

    c->x[0] = (uint64_t)(desc_va + 0x28u);
    c->x[1] = (uint64_t)str_va;
    t12_call(c, 0x029904f0ull, lr_copy);

    m_st32(m, desc_va + 0x00u, 2u);
    m_st64(m, desc_va + 0x08u, (uint64_t)self + 0x4a0ull);
    m_st64(m, desc_va + 0x10u, actor);
    m_st64(m, desc_va + 0x20u, (uint64_t)self + 0x4e0ull);

    c->x[0] = m_ld64(m, self + 0x458u);
    c->x[1] = (uint64_t)desc_va;
    t12_call(c, 0x010d45c0ull, lr_sub);
}

ACNH_HOT void hle_game_0104a1d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
#if T12_PHASE_TIMERS
    // W22: ActorMgr::calc runs on the main thread; remember its Cpu* so other HLEs (FixedSizeJQ::run,
    // eui::Calc) can attribute main-thread time without TLS.
    g_acnh_phase_timers.main_cpu = (const void *)c;
    const uint64_t ph_amc = wiiu_time_ns();
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x120ull);
    c->sp             = (uint64_t)sp_va;

    m_st32(m, self + 0x5d4u, m_ld32(m, self + 0x5d4u) + 1u);

    c->x[0] = (uint64_t)self + 0x1d0ull;
    t12_call(c, 0x01040900ull, 0x0104a20cull);

    // ---- Loop 1: Destroy-pending list at self+0x168 (walked backwards via [node+0])
    uint64_t cs_180   = (uint64_t)self + 0x180ull;
    uint64_t sent_168 = (uint64_t)self + 0x168ull;
    t12_cs_lock(c, cs_180, 0x0104a21cull);
    {
        uint64_t node = m_ld64(m, self + 0x168u);
        if (node != sent_168) {
            int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0x17cu);
            uint64_t neg_off   = 0ull - (uint64_t)off;
            uint64_t end_actor = sent_168 - (uint64_t)off;
            uint64_t actor     = node - (uint64_t)off;
            uint64_t vtbl_str  = m_ld64(m, 0x042d0668u) + 0x10ull;
            uint64_t cs_510    = (uint64_t)self + 0x510ull;

            do {
                uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off));
                uint8_t  b225      = m_ld8(m, (uint32_t)actor + 0x225u);
                if ((b225 & 1u) == 0u) {
                    t12_cs_lock(c, cs_180, 0x0104a284ull);
                    int64_t cur_off = (int64_t)(int32_t)m_ld32(m, self + 0x17cu);
                    t12_list_erase(c, actor + (uint64_t)cur_off, 0x0104a290ull);
                    m_st32(m, self + 0x178u, m_ld32(m, self + 0x178u) - 1u);
                    t12_cs_unlock(c, cs_180, 0x0104a2a4ull);

                    t12_atomic_and_or32(c, (uint32_t)actor + 0x248u, 0xfffffeffu, 0u);

                    c->x[0] = actor;
                    t12_call(c, 0x010295b0ull, 0x0104a2c0ull);

                    t12_cs_lock(c, cs_510, 0x0104a2c8ull);
                    c->x[0] = m_ld64(m, self + 0x1c0u);
                    c->x[1] = actor;
                    t12_call(c, 0x01062df0ull, 0x0104a2d4ull);
                    t12_cs_unlock(c, cs_510, 0x0104a2dcull);

                    uint64_t empty_str = m_ld64(m, 0x042d0660u);
                    t12_actor_mgr_submit_delete(c, self, actor, sp_va, vtbl_str, empty_str,
                                                0x0104a314ull, 0x0104a330ull);
                } else if ((m_ld32(m, (uint32_t)actor + 0x248u) & 2u) != 0u) {
                    t12_cs_lock(c, cs_180, 0x0104a360ull);
                    int64_t cur_off = (int64_t)(int32_t)m_ld32(m, self + 0x17cu);
                    t12_list_erase(c, actor + (uint64_t)cur_off, 0x0104a36cull);
                    m_st32(m, self + 0x178u, m_ld32(m, self + 0x178u) - 1u);
                    t12_cs_unlock(c, cs_180, 0x0104a380ull);

                    t12_atomic_and_or32(c, (uint32_t)actor + 0x248u, 0xfffffeffu, 0u);

                    t12_cs_lock(c, cs_510, 0x0104a398ull);
                    c->x[0] = m_ld64(m, self + 0x1c0u);
                    c->x[1] = actor;
                    t12_call(c, 0x01062df0ull, 0x0104a3a4ull);
                    t12_cs_unlock(c, cs_510, 0x0104a3acull);

                    uint64_t vtbl2     = m_ld64(m, 0x042d0668u) + 0x10ull;
                    uint64_t empty_str = m_ld64(m, 0x042d0660u);
                    t12_actor_mgr_submit_delete(c, self, actor, sp_va, vtbl2, empty_str,
                                                0x0104a3ecull, 0x0104a410ull);
                }
                actor = next_node + neg_off;
            } while (actor != end_actor);
        }
    }
    t12_cs_unlock(c, cs_180, 0x0104a42cull);

    // ---- Loop 2: Active list at self+0x110 (walked backwards via [node+0])
    uint64_t cs_128   = (uint64_t)self + 0x128ull;
    uint64_t sent_110 = (uint64_t)self + 0x110ull;
    t12_cs_lock(c, cs_128, 0x0104a43cull);
    {
        uint64_t node = m_ld64(m, self + 0x110u);
        if (node != sent_110) {
            int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0x124u);
            uint64_t neg_off   = 0ull - (uint64_t)off;
            uint64_t end_actor = sent_110 - (uint64_t)off;
            uint64_t actor     = node - (uint64_t)off;
            uint64_t vtbl_str  = m_ld64(m, 0x042d0668u) + 0x10ull;
            uint64_t cs_d0     = (uint64_t)self + 0xd0ull;
            uint64_t sent_b8   = (uint64_t)self + 0xb8ull;
            uint64_t cs_510    = (uint64_t)self + 0x510ull;

            do {
                uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off));
                uint32_t flags_va  = (uint32_t)actor + 0x248u;

                if ((m_ld32(m, flags_va) & 0x10000u) != 0u) {
                    c->x[0] = actor;
                    t12_call(c, 0x010295b0ull, 0x0104a4ccull);
                }

                uint32_t w24 = m_ld32(m, flags_va);
                uint32_t w26 = 0u;
                if ((m_ld32(m, flags_va) & 2u) != 0u && (m_ld32(m, flags_va) & 4u) != 0u) {
                    c->x[0] = actor;
                    t12_call(c, 0x01029530ull, 0x0104a5b0ull);
                    w26 = (uint32_t)c->x[0];
                }
                uint32_t w23 = m_ld32(m, flags_va);

                if (((w24 >> 9) & 1u) != 0u || (w26 & 1u) != 0u) {
                    t12_cs_lock(c, cs_128, 0x0104a5ccull);
                    int64_t cur_off = (int64_t)(int32_t)m_ld32(m, self + 0x124u);
                    t12_list_erase(c, actor + (uint64_t)cur_off, 0x0104a5dcull);
                    m_st32(m, self + 0x120u, m_ld32(m, self + 0x120u) - 1u);
                    t12_cs_unlock(c, cs_128, 0x0104a5f8ull);
                }

                if ((w23 & 8u) != 0u || (w26 & 1u) != 0u) {
                    c->x[0] = actor;
                    t12_call(c, 0x01029100ull, 0x0104a50cull);
                }

                if (((w24 >> 9) & 1u) != 0u) {
                    t12_atomic_and_or32(c, flags_va, 0xfffffdffu, 0u);
                    t12_atomic_and_or32(c, flags_va, 0xfffffeffu, 0x100u);

                    c->x[0] = actor;
                    t12_call(c, 0x01029b00ull, 0x0104a63cull);

                    t12_cs_lock(c, cs_d0, 0x0104a648ull);
                    int64_t cur_off = (int64_t)(int32_t)m_ld32(m, self + 0xccu);
                    t12_list_push_back(c, sent_b8, actor + (uint64_t)cur_off, 0x0104a658ull);
                    m_st32(m, self + 0xc8u, m_ld32(m, self + 0xc8u) + 1u);
                    t12_cs_unlock(c, cs_d0, 0x0104a66cull);
                }

                if ((w26 & 1u) != 0u) {
                    t12_cs_lock(c, cs_510, 0x0104a524ull);
                    c->x[0] = m_ld64(m, self + 0x1c0u);
                    c->x[1] = actor;
                    t12_call(c, 0x01062df0ull, 0x0104a530ull);
                    t12_cs_unlock(c, cs_510, 0x0104a538ull);

                    uint64_t empty_str = m_ld64(m, 0x042d0660u);
                    t12_actor_mgr_submit_delete(c, self, actor, sp_va, vtbl_str, empty_str,
                                                0x0104a574ull, 0x0104a598ull);
                }

                actor = next_node + neg_off;
            } while (actor != end_actor);
        }
    }
    t12_cs_unlock(c, cs_128, 0x0104a684ull);

    // ---- Loop 3: Sleeping list at self+0xb8 (walked forwards via [node+8])
    uint64_t cs_d0   = (uint64_t)self + 0xd0ull;
    uint64_t sent_b8 = (uint64_t)self + 0xb8ull;
    t12_cs_lock(c, cs_d0, 0x0104a694ull);
    {
        uint64_t node = m_ld64(m, self + 0xc0u);
        if (node != sent_b8) {
            int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0xccu);
            uint64_t neg_off   = 0ull - (uint64_t)off;
            uint64_t end_actor = sent_b8 - (uint64_t)off;
            uint64_t actor     = node - (uint64_t)off;

            do {
                uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off) + 8u);
                uint32_t flags_va  = (uint32_t)actor + 0x248u;
                uint32_t w20       = m_ld32(m, flags_va);
                uint32_t w28       = m_ld32(m, flags_va);
                uint32_t w23       = m_ld32(m, flags_va);

                uint32_t wake = 0u;
                if ((w20 & 0x10u) == 0u) {
                    if ((m_ld32(m, flags_va) & 0x10u) != 0u) {
                        wake = 1u;
                    } else {
                        c->x[0] = actor;
                        t12_call(c, 0x010294b0ull, 0x0104a6f0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            wake = 1u;
                        }
                    }
                }
                if (wake == 0u && (w23 & 0x100u) != 0u && (w28 & 0x400u) != 0u) {
                    wake = 1u;
                }

                if (wake != 0u) {
                    t12_cs_lock(c, cs_d0, 0x0104a6fcull);
                    int64_t cur_off = (int64_t)(int32_t)m_ld32(m, self + 0xccu);
                    t12_list_erase(c, actor + (uint64_t)cur_off, 0x0104a708ull);
                    m_st32(m, self + 0xc8u, m_ld32(m, self + 0xc8u) - 1u);
                    t12_cs_unlock(c, cs_d0, 0x0104a71cull);

                    t12_atomic_and_or32(c, flags_va, 0xfffffeffu, 0u);

                    if ((w20 & 0x10u) == 0u) {
                        uint64_t vfn30 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x30u);
                        c->x[0] = actor;
                        t12_call(c, vfn30, 0x0104a740ull);
                    }

                    c->x[0] = (uint64_t)self;
                    c->x[1] = actor;
                    t12_call(c, 0x01049c00ull, 0x0104a74cull);
                }

                if ((w28 & 0x400u) != 0u) {
                    t12_atomic_and_or32(c, flags_va, 0xfffffbffu, 0u);
                }

                actor = next_node + neg_off;
            } while (actor != end_actor);
        }
    }
    t12_cs_unlock(c, cs_d0, 0x0104a77cull);

    // ---- Loop 4: Build flat sorted actor array at self+0x268 from active list self+0x110
    m_st32(m, self + 0x260u, 0u);
    t12_cs_lock(c, cs_128, 0x0104a788ull);
    {
        uint64_t node = m_ld64(m, self + 0x118u);
        if (node != sent_110) {
            int64_t  off       = (int64_t)(int32_t)m_ld32(m, self + 0x124u);
            uint64_t neg_off   = 0ull - (uint64_t)off;
            uint64_t end_actor = sent_110 - (uint64_t)off;
            uint64_t actor     = node - (uint64_t)off;

            do {
                if ((m_ld32(m, (uint32_t)actor + 0x248u) & 0x10u) == 0u) {
                    c->x[0] = actor;
                    t12_call(c, 0x01028960ull, 0x0104a7b8ull);
                    c->x[0] = actor;
                    t12_call(c, 0x01028bf0ull, 0x0104a7c0ull);
                }
                int32_t cnt = (int32_t)m_ld32(m, self + 0x260u);
                int32_t cap = (int32_t)m_ld32(m, self + 0x264u);
                if (cnt < cap) {
                    uint64_t arr = m_ld64(m, self + 0x268u);
                    m_st64(m, (uint32_t)(arr + ((uint64_t)(int64_t)cnt << 3)), actor);
                    m_st32(m, self + 0x260u, (uint32_t)(cnt + 1));
                }
                uint64_t next_node = m_ld64(m, (uint32_t)(actor + (uint64_t)off) + 8u);
                actor = next_node + neg_off;
            } while (actor != end_actor);
        }
    }
    t12_cs_unlock(c, cs_128, 0x0104a800ull);
#if T12_PHASE_TIMERS
    acnh_phase_acc(ACNH_PH_LST, wiiu_time_ns() - ph_amc);
#endif

    // ---- Run ActorMultiCalc::calc (0x01049cd0) directly!
    c->x[0] = (uint64_t)self;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01049cd0(c);
#else
    t12_call(c, 0x01049cd0ull, 0x0104a808ull);
#endif

    c->sp = saved_sp;
#if T12_PHASE_TIMERS
    acnh_phase_acc(ACNH_PH_AMC, wiiu_time_ns() - ph_amc);
    g_acnh_phase_timers.amc_calls++;
#endif
}

// ============================================================================
// 6. 0x01af3440: IsLargeFont (35 insns COLD, 3.8% pc during dialogue -> pure leaf hot path)
// 18. 0x01af34d0: .fcpx font lookup (108L COLD main_p2, also inlined in 0x01b1c560!)
// 7. 0x01b1c560: Dialogue font scale calc (46 insns, inlines 0x01af3440 + 0x01af34d0)
// ============================================================================

static inline uint64_t t12_font_lookup_01af34d0(Cpu *c, uint32_t self, uint64_t font) {
    uint8_t *m = c->mem;

    uint32_t g1_va = m_ldp32(m, 0x042f48b8u);
    if (__builtin_expect((t12_lda8(c, g1_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)g1_va;
        t12_call(c, 0x0320e3e0ull, 0x01af35f8ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint32_t g2_va = m_ldp32(m, 0x042f48c8u);
            if ((t12_lda8(c, g2_va) & 1u) == 0u) {
                c->x[0] = (uint64_t)g2_va;
                t12_call(c, 0x0320e3e0ull, 0x01af3640ull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint32_t rtti_base = m_ldp32(m, 0x042f48d0u);
                    m_st64(m, rtti_base, 0ull);
                    c->x[0] = (uint64_t)g2_va;
                    t12_call(c, 0x0320e3f0ull, 0x01af365cull);
                }
            }
            uint32_t rtti_derived = m_ldp32(m, 0x042f48c0u);
            uint64_t rtti_base_p  = m_ld64(m, 0x042f48d0u);
            m_st64(m, rtti_derived, rtti_base_p);
            c->x[0] = (uint64_t)g1_va;
            t12_call(c, 0x0320e3f0ull, 0x01af362cull);
        }
    }

    if (font != 0ull) {
        uint64_t vfn_rtti = m_ld64(m, m_ldp32(m, (uint32_t)font));
        c->x[0] = font;
        t12_call(c, vfn_rtti, 0x01af350cull);
        uint64_t ti = c->x[0];
        if (ti == 0ull) {
            font = 0ull;
        } else {
            uint64_t target_ti = m_ld64(m, 0x042f48c0u);
            while (ti != target_ti) {
                ti = m_ld64(m, (uint32_t)ti);
                if (ti == 0ull) {
                    font = 0ull;
                    break;
                }
            }
        }
    }

    uint64_t f1 = m_ld64(m, self + 0x08u);
    if (__builtin_expect(f1 == 0ull, 0)) {
        c->x[0] = 0x039f8a3dull;
        t12_call(c, 0x01af3270ull, 0x01af3598ull);
        f1 = c->x[0];
        m_st64(m, self + 0x08u, f1);
    }
    uint64_t f0 = m_ld64(m, self + 0x00u);
    if (__builtin_expect(f0 == 0ull, 0)) {
        c->x[0] = 0x039f8a1full;
        t12_call(c, 0x01af3270ull, 0x01af35b4ull);
        f0 = c->x[0];
        m_st64(m, self + 0x00u, f0);
    }

    uint64_t res;
    if (f0 != 0ull && (font == f1 || font == f0)) {
        res = f0;
    } else {
        uint64_t f3 = m_ld64(m, self + 0x18u);
        if (__builtin_expect(f3 == 0ull, 0)) {
            c->x[0] = 0x039f8a0full;
            t12_call(c, 0x01af3270ull, 0x01af35c8ull);
            f3 = c->x[0];
            m_st64(m, self + 0x18u, f3);
        }
        uint64_t f4 = m_ld64(m, self + 0x20u);
        if (__builtin_expect(f4 == 0ull, 0)) {
            c->x[0] = 0x039f89ffull;
            t12_call(c, 0x01af3270ull, 0x01af35e4ull);
            f4 = c->x[0];
            m_st64(m, self + 0x20u, f4);
        }
        res = (font == f4 || font == f3) ? f4 : 0ull;
    }

    return (res == 0ull) ? font : res;
}

ACNH_HOT void hle_game_01af34d0(Cpu *c) {
    c->x[0] = t12_font_lookup_01af34d0(c, (uint32_t)c->x[0], c->x[1]);
}

static inline uint32_t t12_is_large_font(Cpu *c, uint32_t self, uint64_t font) {
    uint8_t *m = c->mem;
    if (font == 0ull) {
        return 0u;
    }
    uint64_t f1 = m_ld64(m, self + 8u);
    if (__builtin_expect(f1 == 0ull, 0)) {
        c->x[0] = 0x039f8a3dull;
        t12_call(c, 0x01af3270ull, 0x01af34b0ull);
        f1 = c->x[0];
        m_st64(m, self + 8u, f1);
    }
    if (f1 == font) {
        return 1u;
    }
    uint64_t f2 = m_ld64(m, self + 0x18u);
    if (__builtin_expect(f2 == 0ull, 0)) {
        c->x[0] = 0x039f8a0full;
        t12_call(c, 0x01af3270ull, 0x01af347cull);
        f2 = c->x[0];
        m_st64(m, self + 0x18u, f2);
    }
    return (f2 == font) ? 1u : 0u;
}

ACNH_HOT void hle_game_01af3440(Cpu *c) {
    c->x[0] = (uint64_t)t12_is_large_font(c, (uint32_t)c->x[0], c->x[1]);
}

ACNH_HOT void hle_game_01b1c560(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t mgr_pp = m_ldp32(m, 0x042d0f28u);
    c->x[0] = m_ld64(m, mgr_pp);
    t12_call(c, 0x01b12850ull, 0x01b1c58cull);
    uint64_t x21 = c->x[0];

    uint64_t x22 = m_ld64(m, x19 + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t font_obj = t12_font_lookup_01af34d0(c, (uint32_t)x21, x22);
#else
    c->x[0] = x21;
    c->x[1] = x22;
    t12_call(c, 0x01af34d0ull, 0x01b1c59cull);
    uint64_t font_obj = c->x[0];
#endif

    float s8;
    if (font_obj != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)font_obj) + 0x58u);
        c->x[0] = font_obj;
        t12_call(c, vfn, 0x01b1c5acull);
        s8 = (float)(int32_t)(uint32_t)c->x[0];
    } else {
        s8 = 0.0f;
    }

    uint32_t is_large = t12_is_large_font(c, (uint32_t)x21, x22);
    float scale = ((is_large & 1u) != 0u) ? 2.0f : 1.0f;

    float s0   = m_ldf32(m, x19 + 0x10u) * scale;
    float s1   = m_ldf32(m, x20 + 0x30u);
    uint32_t cfg = m_ldp32(m, 0x042f4d60u);
    float s2   = m_ldf32(m, cfg + 0x1cu);
    float diff = s0 - s1;
    float prod = diff * s2;
    float lerp = s1 + prod;
    float base = m_ldf32(m, x19 + 0x44u);
    float out  = base + (s8 * lerp);

    v_set32(&c->v[0], f32_to_u32(out));
}

// ============================================================================
// 8. 0x02d9f220: eui::getCurrentCoreSlot (18 insns, 3.5% pc -> pure leaf!)
// ============================================================================

ACNH_HOT void hle_game_02d9f220(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cid = t12_get_sead_core_id(c, 0x02d9f248ull);
    uint32_t tbl = m_ldp32(m, 0x04321de8u);
    uint32_t idx = (cid < 3u) ? cid : 0u;
    c->x[0] = (uint64_t)m_ld32(m, tbl + (idx << 2));
}

// ============================================================================
// 9. 0x01527fe0: FieldGridSlot::getSlot (23 insns COLD, 2.1% wk, inlines 0x01ef8150)
// ============================================================================

ACNH_HOT void hle_game_01527fe0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w0  = m_ld32(m, x19 + 8u);

    // Inlined 0x01ef8150(w0) -> 0x01eecf20
    uint32_t g_ptr = m_ldp32(m, 0x042d3d78u);
    uint64_t mgr   = m_ld64(m, g_ptr);
    uint64_t base  = 0ull;
    if (mgr != 0ull) {
        uint32_t mgr32 = (uint32_t)mgr;
        if ((m_ld8(m, mgr32 + 0x26b2bu) & 1u) == 0u) {
            uint64_t x8 = m_ld64(m, mgr32 + 0xc0u);
            base = (x8 == 0ull) ? 0ull : (x8 + 0x70ull);
        } else {
            uint64_t sub = m_ld64(m, mgr32 + 0x60u);
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x38u);
            c->x[0] = sub;
            t12_call(c, vfn, 0x01ef8180ull);
            base = c->x[0];
        }
    }

    uint64_t slot_base = (base == 0ull || w0 > 7u)
        ? 0ull
        : (base + 0x17cd48ull + (uint64_t)((int64_t)(int32_t)w0 * 0xe3b8LL));

    int64_t  idx1 = (int64_t)(int32_t)m_ld32(m, x19 + 0x0cu);
    uint64_t r1   = slot_base + 0x1df8ull;
    uint64_t a1   = ((uint32_t)idx1 < 6u) ? (r1 + (uint64_t)(idx1 * 0x20d0LL)) : r1;

    int64_t  idx2 = (int64_t)(int32_t)m_ld32(m, x19 + 0x10u);
    uint64_t r2   = a1 + 0x70ull;
    uint64_t a2   = ((uint32_t)idx2 < 8u) ? (r2 + (uint64_t)(idx2 * 0x70LL)) : r2;

    c->x[0] = a2 + 0x38ull;
}

// ============================================================================
// 10. 0x031ff260: mc::JobPool::enqueue (96 insns COLD, 1.3% self)
//     Inlines 0x032012f0, 0x02967c40, 0x03200fb0; calls hle_sead_event_reset_signal
//     and T11 hle_game_031ff0e0 directly on Wii U.
// ============================================================================

static inline void t12_list_insert_back(uint8_t *m, uint64_t prev_node, uint64_t new_node) {
    uint64_t next_node = m_ld64(m, (uint32_t)prev_node);
    m_st64(m, (uint32_t)prev_node, new_node);
    m_st64(m, (uint32_t)new_node, next_node);
    m_st64(m, (uint32_t)new_node + 8u, prev_node);
    if (next_node != 0ull) {
        m_st64(m, (uint32_t)next_node + 8u, new_node);
    }
}

ACNH_HOT void hle_game_031ff260(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pool = (uint32_t)c->x[0];
    uint32_t arg  = (uint32_t)c->x[1];

    // Lock pool: vtable[+0x20](pool)
    uint64_t fn_lock = m_ld64(m, m_ldp32(m, pool) + 0x20u);
    c->x[0] = (uint64_t)pool;
    t12_call(c, fn_lock, 0x031ff288ull);

    uint64_t job = m_ld64(m, arg + 8u);
    if (job != 0ull) {
        int64_t  node_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
        uint32_t node_va  = (uint32_t)(job + (uint64_t)node_off);
        if (m_ld64(m, node_va + 8u) == 0ull && m_ld64(m, node_va) == 0ull) {
            uint8_t  max_p     = (uint8_t)(m_ld8(m, pool + 0x28u) - 1u);
            uint8_t  req_p     = m_ld8(m, arg);
            uint32_t prio      = (req_p > max_p) ? (uint32_t)max_p : (uint32_t)req_p;
            uint32_t old_count = m_ld32(m, pool + 0x20u);

            // Inlined 0x032012f0(job, prio)
            m_st8(m, (uint32_t)job + 8u, (uint8_t)prio);

            // Find nearest non-empty lower-index priority bucket tail
            uint32_t p        = prio;
            uint64_t prev_job = 0ull;
            while (p != 0u) {
                uint64_t arr = m_ld64(m, pool + 0x30u);
                uint32_t cap = m_ld32(m, pool + 0x28u);
                uint32_t q   = (p - 1u) & 0xffu;
                uint64_t ent = (cap > q) ? (arr + ((uint64_t)q << 6)) : arr;
                prev_job = m_ld64(m, (uint32_t)ent + 8u);
                p--;
                if (prev_job != 0ull) {
                    break;
                }
            }

            uint64_t job2 = m_ld64(m, arg + 8u);
            int64_t  off2 = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
            if (prev_job != 0ull) {
                t12_list_insert_back(m, prev_job + (uint64_t)off2, job2 + (uint64_t)off2);
                m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) + 1u);
            } else {
                t12_list_insert_back(m, (uint64_t)pool + 0x10ull, job2 + (uint64_t)off2);
                m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) + 1u);

                uint64_t arr = m_ld64(m, pool + 0x30u);
                uint32_t cap = m_ld32(m, pool + 0x28u);
                uint64_t ent = (cap > prio) ? (arr + ((uint64_t)prio << 6)) : arr;
                t12_sead_event_clear(c, ent + 0x10ull, 0x031ff388ull);
            }

            uint64_t arr = m_ld64(m, pool + 0x30u);
            uint32_t cap = m_ld32(m, pool + 0x28u);
            uint64_t ent = (cap > prio) ? (arr + ((uint64_t)prio << 6)) : arr;
            if (m_ld64(m, (uint32_t)ent + 8u) == 0ull) {
                m_st64(m, (uint32_t)ent + 8u, m_ld64(m, arg + 8u));
            }

            // Inlined 0x03200fb0(arg->job)
            m_st32(m, (uint32_t)m_ld64(m, arg + 8u) + 0x40u, 2u);

            if (old_count == 0u) {
                t12_sead_event_clear(c, (uint64_t)pool + 0x38ull, 0x031ff3c0ull);
            }

            // Unlock pool: vtable[+0x28](pool)
            uint64_t fn_unlock = m_ld64(m, m_ldp32(m, pool) + 0x28u);
            c->x[0] = (uint64_t)pool;
            t12_call(c, fn_unlock, 0x031ff3d0ull);

            // Kick / drain via 0x031ff0e0(pool)
            c->x[0] = (uint64_t)pool;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_031ff0e0(c);
#else
            t12_call(c, 0x031ff0e0ull, 0x031ff3d8ull);
#endif
            c->x[0] = 1ull;
            return;
        }
    }

    uint64_t fn_unlock = m_ld64(m, m_ldp32(m, pool) + 0x28u);
    c->x[0] = (uint64_t)pool;
    t12_call(c, fn_unlock, 0x031ff2b8ull);
    c->x[0] = 0ull;
}

// ============================================================================
// 11. 0x02a09530: sead::PtrArrayImpl::heapSort (100 insns, 1.1% self)
// ============================================================================

ACNH_HOT void hle_game_02a09530(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    int32_t  n    = (int32_t)m_ld32(m, self);
    if (n < 2) {
        return;
    }

    uint32_t arr = m_ldp32(m, self + 8u);
    uint64_t cmp = c->x[1];

    // Phase 1: build max-heap
    int64_t build_i = (int64_t)((uint32_t)n >> 1);
    do {
        int32_t  parent = (int32_t)build_i;
        build_i--;
        uint64_t val   = m_ld64(m, arr + ((uint32_t)build_i << 3));
        int32_t  child = parent << 1;
        int32_t  hole  = parent;

        while (child <= n) {
            if (child < n) {
                uint32_t p = arr + ((uint32_t)(child - 1) << 3);
                c->x[0] = m_ld64(m, p);
                c->x[1] = m_ld64(m, p + 8u);
                t12_call(c, cmp, 0x02a09594ull);
                hole = child | (int32_t)((uint32_t)c->x[0] >> 31);
            } else {
                hole = child;
            }
            c->x[0] = val;
            c->x[1] = m_ld64(m, arr + ((uint32_t)(hole - 1) << 3));
            t12_call(c, cmp, 0x02a095b0ull);
            if (((uint32_t)c->x[0] & 0x80000000u) == 0u) {
                hole = parent;
                break;
            }
            uint64_t moved = m_ld64(m, arr + ((uint32_t)(hole - 1) << 3));
            m_st64(m, arr + ((uint32_t)(parent - 1) << 3), moved);
            parent = hole;
            child  = hole << 1;
        }
        m_st64(m, arr + ((uint32_t)(hole - 1) << 3), val);
    } while (build_i > 0);

    // Phase 2: extract sorted elements
    int64_t cur_n = (int64_t)n;
    do {
        int64_t  end_n = cur_n - 1;
        uint32_t end_p = arr + ((uint32_t)end_n << 3);
        uint64_t root  = m_ld64(m, arr);
        uint64_t val   = m_ld64(m, end_p);
        m_st64(m, end_p, root);

        int32_t hole = 1;
        if (cur_n > 2) {
            int32_t parent = 1;
            int32_t child  = 2;
            while (cur_n > (int64_t)child) {
                if (end_n > (int64_t)child) {
                    uint32_t p = arr + ((uint32_t)(child - 1) << 3);
                    c->x[0] = m_ld64(m, p);
                    c->x[1] = m_ld64(m, p + 8u);
                    t12_call(c, cmp, 0x02a09640ull);
                    hole = child | (int32_t)((uint32_t)c->x[0] >> 31);
                } else {
                    hole = child;
                }
                c->x[0] = val;
                c->x[1] = m_ld64(m, arr + ((uint32_t)(hole - 1) << 3));
                t12_call(c, cmp, 0x02a0965cull);
                if (((uint32_t)c->x[0] & 0x80000000u) == 0u) {
                    hole = parent;
                    break;
                }
                uint64_t moved = m_ld64(m, arr + ((uint32_t)(hole - 1) << 3));
                m_st64(m, arr + ((uint32_t)(parent - 1) << 3), moved);
                parent = hole;
                child  = hole << 1;
            }
        }

        m_st64(m, arr + ((uint32_t)(hole - 1) << 3), val);
        cur_n = end_n;
    } while (cur_n >= 2);
}

// ============================================================================
// 12. 0x020bf820: World tile rotated grid projection (upgraded with 4-quadrant LUT
//                 + thread-safe 1-entry 0-ULP (u32_angle -> sinf, cosf) cache)
// 13. 0x020bf660: World tile rotated cell predicate (inlines 0x020bf820 + 0x020bbff0 + 0x020c1030)
// ============================================================================

// Exact IEEE-754 float bits for sinf/cosf((k << 30) * 0x30c90fdb) for k = 0, 1, 2, 3.
static const uint32_t k_t12_rot4_sin_bits[4] = {
    0x00000000u, // sin(0)      =  0.0f
    0x3f800000u, // sin(pi/2)   =  1.0f
    0xb3bbbd2eu, // sin(pi)     = -8.7422777e-8f
    0xbf800000u, // sin(3*pi/2) = -1.0f
};
static const uint32_t k_t12_rot4_cos_bits[4] = {
    0x3f800000u, // cos(0)      =  1.0f
    0xb33bbd2eu, // cos(pi/2)   = -4.3711388e-8f
    0xbf800000u, // cos(pi)     = -1.0f
    0x324cde2eu, // cos(3*pi/2) =  1.1924881e-8f
};

static __attribute__((noinline)) float t12_sinf_exact(float x) { return sinf(x); }
static __attribute__((noinline)) float t12_cosf_exact(float x) { return cosf(x); }

// Lock-free reader seqlock 1-entry (u32_angle, scale_bits) -> (sinf, cosf) cache.
// Writer uses out-of-line wiiu_atomic_lock(63u) -> ZERO lwarx/stwcx. in this TU.
typedef struct T12RotTrigCache {
    volatile uint32_t seq;
    uint32_t          raw_ang;
    uint32_t          scale_bits;
    float             sn;
    float             cs;
} T12RotTrigCache;

static T12RotTrigCache g_t12_rot_cache = { 0u, 0xffffffffu, 0u, 0.0f, 1.0f };

static inline void t12_rot_sincos(const uint8_t *m, uint32_t raw_ang, float *out_sn, float *out_cs) {
    uint32_t scale_bits = m_ld32(m, 0x039d63ccu);
    if (__builtin_expect((raw_ang & 0x3fffffffu) == 0u && scale_bits == 0x30c90fdbu, 1)) {
        uint32_t q = raw_ang >> 30;
        *out_sn = u32_to_f32(k_t12_rot4_sin_bits[q]);
        *out_cs = u32_to_f32(k_t12_rot4_cos_bits[q]);
        return;
    }

    uint32_t s1 = g_t12_rot_cache.seq;
    if (__builtin_expect((s1 & 1u) == 0u && s1 != 0u, 1)) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t ca  = g_t12_rot_cache.raw_ang;
        uint32_t ck  = g_t12_rot_cache.scale_bits;
        float    csn = g_t12_rot_cache.sn;
        float    ccs = g_t12_rot_cache.cs;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__builtin_expect(g_t12_rot_cache.seq == s1 && ca == raw_ang && ck == scale_bits, 1)) {
            *out_sn = csn;
            *out_cs = ccs;
            return;
        }
    }

    float ang = (float)raw_ang * u32_to_f32(scale_bits);
    float sn  = t12_sinf_exact(ang);
    float cs  = t12_cosf_exact(ang);

#ifndef GAME_HOT_HLE_STANDALONE
    wiiu_atomic_lock(63u);
#endif
    uint32_t s = g_t12_rot_cache.seq + 1u;
    g_t12_rot_cache.seq = s; // odd: write in progress
    __atomic_thread_fence(__ATOMIC_RELEASE);
    g_t12_rot_cache.raw_ang    = raw_ang;
    g_t12_rot_cache.scale_bits = scale_bits;
    g_t12_rot_cache.sn         = sn;
    g_t12_rot_cache.cs         = cs;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    g_t12_rot_cache.seq = s + 1u; // even: published
#ifndef GAME_HOT_HLE_STANDALONE
    wiiu_atomic_unlock(63u);
#endif

    *out_sn = sn;
    *out_cs = cs;
}

static inline bool t12_rot_project_impl(const uint8_t *m, uint32_t x21, uint32_t x22, uint32_t w4,
                                        uint32_t *out_ent, int32_t *out_x, int32_t *out_z) {
    uint32_t sub = m_ldp32(m, x21 + 8u);
    if (sub == 0u) {
        return false;
    }

    // Inlined 0x020bbf50(sub, w4)
    uint32_t slot_p = (w4 < 9u) ? (sub + 0x70u + (w4 << 3)) : (sub + 0x70u);
    uint32_t ent    = m_ldp32(m, slot_p);
    if (ent == 0u || m_ld8(m, ent + 0x48u) == 0u) {
        return false;
    }

    // Inlined 0x0156c270(area, x22)
    uint32_t area = (w4 < 9u) ? (x21 + 0x40u + w4 * 0x70u) : (x21 + 0x40u);
    int32_t  tx   = (int32_t)m_ld32(m, x22 + 8u);
    int32_t  tz   = (int32_t)m_ld32(m, x22 + 12u);
    if ((int32_t)m_ld32(m, area + 0x10u) > tx ||
        tx > (int32_t)m_ld32(m, area + 0x20u) ||
        (int32_t)m_ld32(m, area + 0x14u) > tz ||
        tz > (int32_t)m_ld32(m, area + 0x24u)) {
        return false;
    }

    int32_t ox = (int32_t)m_ld32(m, area + 0x58u);
    int32_t oz = (int32_t)m_ld32(m, area + 0x5cu);
    float   dx = (float)(int32_t)((uint32_t)tx - (uint32_t)ox);
    float   dz = (float)(int32_t)((uint32_t)tz - (uint32_t)oz);

    float sn, cs;
    t12_rot_sincos(m, m_ld32(m, x21 + 0x10u), &sn, &cs);

    float rx = (cs * dx) - (sn * dz);
    float rz = (sn * dx) + (cs * dz);

    *out_x   = arm_fcvtzs_f32(rx + ((rx >= 0.0f) ? 0.5f : -0.5f));
    *out_z   = arm_fcvtzs_f32(rz + ((rz >= 0.0f) ? 0.5f : -0.5f));
    if (out_ent) {
        *out_ent = ent;
    }
    return true;
}

ACNH_HOT void hle_game_t12_020bf820(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];

    if (x20 == 0u || x19 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    int32_t ox, oz;
    if (!t12_rot_project_impl(m, x21, x22, w4, NULL, &ox, &oz)) {
        c->x[0] = 0ull;
        return;
    }

    m_st32(m, x20, (uint32_t)ox);
    m_st32(m, x19, (uint32_t)oz);
    c->x[0] = 1ull;
}

ACNH_HOT void hle_game_020bf660(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];

    uint32_t ent = 0u;
    int32_t  ox = 0, oz = 0;
    if (!t12_rot_project_impl(m, x19, x1, 7u, &ent, &ox, &oz)) {
        c->x[0] = 0ull;
        return;
    }

    // Inlined 0x020bbff0(sub, 7, ox, oz) -> 0x020c1030(ent, ox, oz)
    uint32_t w = m_ld32(m, ent + 0x30u);
    if (w <= (uint32_t)ox) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t h = m_ld32(m, ent + 0x34u);
    if (h <= (uint32_t)oz) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t arr = m_ldp32(m, ent + 0x90u);
    int32_t  idx = (int32_t)(w * (uint32_t)oz + (uint32_t)ox);
    uint64_t obj = m_ld64(m, (uint32_t)((int64_t)arr + ((int64_t)idx << 3)));
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0xf0u);
    c->x[0] = obj;
    t12_call(c, vfn, 0x020c1068ull);

    uint8_t val = m_ld8(m, (uint32_t)c->x[0]);
    c->x[0] = (val != 0u) ? 1ull : 0ull;
}

// ============================================================================
// 14. 0x010700f0: 2D byte-grid decay sweep (31 insns, 0.27% self)
//     Exact ARM64 int8_t clamp `old in [1..128] ? old-1 : 0` on odd bytes [2*i + 1],
//     with 32-bit/64-bit odd-byte zero-skip to avoid dirtying L1D cache lines.
// ============================================================================

static inline uint8_t t12_decay_odd_byte(uint8_t v) {
    uint32_t w15 = (uint32_t)v - 1u;
    uint32_t w16 = (uint32_t)(int32_t)(int8_t)(w15 & 0xffu);
    return (uint8_t)(w15 & ~(w16 >> 7));
}

ACNH_HOT void hle_game_010700f0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    if (m_ld64(m, self + 0x280u) == 0ull) {
        return;
    }

    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    t12_call(c, 0x0106ffa0ull, 0x01070110ull);

    uint32_t h = m_ld32(m, self + 0x27cu);
    if (h == 0u) {
        return;
    }

    int32_t  w    = (int32_t)m_ld32(m, self + 0x278u);
    uint32_t grid = m_ldp32(m, self + 0x280u);

    if (__builtin_expect(w > 0 && (int32_t)h > 0, 1)) {
        uint64_t total64 = (uint64_t)(uint32_t)w * (uint64_t)h;
        if (__builtin_expect(total64 <= 0x7fffffffull, 1)) {
            uint32_t total = (uint32_t)total64;
            uint8_t *p     = m + grid;
            uint32_t i     = 0u;

            // 32-bit odd-byte zero-skip (processes 4 cells = 8 bytes per check, 2 cells = 4 bytes tail)
            const uint32_t odd_mask = ACNH_HOST_BE ? 0x00ff00ffu : 0xff00ff00u;
            for (; i + 4u <= total; i += 4u) {
                const acnh_u32u *q = (const acnh_u32u *)(p + (i << 1));
                uint32_t u0 = q[0];
                uint32_t u1 = q[1];
                if (__builtin_expect(((u0 | u1) & odd_mask) == 0u, 1)) {
                    continue;
                }
                uint8_t *cell = p + (i << 1);
                if ((u0 & odd_mask) != 0u) {
                    if (cell[1] != 0u) cell[1] = t12_decay_odd_byte(cell[1]);
                    if (cell[3] != 0u) cell[3] = t12_decay_odd_byte(cell[3]);
                }
                if ((u1 & odd_mask) != 0u) {
                    if (cell[5] != 0u) cell[5] = t12_decay_odd_byte(cell[5]);
                    if (cell[7] != 0u) cell[7] = t12_decay_odd_byte(cell[7]);
                }
            }
            for (; i + 2u <= total; i += 2u) {
                uint32_t u0 = *(const acnh_u32u *)(p + (i << 1));
                if ((u0 & odd_mask) == 0u) {
                    continue;
                }
                uint8_t *cell = p + (i << 1);
                if (cell[1] != 0u) cell[1] = t12_decay_odd_byte(cell[1]);
                if (cell[3] != 0u) cell[3] = t12_decay_odd_byte(cell[3]);
            }
            for (; i < total; i++) {
                uint8_t *cell = p + (i << 1);
                if (cell[1] != 0u) {
                    cell[1] = t12_decay_odd_byte(cell[1]);
                }
            }
            return;
        }
    }

    // Exact scalar fallback for degenerate non-positive w or huge h
    uint32_t y = 0u;
    uint32_t x = 0u;
    do {
        int32_t  idx  = (int32_t)(y * (uint32_t)w + x);
        uint32_t addr = (uint32_t)((int64_t)grid + ((int64_t)idx << 1));
        uint8_t  v    = m_ld8(m, addr + 1u);
        m_st8(m, addr + 1u, t12_decay_odd_byte(v));
        if ((int32_t)(x + 1u) >= w) {
            x = 0u;
            y++;
        } else {
            x++;
        }
    } while (x != 0u || y != h);
}

// ============================================================================
// 15. 0x019f11a0: 2x2 tile clearance loop (125 insns, 0.21% self)
//     Inlines all 10 0x0152* rect/iter helpers + calls T11 hle_game_019f2ad0 directly!
// ============================================================================

ACNH_HOT void hle_game_019f11a0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t ix = (uint32_t)c->x[0];
    uint32_t iz = (uint32_t)c->x[1];
    float    s8 = v_getf32(&c->v[0], 0);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    uint32_t pos_va   = sp_va + 0x08u; // 16 bytes: vtable + ix + iz
    uint32_t cur_va   = sp_va + 0x20u; // 16 bytes: vtable + cx + cy
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl_coord = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, pos_va, vtbl_coord);
    m_st32(m, pos_va + 8u,  ix);
    m_st32(m, pos_va + 12u, iz);

    c->x[0] = (uint64_t)ix;
    c->x[1] = (uint64_t)iz;
    v_set32(&c->v[0], f32_to_u32(s8));
    t12_call(c, 0x019f0c80ull, 0x019f11d4ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    c->x[0] = (uint64_t)pos_va;
    t12_call(c, 0x011879a0ull, 0x019f11e0ull);
    float s9 = v_getf32(&c->v[0], 0);

    c->x[0] = (uint64_t)pos_va;
    c->x[1] = m_ld64(m, 0x042efb18u);
    t12_call(c, 0x019f2c10ull, 0x019f11f4ull);
    uint32_t ok_flag = (uint32_t)c->x[0];

    // Exact ARM64 fcmp + cset le (!(s9 > hi), true on NaN) + b.mi (s9 < lo, false on NaN)
    float hi    = s8 + 5.0f;
    float lo    = s8 + (-15.0f);
    uint32_t w8 = !(s9 > hi) ? 1u : 0u;
    if (s9 < lo || ((w8 | ok_flag) & 1u) == 0u) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    int32_t rx = (int32_t)m_ld32(m, pos_va + 8u);
    int32_t ry = (int32_t)m_ld32(m, pos_va + 12u);

    int32_t ax = rx - (((rx < 0) ? (rx + 1) : rx) & ~1);
    int32_t ay = ry - (((ry < 0) ? (ry + 1) : ry) & ~1);
    int32_t bx = (ax == 1) ? (rx - 1) : rx;
    int32_t by = (ay == 1) ? (ry - 1) : ry;

    m_st64(m, cur_va, vtbl_coord);

    uint32_t result = 1u;
    for (int32_t dy = 0; dy < 2; dy++) {
        int32_t cy = by + dy;
        for (int32_t dx = 0; dx < 2; dx++) {
            int32_t cx = bx + dx;
            m_st32(m, cur_va + 8u,  (uint32_t)cx);
            m_st32(m, cur_va + 12u, (uint32_t)cy);
            c->x[0] = (uint64_t)cur_va;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_019f2ad0(c);
#else
            t12_call(c, 0x019f2ad0ull, 0x019f1344ull);
#endif
            if ((c->x[0] & 1ull) != 0ull) {
                result = 0u;
                goto done;
            }
        }
    }

done:
    c->sp   = saved_sp;
    c->x[0] = (uint64_t)result;
}

// ============================================================================
// 16. 0x01050910: 3-way Color4f::lerp (34 insns, 0.25% self, inlines 0x029a5e70)
// ============================================================================

ACNH_HOT void hle_game_01050910(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t dst  = (uint32_t)c->x[0];
    uint32_t src1 = (uint32_t)c->x[1];
    uint32_t src2 = (uint32_t)c->x[2];
    float    t    = v_getf32(&c->v[0], 0);

    uint64_t fn1 = m_ld64(m, m_ldp32(m, src1) + 0xf0u);
    c->x[0] = (uint64_t)src1;
    t12_call(c, fn1, 0x01050940ull);
    uint32_t c1 = (uint32_t)c->x[0];

    uint64_t fn2 = m_ld64(m, m_ldp32(m, src2) + 0xf0u);
    c->x[0] = (uint64_t)src2;
    t12_call(c, fn2, 0x01050954ull);
    uint32_t c2 = (uint32_t)c->x[0];

    uint64_t fn0 = m_ld64(m, m_ldp32(m, dst) + 0xf0u);
    c->x[0] = (uint64_t)dst;
    t12_call(c, fn0, 0x01050968ull);
    uint32_t cd = (uint32_t)c->x[0];

    // Inlined 0x029a5e70(cd, c1, c2, t): exact channel order +0x0c, +0x00, +0x04, +0x08
    float ct = (t < 0.0f) ? 0.0f : arm_fmin_f32(t, 1.0f);

    float a1 = m_ldf32(m, c1 + 0x0cu), a2 = m_ldf32(m, c2 + 0x0cu);
    m_stf32(m, cd + 0x0cu, a1 + (ct * (a2 - a1)));

    float r1 = m_ldf32(m, c1 + 0x00u), r2 = m_ldf32(m, c2 + 0x00u);
    m_stf32(m, cd + 0x00u, r1 + (ct * (r2 - r1)));

    float g1 = m_ldf32(m, c1 + 0x04u), g2 = m_ldf32(m, c2 + 0x04u);
    m_stf32(m, cd + 0x04u, g1 + (ct * (g2 - g1)));

    float b1 = m_ldf32(m, c1 + 0x08u), b2 = m_ldf32(m, c2 + 0x08u);
    m_stf32(m, cd + 0x08u, b1 + (ct * (b2 - b1)));

    m_st32(m, dst + 0x20u, m_ld32(m, dst + 0x20u) | 0x01000000u);
}

// ============================================================================
// 19. 0x01037a50: 2-insn offset getter (x0 + 0x24)
// ============================================================================

ACNH_HOT void hle_game_01037a50(Cpu *c) {
    c->x[0] = c->x[0] + 0x24ull;
}

// ============================================================================
// 20. 0x0101e660: MSBT dialogue tag stack processor (156L COLD main_p0, 50 callers)
//     Inlines 0x010220e0 (`(ch | 1) == 0x0f`).
// ============================================================================

ACNH_HOT void hle_game_0101e660(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    if (m_ld32(m, self + 0x1e8u) > 9u) {
        return;
    }

    uint64_t fn28 = m_ld64(m, m_ldp32(m, self) + 0x28u);
    c->x[0] = (uint64_t)self;
    t12_call(c, fn28, 0x0101e694ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return;
    }

    uint64_t default_vtbl = m_ld64(m, 0x042d1478u) + 0x10ull;
    uint64_t slot0        = (uint64_t)self + 8ull;

    for (;;) {
        int32_t w8 = (int32_t)m_ld32(m, self + 0x1e8u);
        for (;;) {
            uint64_t slot = ((uint32_t)w8 < 10u)
                ? (slot0 + (uint64_t)((int64_t)w8 * 0x30LL))
                : slot0;
            uint64_t cur_ptr = m_ld64(m, (uint32_t)slot);
            uint16_t ch      = m_ld16(m, (uint32_t)cur_ptr);
            if (ch != 0u && cur_ptr != m_ld64(m, (uint32_t)slot + 8u)) {
                // Non-empty character/tag in current frame (L_101e73c)
                if ((uint32_t)w8 <= 9u) {
                    uint64_t p  = m_ld64(m, (uint32_t)(slot0 + (uint64_t)((int64_t)w8 * 0x30LL)));
                    uint16_t c0 = m_ld16(m, (uint32_t)p);
                    // Inlined 0x010220e0(c0): (c0 | 1) == 0x0f (MSBT tag escape 0x0e / 0x0f)
                    if ((uint32_t)(c0 | 1u) == 0x0fu) {
                        c->x[0] = (uint64_t)self;
                        t12_call(c, 0x0101e880ull, 0x0101e760ull);
                        if (m_ld32(m, self + 0x200u) != 0u) {
                            goto L_unwind_all;
                        }
                        goto L_check_continue;
                    }
                    w8 = (int32_t)m_ld32(m, self + 0x1e8u);
                }

                // Normal character dispatch (L_101e774)
                uint64_t cslot = ((uint32_t)w8 < 10u)
                    ? (slot0 + (uint64_t)((int64_t)w8 * 0x30LL))
                    : slot0;
                uint64_t sp = m_ld64(m, (uint32_t)cslot);
                uint16_t cc = m_ld16(m, (uint32_t)sp);
                m_st64(m, self + 0x1f0u, sp + 2ull);
                uint64_t fn30 = m_ld64(m, m_ldp32(m, self) + 0x30u);
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)cc;
                t12_call(c, fn30, 0x0101e7a0ull);
                m_st64(m, (uint32_t)cslot, m_ld64(m, self + 0x1f0u));
                goto L_check_continue;
            }

            // End of current frame (L_101e6dc)
            if (w8 == 0) {
                m_st64(m, self + 0x1f8u, m_ld64(m, self + 8u));
            } else if (w8 < 0) {
                goto L_tail_finish;
            }

            uint64_t sub   = slot + 0x10ull;
            uint64_t fn_s1 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x10u);
            c->x[0] = sub;
            t12_call(c, fn_s1, 0x0101e708ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t fn_s0 = m_ld64(m, m_ldp32(m, (uint32_t)sub));
                c->x[0] = sub;
                t12_call(c, fn_s0, 0x0101e71cull);
            }
            m_st64(m, (uint32_t)slot + 0x00u, 0ull);
            m_st64(m, (uint32_t)slot + 0x08u, 0ull);
            m_st64(m, (uint32_t)slot + 0x10u, default_vtbl);

            int32_t old_w9 = (int32_t)m_ld32(m, self + 0x1e8u);
            w8 = old_w9 - 1;
            m_st32(m, self + 0x1e8u, (uint32_t)w8);
            if (old_w9 <= 0) {
                goto L_tail_finish;
            }
        }

    L_check_continue:;
        fn28 = m_ld64(m, m_ldp32(m, self) + 0x28u);
        c->x[0] = (uint64_t)self;
        t12_call(c, fn28, 0x0101e7b8ull);
        if ((c->x[0] & 1ull) == 0ull) {
            return;
        }
    }

L_unwind_all:;
    {
        int32_t w8 = (int32_t)m_ld32(m, self + 0x1e8u);
        for (;;) {
            if (w8 == 0) {
                m_st64(m, self + 0x1f8u, m_ld64(m, self + 8u));
            } else if (w8 < 0) {
                break;
            }
            uint64_t slot = ((uint32_t)w8 < 10u)
                ? (slot0 + (uint64_t)((int64_t)w8 * 0x30LL))
                : slot0;
            uint64_t sub   = slot + 0x10ull;
            uint64_t fn_s1 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x10u);
            c->x[0] = sub;
            t12_call(c, fn_s1, 0x0101e820ull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t fn_s0 = m_ld64(m, m_ldp32(m, (uint32_t)sub));
                c->x[0] = sub;
                t12_call(c, fn_s0, 0x0101e834ull);
            }
            m_st64(m, (uint32_t)slot + 0x00u, 0ull);
            m_st64(m, (uint32_t)slot + 0x08u, 0ull);
            m_st64(m, (uint32_t)slot + 0x10u, default_vtbl);

            int32_t old_w9 = (int32_t)m_ld32(m, self + 0x1e8u);
            w8 = old_w9 - 1;
            m_st32(m, self + 0x1e8u, (uint32_t)w8);
            if (old_w9 <= 0) {
                break;
            }
        }
    }

L_tail_finish:;
    {
        uint64_t fn20 = m_ld64(m, m_ldp32(m, self) + 0x20u);
        c->x[0] = (uint64_t)self;
        t12_call(c, fn20, c->x[30]);
    }
}

// W28: Endian-aware PPC32 rA==0 atomic 32-bit fetch-OR into Little-Endian guest memory.
// Byte-swaps le_mask into host Big-Endian word order on Wii U so concurrent cores setting
// distinct bits in the same 32-bit FieldUnit bitset word NEVER lose a bit!
// Read-only fast-skip avoids dirtying L1D cache lines or bus lwarx traffic when bit is already set.
static inline void t12_atomic_or32_guest_le(Cpu *c, uint32_t guest_va, uint32_t le_mask) {
    uint8_t *m = c->mem;
    if (__builtin_expect((guest_va & 3u) == 0u, 1)) {
#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
        uint32_t           be_mask = __builtin_bswap32(le_mask);
        volatile uint32_t *ptr     = (volatile uint32_t *)(m + guest_va);
        if (__builtin_expect((*ptr & be_mask) == be_mask, 0)) {
            return;
        }
        uint32_t tmp;
        __asm__ __volatile__(
            "1: lwarx  %0, 0, %2\n\t"
            "   or     %0, %0, %3\n\t"
            "   stwcx. %0, 0, %2\n\t"
            "   bne-   1b"
            : "=&r"(tmp), "+m"(*ptr)
            : "r"(ptr), "r"(be_mask)
            : "cc", "memory"
        );
#else
        uint32_t           host_mask = ACNH_HOST_BE ? __builtin_bswap32(le_mask) : le_mask;
        volatile uint32_t *ptr       = (volatile uint32_t *)(m + guest_va);
        if (__builtin_expect((__atomic_load_n(ptr, __ATOMIC_RELAXED) & host_mask) == host_mask, 0)) {
            return;
        }
        __atomic_fetch_or(ptr, host_mask, __ATOMIC_RELAXED);
#endif
        return;
    }
    (void)t12_atomic_and_or32(c, guest_va, 0xffffffffu, le_mask);
}

// ============================================================================
// 24. 0x014ddf40: FieldUnitBitset::setRect (atomic HLE — unlocks Villager P1 SMP!)
// 25. 0x014de080: FieldUnitBitset::setCircle (atomic HLE — unlocks Villager P1 SMP!)
//     Exact bit-for-bit replacement of non-atomic LDR+ORR+STR into shared FieldUnit
//     bitsets (0x42e62f8 / 0x42d7428 / 0x42e94d8 / 0x42e5fe8 / 0x42e94e0 / 0x42d7420).
// ============================================================================

// Inlined 0x0152b280: world (x, z) -> FieldUnit (ux, uz) (exact ARM64 fcvtzs->scvtf->/5.0f->fcvtzs)
static inline void t12_world_pos_to_unit_xz(float x, float z, int32_t *out_ux, int32_t *out_uz) {
    int32_t ix = (int32_t)x;
    int32_t ux = (int32_t)((float)ix / 5.0f) - ((x < 0.0f) ? 1 : 0);
    int32_t iz = (int32_t)z;
    int32_t uz = (int32_t)((float)iz / 5.0f) - ((z < 0.0f) ? 1 : 0);
    *out_ux = ux;
    *out_uz = uz;
}

static inline uint32_t t12_bitset_set_rect_atomic(Cpu *c, uint32_t bitset,
                                                  uint32_t min_x, uint32_t min_z,
                                                  uint32_t max_x, uint32_t max_z) {
    const uint8_t *m = c->mem;
    uint32_t cur_x = min_x;
    uint32_t cur_z = min_z;
    uint32_t end_x = min_x;
    uint32_t end_z = (uint32_t)((int32_t)max_z + 1);

    uint32_t any_new = 0u;
    while (cur_x != end_x || cur_z != end_z) {
        if (cur_x <= 0x11fu && cur_z <= 0xffu) {
            uint32_t idx = cur_z * 0x120u + cur_x;
            if (__builtin_expect((idx >> 13) <= 8u, 1)) {
                uint32_t mask    = 1u << (idx & 31u);
                uint32_t word_va = bitset + ((idx >> 5) << 2);
                t12_atomic_or32_guest_le(c, word_va + 8u, mask);
                if ((m_ld32(m, word_va + 0x2410u) & mask) == 0u) {
                    any_new = 1u;
                }
            } else {
                any_new = 1u;
            }
        }
        if ((int32_t)cur_x < (int32_t)max_x) {
            cur_x = (uint32_t)((int32_t)cur_x + 1);
        } else {
            cur_x = min_x;
            cur_z = (uint32_t)((int32_t)cur_z + 1);
        }
    }
    return any_new & 1u;
}

ACNH_HOT void hle_game_014ddf40(Cpu *c) {
    const uint8_t *m      = c->mem;
    uint32_t       bitset = (uint32_t)c->x[0];
    uint32_t       box    = (uint32_t)c->x[1];

    uint32_t min_x = m_ld32(m, box + 0x10u); // [box + 8 + 8]
    uint32_t min_z = m_ld32(m, box + 0x14u); // [box + 8 + 12]
    uint32_t max_x = m_ld32(m, box + 0x20u); // [box + 0x18 + 8]
    uint32_t max_z = m_ld32(m, box + 0x24u); // [box + 0x18 + 12]

    c->x[0] = (uint64_t)t12_bitset_set_rect_atomic(c, bitset, min_x, min_z, max_x, max_z);
}

ACNH_HOT void hle_game_014de080(Cpu *c) {
    const uint8_t *m      = c->mem;
    uint32_t       bitset = (uint32_t)c->x[0];
    uint32_t       pos_va = (uint32_t)c->x[1];
    float          s0     = v_getf32(&c->v[0], 0);
    float          abs_s0 = (s0 < 0.0f) ? u32_to_f32(f32_to_u32(s0) ^ 0x80000000u) : s0;
    float          thresh = m_ldf32(m, 0x039d6484u);
    float          px     = m_ldf32(m, pos_va + 0u);
    float          pz     = m_ldf32(m, pos_va + 8u);

    uint32_t res = 0u;
    // Exact ARM64: fcmp s1, s2; b.pl #0x14de11c -> single-point path iff abs_s0 < thresh (not NaN)
    if (abs_s0 < thresh) {
        int32_t ux, uz;
        t12_world_pos_to_unit_xz(px, pz, &ux, &uz);
        uint32_t uux = (uint32_t)ux;
        uint32_t uuz = (uint32_t)uz;
        if (uux <= 0x11fu && uuz <= 0xffu) {
            uint32_t idx = uuz * 0x120u + uux;
            if (__builtin_expect((idx >> 13) <= 8u, 1)) {
                uint32_t mask    = 1u << (idx & 31u);
                uint32_t word_va = bitset + ((idx >> 5) << 2);
                t12_atomic_or32_guest_le(c, word_va + 8u, mask);
                res = ((m_ld32(m, word_va + 0x2410u) & mask) == 0u) ? 1u : 0u;
            } else {
                res = 1u;
            }
        }
    } else {
        // Inlined 0x0152bef0 + 0x014ddf40 + 0x0152c0e0 (pure leaf, 0 guest calls!)
        float r = (s0 >= 0.0f) ? s0 : 0.0f;
        int32_t ux0, uz0, ux1, uz1;
        t12_world_pos_to_unit_xz(px - r, pz - r, &ux0, &uz0);
        t12_world_pos_to_unit_xz(r + px, r + pz, &ux1, &uz1);
        int32_t min_x = (ux0 < ux1) ? ux0 : ux1;
        int32_t max_x = (ux0 < ux1) ? ux1 : ux0;
        int32_t min_z = (uz0 < uz1) ? uz0 : uz1;
        int32_t max_z = (uz0 < uz1) ? uz1 : uz0;
        res = t12_bitset_set_rect_atomic(c, bitset,
                                         (uint32_t)min_x, (uint32_t)min_z,
                                         (uint32_t)max_x, (uint32_t)max_z);
    }

    c->x[0] = (uint64_t)(res & 1u);
}

// ============================================================================
// 26. 0x0103fef0: ActorHandle::lock (78 insns; inlines 0x01062e50 + direct TLS)
// 27. 0x017f95b0: ItemEquipChildActor::calcPhase1 (76 insns; instant [this+0x280]!=0 return)
// 28. 0x014dca10: SyncAnimFieldActor::calcPhase1 (30 insns; instant non-master return)
// ============================================================================

static inline uint64_t t12_actor_map_find(const uint8_t *m, uint32_t map_va,
                                          uint32_t actor_id, uint32_t allow_dead) {
    if (actor_id == 0u) {
        return 0ull;
    }
    uint32_t arr   = m_ldp32(m, map_va + 8u);
    uint32_t slot  = (actor_id >> 20) & 0xfffu;
    uint64_t actor = m_ld64(m, arr + (slot << 3));
    if (actor == 0ull) {
        return 0ull;
    }
    if ((allow_dead & 1u) == 0u && (m_ld32(m, (uint32_t)actor + 0x248u) & 2u) != 0u) {
        return 0ull;
    }
    if (m_ld32(m, (uint32_t)actor + 0x230u) != actor_id) {
        return 0ull;
    }
    return actor;
}

static void t12_actor_handle_lock_impl(Cpu *c, uint32_t out_va, uint32_t tgt_id_va,
                                       uint32_t caller_id_va, uint32_t flags) {
    uint8_t *m   = c->mem;
    uint32_t flg = flags & 1u;

    m_st64(m, out_va + 0u, 0ull);
    m_st16(m, out_va + 8u, 0u);
    m_st8(m, out_va + 10u, 1u);
    m_st8(m, out_va + 11u, (uint8_t)flg);

    uint32_t mgr_pp = m_ldp32(m, 0x042d0de0u);
    uint32_t mgr    = m_ldp32(m, mgr_pp);
    if (mgr == 0u) {
        m_st8(m, out_va + 10u, 0u);
        return;
    }

    uint64_t actor = t12_actor_map_find(m, m_ldp32(m, mgr + 0x1c0u), m_ld32(m, tgt_id_va), flg);
    m_st64(m, out_va + 0u, actor);

    // Query current thread priority via sead ThreadMgr TLS slot ([0x042d1f90]->0x68)
    uint32_t tmgr = m_ldp32(m, m_ldp32(m, 0x042d1f90u));
    uint32_t slot = m_ld32(m, tmgr + 0x68u);
    uint32_t tp   = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t thr  = m_ld64(m, tp + 0x80u + (slot << 3));
    uint64_t fn60 = m_ld64(m, m_ldp32(m, (uint32_t)thr) + 0x60u);
    c->x[0] = thr;
    t12_call(c, fn60, 0x0103ff6cull);
    int32_t prio = (int32_t)(uint32_t)c->x[0];

    uint32_t mgr2 = m_ldp32(m, mgr_pp);
    if (prio >= 0x11) {
        uint32_t st = m_ld32(m, mgr2 + 0x5d0u);
        if (st > 4u || ((0x1au >> st) & 1u) == 0u) {
            m_st8(m, out_va + 10u, 0u);
            uint64_t a = m_ld64(m, out_va);
            if (a != 0ull) {
                m_st8(m, out_va + 8u, (m_ld32(m, (uint32_t)a + 0x150u) == 1u) ? 1u : 0u);
                m_st8(m, out_va + 9u, (uint8_t)((m_ld32(m, (uint32_t)a + 0x248u) >> 4) & 1u));
            }
            return;
        }
    }

    uint32_t mgr3 = m_ldp32(m, mgr_pp);
    uint32_t ph   = m_ld32(m, mgr3 + 0x270u);
    if (ph != 0xffffffffu && ph != 1u) {
        uint64_t tgt = m_ld64(m, out_va);
        if (tgt == 0ull) {
            return;
        }
        uint64_t caller = t12_actor_map_find(m, m_ldp32(m, mgr3 + 0x1c0u),
                                             m_ld32(m, caller_id_va), 0u);
        if (caller == 0ull) {
            m_st8(m, out_va + 10u, 0u);
            return;
        }
        if (m_ld32(m, tgt_id_va) != m_ld32(m, caller_id_va)) {
            tgt = m_ld64(m, out_va);
            if (m_ld32(m, (uint32_t)caller + 0x24cu) == m_ld32(m, (uint32_t)tgt + 0x24cu)) {
                m_st8(m, out_va + 10u, 0u);
                return;
            }
        }
    }

    uint64_t a = m_ld64(m, out_va);
    if (a != 0ull) {
        m_st8(m, out_va + 8u, (m_ld32(m, (uint32_t)a + 0x150u) == 1u) ? 1u : 0u);
        m_st8(m, out_va + 9u, (uint8_t)((m_ld32(m, (uint32_t)a + 0x248u) >> 4) & 1u));
    }
}

ACNH_HOT void hle_game_0103fef0(Cpu *c) {
    t12_actor_handle_lock_impl(c, (uint32_t)c->x[0], (uint32_t)c->x[1],
                               (uint32_t)c->x[2], (uint32_t)c->x[3]);
}

ACNH_HOT void hle_game_017f95b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if (__builtin_expect(m_ld8(m, self + 0x280u) != 0u, 1)) {
        return;
    }

    uint64_t p88 = m_ld64(m, self + 0x88u);
    if (p88 == 0ull) {
        m_st8(m, self + 0x280u, 1u);
        return;
    }
    c->x[0] = p88;
    t12_call(c, 0x0103c190ull, 0x017f95e8ull);
    if (c->x[0] == 0ull) {
        m_st8(m, self + 0x280u, 1u);
        return;
    }

    // Inlined 0x0103c3e0(c->x[0])
    uint32_t owner_id = m_ld32(m, m_ldp32(m, (uint32_t)c->x[0] + 0x48u) + 0x230u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    m_st32(m, sp_va + 0x28u, owner_id);
    m_st32(m, sp_va + 0x08u, m_ld32(m, self + 0x230u));
#ifndef GAME_HOT_HLE_STANDALONE
    t12_actor_handle_lock_impl(c, sp_va + 0x10u, sp_va + 0x28u, sp_va + 0x08u, 0u);
#else
    c->x[0] = (uint64_t)(sp_va + 0x10u);
    c->x[1] = (uint64_t)(sp_va + 0x28u);
    c->x[2] = (uint64_t)(sp_va + 0x08u);
    c->x[3] = 0ull;
    t12_call(c, 0x0103fef0ull, 0x017f9610ull);
#endif

    uint64_t tgt = m_ld64(m, sp_va + 0x10u);
    if (tgt != 0ull && m_ld8(m, sp_va + 0x18u) != 0u &&
        m_ld8(m, sp_va + 0x1au) != 0u && m_ld8(m, sp_va + 0x19u) != 0u) {
        m_st8(m, self + 0x280u, 1u);
        uint64_t obj = m_ld64(m, m_ldp32(m, (uint32_t)tgt + 0x60u) + 0x48u);
        uint32_t g_va = m_ldp32(m, 0x042d26b8u);
        if (__builtin_expect((t12_lda8(c, g_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)g_va;
            t12_call(c, 0x0320e3e0ull, 0x017f96b8ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti = m_ld64(m, 0x042d1dd0u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042d26c0u), rtti);
                c->x[0] = (uint64_t)g_va;
                t12_call(c, 0x0320e3f0ull, 0x017f96e8ull);
            }
        }
        if (obj != 0ull) {
            uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u);
            c->x[0] = obj;
            c->x[1] = m_ld64(m, 0x042d26c0u);
            t12_call(c, fn20, 0x017f9668ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st8(m, self + 0x281u, 1u);
            }
        }
    }

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_014dca10(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if ((m_ld32(m, self + 0x248u) & 0x80u) == 0u && m_ld8(m, self + 0x275u) != 0u) {
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x010295b0ull, c->x[30]);
        return;
    }
    if (__builtin_expect(m_ld8(m, self + 0x274u) == 0u, 1)) {
        return;
    }

    float s8 = 0.0f;
    uint64_t mcomp = m_ld64(m, self + 0x60u);
    if (mcomp != 0ull) {
        uint64_t model = m_ld64(m, (uint32_t)mcomp + 0x890u);
        if (model != 0ull) {
            c->x[0] = model;
            c->x[1] = 0ull;
            t12_call(c, 0x02661d10ull, 0x014dca54ull);
            s8 = v_getf32(&c->v[0], 0);
        }
    }
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
    c->x[1] = 0ull;
    t12_call(c, 0x01565070ull, 0x014dca6cull);
    if (c->x[0] != 0ull) {
        uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0xb8u);
        if (p != 0ull) {
            m_stf32(m, (uint32_t)p + 0x6d0u, s8);
        }
    }
}

// ============================================================================
// 29. 0x01114dd0: CameraActor::calcTargetBounds   (411 insns pure float math!)
// 30. 0x01114910: CameraActor::calcLookAtAndBounds (303 insns, direct -> 0x01114dd0 + 0x011343d0)
// 31. 0x01102e50: CameraActor::updateViewMtx      (27 insns, inlines 0x01134440 -> 0x0103fef0)
// 32. 0x01116d90: CameraActor::calcPhase2         (220 insns, grp Top-2 #2: 0.69ms Island / 0.45ms Title!)
// ============================================================================

// Exact inlined 0x0101c360 (sin) / 0x0101c3a0 (cos) 256-entry sead trig LUT interpolation
static inline float t12_sead_sin_u32(const uint8_t *m, uint32_t ang) {
    uint32_t lut = m_ldp32(m, 0x042d1428u);
    uint32_t idx = ang >> 24;
    float    f   = (float)(ang & 0xffffffu);
    float    s0  = m_ldf32(m, lut + (idx << 4) + 0u);
    float    s1  = m_ldf32(m, lut + (idx << 4) + 4u);
    float    k   = m_ldf32(m, 0x039d5c7cu);
    return s0 + ((s1 * f) * k);
}

static inline float t12_sead_cos_u32(const uint8_t *m, uint32_t ang) {
    uint32_t lut = m_ldp32(m, 0x042d1428u);
    uint32_t idx = ang >> 24;
    float    f   = (float)(ang & 0xffffffu);
    float    s0  = m_ldf32(m, lut + (idx << 4) + 8u);
    float    s1  = m_ldf32(m, lut + (idx << 4) + 12u);
    float    k   = m_ldf32(m, 0x039d5c7cu);
    return s0 + ((s1 * f) * k);
}

static void t12_cam_calc_target_bounds_impl(Cpu *c, uint32_t self, uint32_t focus_va) {
    uint8_t *m   = c->mem;
    uint32_t box = self + 0x1d354u;
    int32_t  cnt = (int32_t)m_ld32(m, self + 0x350u);

    float    s0  = m_ldf32(m, box + 0x00u);
    float    s1  = m_ldf32(m, box + 0x0cu);
    uint32_t w21 = 0u;
    int      valid_box = 0;

    if (cnt >= 2) {
        w21 = (m_ld8(m, self + 0x1de85u) != 0u) ? 1u : 0u;
        if (!(s0 > s1)) {
            float y0 = m_ldf32(m, box + 0x04u);
            float y1 = m_ldf32(m, box + 0x10u);
            if (!(y0 > y1)) {
                float z0 = m_ldf32(m, box + 0x08u);
                float z1 = m_ldf32(m, box + 0x14u);
                if (!(z0 > z1)) {
                    valid_box = 1;
                }
            }
        }
    } else {
        w21 = 0u;
        if (s0 <= s1) {
            float y0 = m_ldf32(m, box + 0x04u);
            float y1 = m_ldf32(m, box + 0x10u);
            if (!(y0 > y1)) {
                float z0 = m_ldf32(m, box + 0x08u);
                float z1 = m_ldf32(m, box + 0x14u);
                if (!(z0 > z1)) {
                    valid_box = 1;
                }
            }
        }
    }

    if (valid_box) {
        if (w21 != 0u) {
            float z0  = m_ldf32(m, box + 0x08u);
            float z1  = m_ldf32(m, box + 0x14u);
            float cx  = (s0 + s1) * 0.5f;
            float cz  = (z0 + z1) * 0.5f;
            float cz5 = cz + (-5.0f);
            s1        = cx + m_ldf32(m, 0x039d5f2cu);
            s0        = cx + m_ldf32(m, 0x039d5bfcu);
            float zm0 = cz5 + (-30.0f);
            float zm1 = cz5 + 30.0f;
            m_st32(m, box + 0x04u, 0x7f7fffffu);
            m_st32(m, box + 0x10u, 0xff7fffffu);
            m_stf32(m, box + 0x00u, s0);
            m_stf32(m, box + 0x08u, zm0);
            m_stf32(m, box + 0x0cu, s1);
            m_stf32(m, box + 0x14u, zm1);
        } else {
            m_st32(m, box + 0x00u, 0x7f7fffffu);
            m_st32(m, box + 0x04u, 0x7f7fffffu);
            m_st32(m, box + 0x08u, 0x7f7fffffu);
            m_st32(m, box + 0x0cu, 0xff7fffffu);
            m_st32(m, box + 0x10u, 0xff7fffffu);
            m_st32(m, box + 0x14u, 0xff7fffffu);
            s0 = m_ldf32(m, 0x039d60c8u);
            s1 = m_ldf32(m, 0x039d6394u);
        }
    }

    // Build camera-basis rotation matrix from [self+0x1dcb8] using sead LUT at [0x042d1428]
    uint32_t lut = m_ldp32(m, 0x042d1428u);
    uint32_t ang = m_ld32(m, self + 0x1dcb8u);
    float    s8  = 0.0f;
    float    s2  = m_ldf32(m, lut + 0x00u) + (m_ldf32(m, lut + 0x04u) * s8);
    float    s3  = m_ldf32(m, lut + 0x08u) + (m_ldf32(m, lut + 0x0cu) * s8);
    float    s16 = s2 * s3;
    float    f4  = (float)(ang & 0xffffffu) * m_ldf32(m, 0x039d5c7cu);
    uint32_t off = (ang >> 20) & 0xff0u;
    float    s5  = m_ldf32(m, lut + off + 0x00u) + (f4 * m_ldf32(m, lut + off + 0x04u));
    float    s4  = m_ldf32(m, lut + off + 0x08u) + (f4 * m_ldf32(m, lut + off + 0x0cu));

    float s7  = s2 * s5;
    float s6  = s3 * s3;
    float s9  = s3 * s4;
    float s12 = (s3 * s7) - s16;
    float s10 = s2 * s4;
    float s14 = s6 + (s2 * s7);
    float s13 = (s2 * s2) + (s6 * s5);
    float s15 = (s16 * s5) - s16;
    float s11 = -s5;

    uint32_t arr_cur = m_ldp32(m, self + 0x358u);
    uint32_t arr_end = (uint32_t)((int64_t)arr_cur + ((int64_t)cnt << 3));
    uint32_t p_def8  = m_ldp32(m, self + 0x1def8u);

    if (p_def8 != 0u) {
        float px = m_ldf32(m, p_def8 + 0x3cu);
        float py = m_ldf32(m, p_def8 + 0x40u);
        float pz = m_ldf32(m, p_def8 + 0x44u);
        float rx = ((s9 * px) + (s12 * py)) + (s13 * pz);
        float ry = ((s10 * px) + (s14 * py)) + (s15 * pz);
        float rz = ((px * s11) + (s10 * py)) + (s9 * pz);
        if (s0 > rx) { s0 = rx; m_stf32(m, box + 0x00u, rx); }
        if (m_ldf32(m, box + 0x04u) > ry) { m_stf32(m, box + 0x04u, ry); }
        if (m_ldf32(m, box + 0x08u) > rz) { m_stf32(m, box + 0x08u, rz); }
        if (s1 < rx) { s1 = rx; m_stf32(m, box + 0x0cu, rx); }
        if (m_ldf32(m, box + 0x10u) < ry) { m_stf32(m, box + 0x10u, ry); }
        if (m_ldf32(m, box + 0x14u) < rz) { m_stf32(m, box + 0x14u, rz); }
        if (arr_cur != arr_end) {
            arr_cur += 8u;
        }
    }

    if (focus_va != 0u && m_ld8(m, self + 0x1de86u) != 0u) {
        float px = m_ldf32(m, focus_va + 0x00u);
        float py = m_ldf32(m, focus_va + 0x04u);
        float pz = m_ldf32(m, focus_va + 0x08u);
        float rx = ((s9 * px) + (s12 * py)) + (s13 * pz);
        float ry = ((s10 * px) + (s14 * py)) + (s15 * pz);
        float rz = ((px * s11) + (s10 * py)) + (s9 * pz);
        if (s0 > rx) { m_stf32(m, box + 0x00u, rx); }
        if (m_ldf32(m, box + 0x04u) > ry) { m_stf32(m, box + 0x04u, ry); }
        float bz0 = m_ldf32(m, box + 0x08u);
        if (bz0 > rz) { bz0 = rz; m_stf32(m, box + 0x08u, rz); }
        if (s1 < rx) { m_stf32(m, box + 0x0cu, rx); }
        if (m_ldf32(m, box + 0x10u) < ry) { m_stf32(m, box + 0x10u, ry); }
        float bz1 = m_ldf32(m, box + 0x14u);
        if (bz1 < rz) { bz1 = rz; m_stf32(m, box + 0x14u, rz); }
        m_stf32(m, box + 0x08u, bz0 + 5.0f);
        m_stf32(m, box + 0x14u, bz1 + 5.0f);
        return;
    }

    if (arr_cur != arr_end) {
        uint32_t last_ptr = arr_end - 8u;
        for (;;) {
            uint64_t obj = m_ld64(m, arr_cur);
            if (m_ld8(m, (uint32_t)obj + 0x28u) != 0u) {
                uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u);
                c->x[0] = obj;
                t12_call(c, fn20, 0x0111512cull);
                uint32_t p3 = (uint32_t)c->x[0];
                float px = m_ldf32(m, p3 + 0x00u);
                float py = m_ldf32(m, p3 + 0x04u);
                float pz = m_ldf32(m, p3 + 0x08u);
                float rx = ((s9 * px) + (s12 * py)) + (s13 * pz);
                float ry = ((s10 * px) + (s14 * py)) + (s15 * pz);
                float rz = ((px * s11) + (s10 * py)) + (s9 * pz);
                s0 = m_ldf32(m, box + 0x00u);
                if (s0 > rx) { s0 = rx; m_stf32(m, box + 0x00u, rx); }
                if (m_ldf32(m, box + 0x04u) > ry) { m_stf32(m, box + 0x04u, ry); }
                if (m_ldf32(m, box + 0x08u) > rz) { m_stf32(m, box + 0x08u, rz); }
                s1 = m_ldf32(m, box + 0x0cu);
                if (s1 < rx) { s1 = rx; m_stf32(m, box + 0x0cu, rx); }
                if (m_ldf32(m, box + 0x10u) < ry) { m_stf32(m, box + 0x10u, ry); }
                if (m_ldf32(m, box + 0x14u) < rz) { m_stf32(m, box + 0x14u, rz); }
            }
            uint64_t cur_obj = m_ld64(m, arr_cur);
            if (m_ld8(m, (uint32_t)cur_obj + 0x29u) != 0u || arr_cur == last_ptr) {
                break;
            }
            arr_cur += 8u;
        }
    }

    if (!(s0 > s1)) {
        float y0 = m_ldf32(m, box + 0x04u);
        float y1 = m_ldf32(m, box + 0x10u);
        if (y0 <= y1) {
            float z0 = m_ldf32(m, box + 0x08u);
            float z1 = m_ldf32(m, box + 0x14u);
            if (!(z0 > z1) && w21 != 0u) {
                if (focus_va != 0u) {
                    float cx  = (s0 + s1) * 0.5f;
                    float cy  = (y0 + y1) * 0.5f;
                    float cz  = (z0 + z1) * 0.5f;
                    float nx0 = cx + m_ldf32(m, 0x039d5bfcu);
                    float nx1 = cx + m_ldf32(m, 0x039d5f2cu);
                    float ny1 = cy + s8;
                    float nz0 = cz + (-30.0f);
                    float nz1 = cz + 30.0f;
                    m_stf32(m, box + 0x04u, cy);
                    m_stf32(m, box + 0x10u, ny1);
                    m_stf32(m, box + 0x00u, nx0);
                    m_stf32(m, box + 0x0cu, nx1);
                    m_stf32(m, box + 0x08u, nz0);
                    m_stf32(m, box + 0x14u, nz1);

                    float px = m_ldf32(m, focus_va + 0x00u);
                    float py = m_ldf32(m, focus_va + 0x04u);
                    float pz = m_ldf32(m, focus_va + 0x08u);
                    float fx = ((s9 * px) + (s12 * py)) + (s13 * pz);
                    float fz = ((px * s11) + (s10 * py)) + (s9 * pz);

                    float dx = (fx <= nx1) ? s8 : (fx - nx1);
                    if (fx < nx0) {
                        dx = fx - nx0;
                    }
                    float dz = s8;
                    if (fz < nz0) {
                        dz = fz - nz0;
                    } else if (fz > nz1) {
                        dz = fz - nz1;
                    }
                    float fx0 = nx0 + dx;
                    float fx1 = nx1 + dx;
                    z0 = nz0 + dz;
                    z1 = nz1 + dz;
                    m_stf32(m, box + 0x00u, fx0);
                    m_stf32(m, box + 0x04u, ny1);
                    m_stf32(m, box + 0x08u, z0);
                    m_stf32(m, box + 0x0cu, fx1);
                    m_stf32(m, box + 0x10u, ny1);
                    m_stf32(m, box + 0x14u, z1);
                }
                m_stf32(m, box + 0x08u, z0 + 5.0f);
                m_stf32(m, box + 0x14u, z1 + 5.0f);
            }
        }
    }
}

ACNH_HOT void hle_game_01114dd0(Cpu *c) {
    t12_cam_calc_target_bounds_impl(c, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

static void t12_cam_calc_lookat_bounds_impl(Cpu *c, uint32_t self, uint32_t focus_va) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp             = (uint64_t)sp_va;

#ifndef GAME_HOT_HLE_STANDALONE
    t12_cam_calc_target_bounds_impl(c, self, focus_va);
#else
    c->x[0] = (uint64_t)self;
    c->x[1] = (uint64_t)focus_va;
    t12_call(c, 0x01114dd0ull, 0x0111493cull);
#endif

    uint32_t box = self + 0x1d354u;
    float    bx0 = m_ldf32(m, box + 0x00u);
    float    bx1 = m_ldf32(m, box + 0x0cu);
    uint32_t w9  = f32_to_u32(bx0);
    uint32_t w8  = f32_to_u32(bx1);

    if (!(bx0 > bx1)) {
        float by0 = m_ldf32(m, box + 0x04u);
        float by1 = m_ldf32(m, box + 0x10u);
        if (!(by0 > by1)) {
            float bz0 = m_ldf32(m, box + 0x08u);
            float bz1 = m_ldf32(m, box + 0x14u);
            if (!(bz0 > bz1)) {
                float cx = (bx0 + bx1) * 0.5f;
                float cy = (by0 + by1) * 0.5f;
                float cz = (bz0 + bz1) * 0.5f;
                m_stf32(m, sp_va + 0x00u, cx);
                m_stf32(m, sp_va + 0x04u, cy);
                m_stf32(m, sp_va + 0x08u, cz);

                uint32_t cnt_va = self + 0x1dee4u;
                int32_t  rem    = (int32_t)m_ld32(m, cnt_va);
                if (rem >= 1) {
                    float px0 = m_ldf32(m, self + 0x1d36cu);
                    float px1 = m_ldf32(m, self + 0x1d378u);
                    float py0 = m_ldf32(m, self + 0x1d370u);
                    float py1 = m_ldf32(m, self + 0x1d37cu);
                    float pz0 = m_ldf32(m, self + 0x1d374u);
                    float pz1 = m_ldf32(m, self + 0x1d380u);
                    float dx  = ((px0 + px1) * 0.5f) - cx;
                    float dy  = ((py0 + py1) * 0.5f) - cy;
                    float dz  = ((pz0 + pz1) * 0.5f) - cz;
                    float d2  = ((dx * dx) + (dy * dy)) + (dz * dz);
                    float d   = t12_sqrtf_exact(d2);
                    if (d > 3.0f) {
                        c->x[0] = (uint64_t)self;
                        c->x[1] = (uint64_t)m_ld32(m, self + 0x1d1dcu);
                        c->x[2] = 0x1eull;
                        t12_call(c, 0x01112840ull, 0x01114a94ull);
                        m_st32(m, cnt_va, 0u);
                    } else {
                        m_st32(m, cnt_va, (uint32_t)((int32_t)m_ld32(m, cnt_va) - 1));
                    }
                }

                // Inverse camera rotation back to world space using sead LUT at [0x042d1428]
                uint32_t lut = m_ldp32(m, 0x042d1428u);
                uint32_t ang = m_ld32(m, self + 0x1dcb8u);
                float    s0  = m_ldf32(m, lut + 0x00u) + (m_ldf32(m, lut + 0x04u) * 0.0f);
                float    s1  = m_ldf32(m, lut + 0x08u) + (m_ldf32(m, lut + 0x0cu) * 0.0f);
                float    s6  = s0 * s1;
                float    f2  = (float)(ang & 0xffffffu) * m_ldf32(m, 0x039d5c7cu);
                uint32_t off = (ang >> 20) & 0xff0u;
                float    s3  = m_ldf32(m, lut + off + 0x00u) + (f2 * m_ldf32(m, lut + off + 0x04u));
                float    s2  = m_ldf32(m, lut + off + 0x08u) + (f2 * m_ldf32(m, lut + off + 0x0cu));

                float s17 = s0 * s0;
                float s5  = s0 * s3;
                float s4  = s1 * s1;
                float s7  = s1 * s2;
                float m01 = (s1 * s5) - s6;
                float m11 = s4 + (s0 * s5);
                float m02 = s0 * s2;
                float m20 = s17 + (s4 * s3);
                float m21 = (s6 * s3) - s6;

                float wx = ((cx * s7) + (cy * m02)) - (s3 * cz);
                float wy = (cz * m02) + ((cx * m01) + (cy * m11));
                float wz = ((cx * m20) + (cy * m21)) + (cz * s7);

                m_stf32(m, sp_va + 0x00u, wx);
                m_stf32(m, sp_va + 0x04u, wy);
                m_stf32(m, sp_va + 0x08u, wz);

                uint32_t param_va = self + 0x1d278u;
                c->x[0] = (uint64_t)self;
                c->x[1] = (uint64_t)sp_va;
                c->x[2] = (uint64_t)param_va;
                c->x[3] = 0ull;
                c->x[4] = 1ull;
                t12_call(c, 0x01115ab0ull, 0x01114bc8ull);

                m_st32(m, self + 0x2b4u, m_ld32(m, sp_va + 0x00u));
                m_st32(m, self + 0x2b8u, m_ld32(m, sp_va + 0x04u));
                m_st32(m, self + 0x2bcu, m_ld32(m, sp_va + 0x08u));

                float    dist = m_ldf32(m, self + 0x1d284u);
                uint32_t ax   = m_ld32(m, param_va);
                uint32_t ay   = m_ld32(m, self + 0x1d27cu);
                float    s8v  = dist * t12_sead_cos_u32(m, ax);
                float    s9v  = s8v * t12_sead_sin_u32(m, ay);
                float    s10v = dist * t12_sead_sin_u32(m, ax);
                float    s0v  = s8v * t12_sead_cos_u32(m, ay);

                float lkx = m_ldf32(m, self + 0x2a8u);
                float lky = m_ldf32(m, self + 0x2acu);
                float lkz = m_ldf32(m, self + 0x2b0u);
                m_stf32(m, self + 0x290u, s9v + lkx);
                m_stf32(m, self + 0x294u, s10v + lky);
                m_stf32(m, self + 0x298u, s0v + lkz);
                m_st32(m, self + 0x2d0u, m_ld32(m, self + 0x1d294u));
                m_st32(m, self + 0x2d4u, m_ld32(m, self + 0x1d280u));

                float c4  = m_ldf32(m, 0x039d5eccu);
                float c5  = m_ldf32(m, 0x039d5b5cu);
                float c6  = m_ldf32(m, 0x039d5ff8u);
                float c7  = m_ldf32(m, 0x039d6324u);
                float c8  = m_ldf32(m, 0x039d5d38u);
                float kz5 = lkz + (-5.0f);
                m_stf32(m, self + 0x2ccu, m_ldf32(m, self + 0x1d298u) * c4);

                uint32_t out_b = self + 0x1d384u;
                m_stf32(m, out_b + 0x00u, lkx + c5);
                m_stf32(m, out_b + 0x04u, lky + c5);
                m_stf32(m, out_b + 0x08u, kz5 + c6);
                m_stf32(m, out_b + 0x0cu, lkx + c7);
                m_stf32(m, out_b + 0x10u, lky + c7);
                m_stf32(m, out_b + 0x14u, kz5 + c8);

                // Inlined 0x011343d0(out_b) on Wii U (CS lock + 24B copy + CS unlock)
#ifndef GAME_HOT_HLE_STANDALONE
                {
                    uint64_t cs_va = m_ld64(m, 0x042d6740u);
                    uint32_t dst_va = m_ldp32(m, 0x042d6748u);
                    t12_cs_lock(c, cs_va, 0x011343f0ull);
                    for (uint32_t k = 0u; k < 6u; k++) {
                        m_st32(m, dst_va + (k << 2), m_ld32(m, out_b + (k << 2)));
                    }
                    t12_cs_unlock(c, cs_va, 0x01134434ull);
                }
#else
                c->x[0] = (uint64_t)out_b;
                t12_call(c, 0x011343d0ull, 0x01114d18ull);
#endif
                m_st8(m, self + 0x1de87u, 1u);
                w9 = m_ld32(m, box + 0x00u);
                w8 = m_ld32(m, box + 0x0cu);
            }
        }
    }

    m_st32(m, self + 0x1d36cu, w9);
    m_st32(m, self + 0x1d370u, m_ld32(m, box + 0x04u));
    m_st32(m, self + 0x1d374u, m_ld32(m, box + 0x08u));
    m_st32(m, self + 0x1d378u, w8);
    m_st32(m, self + 0x1d37cu, m_ld32(m, box + 0x10u));
    m_st32(m, self + 0x1d380u, m_ld32(m, box + 0x14u));

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_01114910(Cpu *c) {
    t12_cam_calc_lookat_bounds_impl(c, (uint32_t)c->x[0], (uint32_t)c->x[2]);
}

static void t12_cam_update_view_mtx_impl(Cpu *c, uint32_t self) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01134440ull, 0x01102e64ull);
    if ((c->x[0] & 1ull) == 0ull) {
        return;
    }
    uint8_t curved = 0u;
    if (m_ld32(m, self + 0x174u) == 1u) {
        uint32_t rm = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        uint32_t r78 = m_ldp32(m, rm + 0x78u);
        curved = (m_ldf32(m, r78 + 0x3cu) != 0.0f) ? 1u : 0u;
    }
    m_st8(m, self + 0x2d9u, curved);
    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    t12_call(c, 0x01102450ull, c->x[30]);
}

ACNH_HOT void hle_game_01102e50(Cpu *c) {
    t12_cam_update_view_mtx_impl(c, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_01116d90(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t flg  = self + 0x1de88u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp             = (uint64_t)sp_va;

    if (__builtin_expect(m_ld8(m, flg) != 0u, 0)) {
        uint32_t str_obj = m_ldp32(m, 0x042d6160u);
        uint8_t  nul_ch  = m_ld8(m, m_ldp32(m, 0x042d0660u));
        uint32_t src_p   = m_ldp32(m, str_obj + 8u);
        if (m_ld8(m, src_p) != nul_ch) {
            uint32_t dst_str = sp_va + 0x08u;
            uint32_t dst_buf = dst_str + 0x14u;
            m_st64(m, dst_str + 0x00u, m_ld64(m, 0x042d0670u) + 0x10ull);
            m_st64(m, dst_str + 0x08u, (uint64_t)dst_buf);
            m_st32(m, dst_str + 0x10u, 0x20u);
            c->x[0] = (uint64_t)dst_str;
            t12_call(c, 0x02990780ull, 0x01116e10ull);

            uint32_t dst_cstr = m_ldp32(m, dst_str + 0x08u);
            m_st64(m, dst_str + 0x00u, m_ld64(m, 0x042d0678u) + 0x10ull);

            uint64_t fn18 = m_ld64(m, m_ldp32(m, str_obj) + 0x18u);
            c->x[0] = (uint64_t)str_obj;
            t12_call(c, fn18, 0x01116e34ull);
            uint32_t src_cstr = m_ldp32(m, str_obj + 8u);
            if (dst_cstr != src_cstr) {
                fn18 = m_ld64(m, m_ldp32(m, str_obj) + 0x18u);
                c->x[0] = (uint64_t)str_obj;
                t12_call(c, fn18, 0x01116e50ull);
                uint32_t scan_p = m_ldp32(m, str_obj + 8u);
                uint32_t len = 0u;
                for (uint32_t k = 0u; k <= 0x80000u; k++) {
                    if (m_ld8(m, scan_p + k) == nul_ch) {
                        len = k;
                        break;
                    }
                }
                int32_t cap = (int32_t)m_ld32(m, dst_str + 0x10u);
                int32_t n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                if (n > 0) {
                    memcpy(m + dst_cstr, m + src_cstr, (size_t)n);
                }
                m_st8(m, dst_cstr + (uint32_t)n, nul_ch);
            }

            m_st64(m, dst_str + 0x00u, m_ld64(m, 0x042d0680u) + 0x10ull);
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)dst_str;
            t12_call(c, 0x01110dd0ull, 0x01116ee8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st8(m, m_ldp32(m, str_obj + 8u), nul_ch);
                m_st32(m, self + 0x1d338u, m_ld32(m, self + 0x1d33cu));
                for (uint32_t off = 0u; off < 0x40u; off += 4u) {
                    m_st32(m, self + 0x1d278u + off, m_ld32(m, self + 0x1d2f8u + off));
                }
            }
        }
    }

    uint64_t focus_ptr = 0ull;
    uint32_t pmgr = m_ldp32(m, m_ldp32(m, 0x042d2a60u));
    if (m_ld32(m, pmgr + 0x15cu) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0x08u);
        c->x[1] = (uint64_t)(pmgr + 0x158u);
        t12_call(c, 0x01da3fc0ull, 0x0111704cull);
        c->x[0] = (uint64_t)(sp_va + 0x08u);
        t12_call(c, 0x01da4020ull, 0x01117054ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp_va + 0x08u);
            t12_call(c, 0x01e70300ull, 0x01117060ull);
            focus_ptr = c->x[0];
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    t12_cam_calc_lookat_bounds_impl(c, self, (uint32_t)focus_ptr);
    c->x[0] = (uint64_t)self + 0x400ull;
#ifdef __WIIU__
    hle_game_02f06900(c);
#else
    t12_call(c, 0x02f06900ull, 0x0111707cull);
#endif
    t12_cam_update_view_mtx_impl(c, self);
#else
    c->x[0] = (uint64_t)self;
    c->x[2] = focus_ptr;
    t12_call(c, 0x01114910ull, 0x01117074ull);

    c->x[0] = (uint64_t)self + 0x400ull;
    t12_call(c, 0x02f06900ull, 0x0111707cull);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01102e50ull, 0x01117084ull);
#endif

    // Inlined 0x0177b7a0 / 0x0177b7b0 / 0x0177b7c0 (pure float stores to RenderMgr->0x70)
    uint32_t rm_pp = m_ldp32(m, 0x042d0780u);
    uint32_t r70   = m_ldp32(m, m_ldp32(m, rm_pp) + 0x70u);
    m_st32(m, r70 + 0x1fcu, m_ld32(m, self + 0x1d2a4u));
    m_st32(m, r70 + 0x200u, m_ld32(m, self + 0x1d29cu));
    m_st32(m, r70 + 0x204u, m_ld32(m, self + 0x1d2a0u));
    m_st32(m, r70 + 0x208u, m_ld32(m, self + 0x1d2a8u));
    m_st32(m, r70 + 0x20cu, m_ld32(m, self + 0x1d2acu));
    m_st32(m, r70 + 0x210u, m_ld32(m, self + 0x1d2b0u));
    m_st32(m, r70 + 0x214u, m_ld32(m, self + 0x1d2b4u));

    m_st8(m, flg, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// 33. 0x010b2b50: WindFieldMgr::queryObb        (135 insns; zero-wind O(1) exit)
// 34. 0x017be620: HumanBase::calcPhase2         (230 insns; zero-wind fast-skip of 6x sinf/cosf!)
// 35. 0x01da96d0: Player::calcPhase2EquipCheck  (49 insns)
// 36. 0x01da9cc0: Player::calcPhase2ModelFlags  (130 insns)
// 37. 0x01da95d0: Player::calcPhase2            (63 insns; grp Top-2 #1: 1.68ms Island!)
// ============================================================================

static uint32_t t12_wind_query_obb_impl(Cpu *c, uint32_t mgr, uint32_t obb_va, uint32_t out_va) {
    uint8_t *m = c->mem;
    if (obb_va == 0u || out_va == 0u) {
        return 0u;
    }

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    float    s8       = m_ldf32(m, zero_vec + 0u);
    float    s9       = m_ldf32(m, zero_vec + 4u);
    float    s10      = m_ldf32(m, zero_vec + 8u);

    int32_t cnt = (int32_t)m_ld32(m, mgr + 8u);
    if (cnt == 0) {
        m_stf32(m, out_va + 0x32cu, 0.0f);
        m_stf32(m, out_va + 0x330u, 0.0f);
        m_stf32(m, out_va + 0x320u, s8);
        m_stf32(m, out_va + 0x324u, s9);
        m_stf32(m, out_va + 0x328u, s10);
        return 0u;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t arr_va = m_ldp32(m, mgr + 0x10u);
    float    s11    = 0.0f;
    float    s14    = 0.0f;
    uint32_t hit    = 0u;
    uint32_t n_u    = (uint32_t)cnt;

    for (uint32_t i = 0u; i < n_u; i++) {
        uint64_t vol = m_ld64(m, arr_va + (i << 3));
        uint64_t z01 = m_ld64(m, zero_vec + 0u);
        uint32_t z2  = m_ld32(m, zero_vec + 8u);
        m_st64(m, sp_va + 0x00u, z01);
        m_st32(m, sp_va + 0x08u, z2);
        m_st32(m, sp_va + 0x0cu, 0u);
        m_st64(m, sp_va + 0x10u, z01);
        m_st32(m, sp_va + 0x18u, z2);

        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = (uint64_t)obb_va;
        c->x[3] = vol;
        t12_call(c, 0x010b2d70ull, 0x010b2c14ull);
        if ((c->x[0] & 1ull) == 0ull) {
            continue;
        }

        int32_t cur_n = (int32_t)m_ld32(m, out_va + 0u);
        int32_t cap_n = (int32_t)m_ld32(m, out_va + 4u);
        if (cur_n < cap_n) {
            uint64_t node = m_ld64(m, out_va + 0x10u);
            if (node != 0ull) {
                m_st64(m, out_va + 0x10u, m_ld64(m, (uint32_t)node));
            }
            uint32_t n32 = (uint32_t)node;
            m_st64(m, n32 + 0x00u, vol + 8ull);
            m_st64(m, n32 + 0x08u, m_ld64(m, sp_va + 0x00u));
            m_st64(m, n32 + 0x10u, m_ld64(m, sp_va + 0x08u));
            m_st64(m, n32 + 0x18u, m_ld64(m, sp_va + 0x10u));
            m_st32(m, n32 + 0x20u, m_ld32(m, sp_va + 0x18u));

            int32_t n2 = (int32_t)m_ld32(m, out_va + 0u);
            int32_t c2 = (int32_t)m_ld32(m, out_va + 4u);
            if (n2 < c2) {
                uint32_t ptr_arr = m_ldp32(m, out_va + 8u);
                m_st64(m, ptr_arr + ((uint32_t)n2 << 3), node);
                m_st32(m, out_va + 0u, (uint32_t)(n2 + 1));
            }
        }

        float spd = m_ldf32(m, (uint32_t)vol + 0x34u);
        if (!(s11 > spd)) {
            s11 = spd;
        }
        s14 = s14 + spd;

        uint64_t fn50 = m_ld64(m, m_ldp32(m, (uint32_t)vol) + 0x50u);
        c->x[0] = vol;
        t12_call(c, fn50, 0x010b2cb0ull);
        uint64_t sub  = c->x[0];
        uint64_t fn28 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x28u);
        c->x[0] = sub;
        t12_call(c, fn28, 0x010b2cbcull);
        uint32_t dir_p = (uint32_t)c->x[0];
        s8  = s8  + m_ldf32(m, dir_p + 0u);
        s9  = s9  + m_ldf32(m, dir_p + 4u);
        s10 = s10 + m_ldf32(m, dir_p + 8u);

        float len2 = ((s8 * s8) + (s9 * s9)) + (s10 * s10);
        float len  = t12_sqrtf_exact(len2);
        s14 = arm_fmin_f32(s14, 5.0f);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            s8  = s8  * inv;
            s9  = s9  * inv;
            s10 = s10 * inv;
        }
        hit = 1u;
    }

    m_stf32(m, out_va + 0x32cu, s11);
    m_stf32(m, out_va + 0x330u, s14);
    m_stf32(m, out_va + 0x320u, s8);
    m_stf32(m, out_va + 0x324u, s9);
    m_stf32(m, out_va + 0x328u, s10);

    c->sp = saved_sp;
    return hit;
}

ACNH_HOT void hle_game_010b2b50(Cpu *c) {
    c->x[0] = (uint64_t)t12_wind_query_obb_impl(c, (uint32_t)c->x[0],
                                                (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

static void t12_human_base_calc_p2_impl(Cpu *c, uint32_t self) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x3f0ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t mcomp = m_ld64(m, self + 0x60u);
    if (mcomp != 0ull) {
        m_st64(m, sp_va + 0x58u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp_va + 0x60u, 0x0392ea0full);
        c->x[0] = mcomp;
        c->x[1] = (uint64_t)(sp_va + 0x58u);
        v_set32(&c->v[0], m_ld32(m, self + 0x2e4u));
        t12_call(c, 0x010466a0ull, 0x017be670ull);
    }

    uint64_t fn250 = m_ld64(m, m_ldp32(m, self) + 0x250u);
    c->x[0] = (uint64_t)self;
    t12_call(c, fn250, 0x017be680ull);

    uint64_t mcomp2 = m_ld64(m, self + 0x60u);
    uint64_t tgt_m  = mcomp2;
    if (__builtin_expect(tgt_m == 0ull, 0)) {
        if ((t12_lda8(c, 0x044a2cb0u) & 1u) == 0u) {
            c->x[0] = 0x044a2cb0ull;
            t12_call(c, 0x0320e3e0ull, 0x017be968ull);
            if ((uint32_t)c->x[0] != 0u) {
                c->x[0] = 0x0449e370ull;
                t12_call(c, 0x017cd010ull, 0x017be97cull);
                c->x[0] = m_ld64(m, 0x042e8d28u);
                c->x[1] = 0x0449e370ull;
                c->x[2] = 0x0401c000ull;
                t12_call(c, 0x010001c0ull, 0x017be994ull);
                c->x[0] = 0x044a2cb0ull;
                t12_call(c, 0x0320e3f0ull, 0x017be9a0ull);
            }
        }
        tgt_m = 0x0449e370ull;
    }
    c->x[0] = tgt_m;
    c->x[1] = 0x1dull;
    c->x[2] = 0ull;
    t12_call(c, 0x017d57f0ull, (mcomp2 != 0ull) ? 0x017be694ull : 0x017be954ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t fn258 = m_ld64(m, m_ldp32(m, self) + 0x258u);
        c->x[0] = (uint64_t)self;
        v_set32(&c->v[0], 0u);
        t12_call(c, fn258, 0x017be6acull);
    }

    // Fast path: when WindFieldMgr has 0 active wind volumes ([wind_mgr + 8] == 0),
    // 0x010b2ad0 -> 0x010b2b50 returns 0 immediately without touching OBB/free-list/sinf/cosf!
    uint32_t wind_mgr = m_ldp32(m, m_ldp32(m, 0x042d1a40u));
    uint32_t hit      = 0u;
    if (__builtin_expect(wind_mgr != 0u && m_ld32(m, wind_mgr + 8u) != 0u, 0)) {
        uint32_t list_va = sp_va + 0x58u;
        m_st64(m, list_va + 0x00u, 0ull);
        m_st64(m, list_va + 0x08u, 0ull);
        m_st64(m, list_va + 0x10u, (uint64_t)(list_va + 0x20u));
        m_st64(m, list_va + 0x18u, (uint64_t)(list_va + 0x20u));
        for (uint32_t k = 0u; k < 15u; k++) {
            m_st64(m, list_va + 0x20u + k * 0x28u, (uint64_t)(list_va + 0x20u + (k + 1u) * 0x28u));
        }
        m_st64(m, list_va + 0x20u + 15u * 0x28u, 0ull);
        // Inlined 0x02968060(list_va, 16, list_va + 0x2a0)
        m_st64(m, list_va + 0x08u, (uint64_t)(list_va + 0x2a0u));
        m_st32(m, list_va + 0x00u, 0u);
        m_st32(m, list_va + 0x04u, 16u);

        uint32_t zvec = m_ldp32(m, 0x042d06b0u);
        m_st64(m, sp_va + 0x378u, m_ld64(m, zvec + 0u));
        m_st32(m, sp_va + 0x380u, m_ld32(m, zvec + 8u));
        m_st64(m, list_va + 0x32cu, 0ull);

        uint32_t xform = m_ldp32(m, self + 0x68u);
        float    scale = m_ldf32(m, 0x039d63ccu);
        float    ax    = (float)m_ld32(m, xform + 0x2b0u) * scale;
        float    ay    = (float)m_ld32(m, xform + 0x2b4u) * scale;
        float    az    = (float)m_ld32(m, xform + 0x2b8u) * scale;
        float    sx    = t12_sinf_exact(ax);
        float    sy    = t12_sinf_exact(ay);
        float    sz    = t12_sinf_exact(az);
        float    cx    = t12_cosf_exact(ax);
        float    cy    = t12_cosf_exact(ay);
        float    cz    = t12_cosf_exact(az);

        float s1  = sx * sy;
        float s2  = sz * cx;
        float s4  = sx * cy;
        float s5  = cx * cy;
        float s6  = cx * cz;
        float s7  = sx * sz;
        float s16 = cy * cz;
        float s17 = sx * cz;
        float m01 = (s1 * cz) - s2;
        float m11 = (s1 * sz) + s6;
        float m02 = s7 + (sy * s6);
        float m12 = (sy * s2) - s17;
        float m20 = -sy;
        float m10 = sz * cy;

        // Build OBB directly on stack (inlines 0x010b2ad0 -> t12_wind_query_obb_impl)
        uint32_t obb_va = sp_va + 0x08u; // safe scratch below list_va (+0x58)
        m_st64(m, obb_va + 0x00u, m_ld64(m, 0x042d4b08u) + 0x10ull);
        m_stf32(m, obb_va + 0x08u, m_ldf32(m, xform + 0x278u));
        m_stf32(m, obb_va + 0x0cu, m_ldf32(m, xform + 0x27cu) + 8.0f);
        m_stf32(m, obb_va + 0x10u, m_ldf32(m, xform + 0x280u));
        m_stf32(m, obb_va + 0x14u, s16);
        m_stf32(m, obb_va + 0x18u, m10);
        m_stf32(m, obb_va + 0x1cu, m20);
        m_stf32(m, obb_va + 0x20u, m01);
        m_stf32(m, obb_va + 0x24u, m11);
        m_stf32(m, obb_va + 0x28u, s4);
        m_stf32(m, obb_va + 0x2cu, m02);
        m_stf32(m, obb_va + 0x30u, m12);
        m_stf32(m, obb_va + 0x34u, s5);
        m_st32(m, obb_va + 0x38u, 0x40600000u); // 3.5f
        m_st32(m, obb_va + 0x3cu, 0x41000000u); // 8.0f
        m_st32(m, obb_va + 0x40u, 0x40600000u); // 3.5f

        hit = t12_wind_query_obb_impl(c, wind_mgr, obb_va, list_va);
    }

    float spd, dx, dy, dz;
    if (hit != 0u) {
        uint32_t w8  = m_ld32(m, sp_va + 0x378u);
        uint32_t w9  = m_ld32(m, sp_va + 0x37cu);
        uint32_t w10 = m_ld32(m, sp_va + 0x380u);
        uint32_t w11 = m_ld32(m, sp_va + 0x388u);
        m_st32(m, self + 0x2c8u, w8);
        m_st32(m, self + 0x2ccu, w9);
        m_st32(m, self + 0x2d0u, w10);
        m_st32(m, self + 0x2d4u, w11);
        spd = u32_to_f32(w11);
        dx  = u32_to_f32(w8);
        dy  = u32_to_f32(w9);
        dz  = u32_to_f32(w10);
    } else {
        float cur = m_ldf32(m, self + 0x2d4u);
        float dec = m_ldf32(m, 0x039d5ee8u);
        spd = arm_fmaxnm_f32(cur + dec, 0.0f);
        dx  = m_ldf32(m, self + 0x2c8u);
        dy  = m_ldf32(m, self + 0x2ccu);
        dz  = m_ldf32(m, self + 0x2d0u);
        m_stf32(m, self + 0x2d4u, spd);
    }
    m_stf32(m, self + 0x2bcu, spd * dx);
    m_stf32(m, self + 0x2c0u, spd * dy);
    m_stf32(m, self + 0x2c4u, spd * dz);

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017be620(Cpu *c) {
    t12_human_base_calc_p2_impl(c, (uint32_t)c->x[0]);
}

static void t12_player_p2_equip_check_impl(Cpu *c, uint32_t self) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017bc0b0ull, 0x01da96e8ull);
    c->x[1] = 0x1eull;
    c->x[2] = 0ull;
    t12_call(c, 0x017d3f60ull, 0x01da96f4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x01dd5bf0ull, 0x01da9700ull);
        if ((uint32_t)c->x[0] == 0x8eu) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
            c->sp             = (uint64_t)sp_va;
            c->x[0] = (uint64_t)self + 0x101aull;
            c->x[8] = (uint64_t)(sp_va + 0x18u);
            t12_call(c, 0x025bbbc0ull, 0x01da9718ull);
            m_st32(m, sp_va + 0x0cu, 0x283u);
            c->x[0] = (uint64_t)(sp_va + 0x18u);
            c->x[1] = (uint64_t)(sp_va + 0x0cu);
            t12_call(c, 0x01f58a10ull, 0x01da972cull);
            uint32_t ok = (uint32_t)c->x[0] & 1u;
            c->sp = saved_sp;
            if (ok != 0u) {
                c->x[0] = (uint64_t)self;
                t12_call(c, 0x01db3210ull, 0x01da9738ull);
                return;
            }
        }
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x01db2b40ull, 0x01da9784ull);
        return;
    }

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017bc0b0ull, 0x01da9750ull);
    c->x[1] = 0x1cull;
    c->x[2] = 0ull;
    t12_call(c, 0x017d3f60ull, 0x01da975cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x01db35d0ull, 0x01da9768ull);
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x01db37b0ull, c->x[30]);
    }
}

ACNH_HOT void hle_game_01da96d0(Cpu *c) {
    t12_player_p2_equip_check_impl(c, (uint32_t)c->x[0]);
}

static void t12_player_p2_model_flags_impl(Cpu *c, uint32_t self) {
    uint8_t *m   = c->mem;
    uint32_t p80 = m_ldp32(m, self + 0x80u);
    if (p80 == 0u) {
        return;
    }
    uint32_t bit1 = (m_ld8(m, self + 0x1014u) & 2u) ? 1u : 0u;
    m_st32(m, p80 + 0x348u, bit1);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01dd7040ull, 0x01da9d5cull);
    uint32_t x20 = (uint32_t)c->x[0];
    if (m_ld32(m, x20) != 0u) {
        uint32_t init_flag = m_ldp32(m, 0x042fbb58u);
        uint32_t tbl       = m_ldp32(m, 0x042fbb60u);
        for (;;) {
            if (m_ld8(m, init_flag) == 0u) {
                m_st8(m, init_flag, 1u);
                for (uint32_t off = 0u; off < 0x90u; off += 8u) {
                    m_st64(m, tbl + off, 0xffffffffffffffffull);
                }
            } else {
                int32_t cached = (int32_t)m_ld32(m, tbl + 0x74u);
                if (cached >= 0) {
                    uint64_t addr = (uint64_t)x20 + (uint64_t)(int64_t)cached;
                    if (addr != 0ull && m_ld8(m, (uint32_t)addr) != 0u) {
                        m_st32(m, p80 + 0x34cu, 3u);
                        return;
                    }
                    break;
                }
                if (cached != -1) {
                    break;
                }
            }

            c->x[0] = (uint64_t)x20;
            t12_call(c, 0x02665e80ull, 0x01da9da8ull);
            uint64_t x22 = c->x[0];
            if (x22 == 0ull) break;
            c->x[0] = x22;
            t12_call(c, 0x02665e60ull, 0x01da9db4ull);
            uint32_t x21 = (uint32_t)c->x[0];
            if (x21 == 0u) break;
            c->x[0] = x22;
            t12_call(c, 0x02665e50ull, 0x01da9dc4ull);
            uint32_t nent = (uint32_t)c->x[0];
            m_st32(m, tbl + 0x74u, 0xfffffffeu);
            if (nent == 0u) break;

            int found = 0;
            for (uint32_t k = 0u; k < nent; k++) {
                if (m_ld32(m, x21 + (k << 3)) == 0xfbb451bfu) {
                    uint32_t v = m_ld32(m, x21 + (k << 3) + 4u);
                    m_st32(m, tbl + 0x74u, (v == 0xffffffffu) ? 0u : v);
                    found = 1;
                    break;
                }
            }
            if (!found || m_ld32(m, x20) == 0u) {
                break;
            }
        }
    }

    uint32_t st  = m_ld32(m, self + 0xf40u) - 1u;
    uint32_t val = (st <= 2u) ? m_ld32(m, 0x039f9d90u + (st << 2)) : 2u;
    m_st32(m, p80 + 0x34cu, val);
}

ACNH_HOT void hle_game_01da9cc0(Cpu *c) {
    t12_player_p2_model_flags_impl(c, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_01da95d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    t12_human_base_calc_p2_impl(c, self);
    t12_player_p2_equip_check_impl(c, self);
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01da97a0ull, 0x01da95f8ull);
    t12_player_p2_model_flags_impl(c, self);
#else
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01e5a560ull, 0x01da95e8ull);
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01da96d0ull, 0x01da95f0ull);
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01da97a0ull, 0x01da95f8ull);
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x01da9cc0ull, 0x01da9600ull);
#endif

    if ((m_ld8(m, self + 0xf03u) & 1u) == 0u) {
        c->x[0] = m_ld64(m, self + 0x68u) + 0x278ull;
        t12_call(c, 0x01e8b200ull, 0x01da9614ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, self + 0xf00u, m_ld32(m, self + 0xf00u) | 0x01000000u);
        }
    }

    t12_call(c, 0x017bfcd0ull, 0x01da9628ull);
    if ((c->x[0] & 1ull) != 0ull && m_ld32(m, self + 0xf40u) == 1u) {
        c->x[0] = (uint64_t)self;
        t12_call(c, 0x01dd5bf0ull, 0x01da9648ull);
        if ((uint32_t)c->x[0] != 0xcu) {
            c->x[0] = (uint64_t)self + 0x15e8ull;
            c->x[1] = (uint64_t)m_ld32(m, self + 0x230u);
            c->x[2] = 0ull;
            c->x[3] = 1ull;
            t12_call(c, 0x01e7a090ull, 0x01da9674ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)self;
                c->x[1] = 1ull;
                c->x[2] = 1ull;
                t12_call(c, 0x01e16570ull, 0x01da9688ull);
                uint32_t r = (uint32_t)c->x[0];
                if (r == 2u) {
                    m_st16(m, self + 0x580u, (uint16_t)(m_ld16(m, self + 0x580u) + 1u));
                    return;
                }
                if (r != 0u) {
                    return;
                }
            }
        }
    }
    m_st16(m, self + 0x580u, 0u);
}

// ============================================================================
// Wave 30: Player::calcPhase3 (0x01da9f40, #1 grp hotspot = 2.43 ms/f!) +
//          HumanBase::calcPhase3 (0x017be9c0) + PlayerModelComponent::calcPhase3
//          (0x01dbd580) + HumanModelComponent::calcPhase3 (0x017d25e0) +
//          hottest direct callees + ChildAttach::calcPhase3 (0x010d6e30, #2 P3 grp)
//          + P1 fast-out leaves (0x020806d0, 0x020785b0)
// ============================================================================

// Shared helper: transform vec3 at `vec_va` in-place by 3x4 row-major matrix at `mtx_va`
// using exact separate fmul+fadd ordering matching 0x017beb0c..0x017beb78.
static inline void t12_mtx34_mul_vec3_inplace(uint8_t *m, uint32_t mtx_va, uint32_t vec_va) {
    float vx = m_ldf32(m, vec_va + 0u);
    float vy = m_ldf32(m, vec_va + 4u);
    float vz = m_ldf32(m, vec_va + 8u);

    float m00 = m_ldf32(m, mtx_va + 0x00u);
    float m01 = m_ldf32(m, mtx_va + 0x04u);
    float m02 = m_ldf32(m, mtx_va + 0x08u);
    float m03 = m_ldf32(m, mtx_va + 0x0cu);
    float m10 = m_ldf32(m, mtx_va + 0x10u);
    float m11 = m_ldf32(m, mtx_va + 0x14u);
    float m12 = m_ldf32(m, mtx_va + 0x18u);
    float m13 = m_ldf32(m, mtx_va + 0x1cu);
    float m20 = m_ldf32(m, mtx_va + 0x20u);
    float m21 = m_ldf32(m, mtx_va + 0x24u);
    float m22 = m_ldf32(m, mtx_va + 0x28u);
    float m23 = m_ldf32(m, mtx_va + 0x2cu);

    float ox = m03 + (((vx * m00) + (vy * m01)) + (vz * m02));
    float oy = m13 + (((vx * m10) + (vy * m11)) + (vz * m12));
    float oz = m23 + (((vx * m20) + (vy * m21)) + (vz * m22));
    m_stf32(m, vec_va + 0u, ox);
    m_stf32(m, vec_va + 4u, oy);
    m_stf32(m, vec_va + 8u, oz);
}

// Shared helper: get HumanBase->0x60 or lazy-init static dummy HumanModelComponent at 0x0449e370.
static inline uint64_t t12_human_get_mcomp_or_dummy(Cpu *c, uint32_t self,
                                                    uint64_t lr_acq, uint64_t lr_ctor,
                                                    uint64_t lr_atexit, uint64_t lr_rel) {
    uint8_t *m  = c->mem;
    uint64_t mc = m_ld64(m, self + 0x60u);
    if (__builtin_expect(mc != 0ull, 1)) {
        return mc;
    }
    if ((t12_lda8(c, 0x044a2cb0u) & 1u) == 0u) {
        c->x[0] = 0x044a2cb0ull;
        t12_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = 0x0449e370ull;
            t12_call(c, 0x017cd010ull, lr_ctor);
            c->x[0] = m_ld64(m, 0x042e8d28u);
            c->x[1] = 0x0449e370ull;
            c->x[2] = 0x0401c000ull;
            t12_call(c, 0x010001c0ull, lr_atexit);
            c->x[0] = 0x044a2cb0ull;
            t12_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
    return 0x0449e370ull;
}

// 40. 0x017cf9a0: HumanModelComponent::getBoneWorldPos (83 insns — called 7+ times/f on Player & Villagers!)
static uint32_t t12_human_get_bone_pos_impl(Cpu *c, uint32_t self, uint32_t bone_id, uint32_t out_va) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t w0, w9;
    if (bone_id > 0x13u) {
        w9 = 0xffff0000u;
        w0 = 0x0000ffffu;
    } else {
        w0 = m_ld32(m, self + 0xbd0u + (bone_id << 2));
        if ((w0 >> 16) == 0xffffu || (w0 & 0xffffu) == 0xffffu) {
            uint64_t m8a8 = m_ld64(m, self + 0x8a8u);
            if (m8a8 == 0ull) {
                w9 = 0xffff0000u;
                w0 = 0x0000ffffu;
            } else {
                t12_call(c, 0x017cc070ull, 0x017cf9f8ull);
                uint32_t tbl      = (uint32_t)c->x[0];
                uint64_t name_ptr = m_ld64(m, tbl + (uint32_t)((int64_t)(int32_t)bone_id << 3));
                uint64_t vtbl_str = m_ld64(m, 0x042d0668u) + 0x10ull;
                m_st64(m, sp_va + 0x00u, vtbl_str);
                m_st64(m, sp_va + 0x08u, name_ptr);
                c->x[0] = m8a8;
                c->x[1] = (uint64_t)sp_va;
                t12_call(c, 0x02ab6ad0ull, 0x017cfa18ull);
                w0 = (uint32_t)c->x[0];
                w9 = w0 & 0xffff0000u;
            }
        } else {
            w9 = w0 & 0xffff0000u;
        }
    }

    if (out_va == 0u) {
        c->sp = saved_sp;
        return 0u;
    }

    uint32_t zvec = m_ldp32(m, 0x042d06b0u);
    m_st32(m, out_va + 0u, m_ld32(m, zvec + 0u));
    m_st32(m, out_va + 4u, m_ld32(m, zvec + 4u));
    m_st32(m, out_va + 8u, m_ld32(m, zvec + 8u));

    if ((w0 & 0xffffu) == 0xffffu || w9 == 0xffff0000u) {
        c->sp = saved_sp;
        return 0u;
    }

    // Copy 3x16B identity matrix from rodata into [sp_va..sp_va+0x2f]
    m_st64(m, sp_va + 0x00u, m_ld64(m, 0x039d5680u));
    m_st64(m, sp_va + 0x08u, m_ld64(m, 0x039d5688u));
    m_st64(m, sp_va + 0x10u, m_ld64(m, 0x039d59a0u));
    m_st64(m, sp_va + 0x18u, m_ld64(m, 0x039d59a8u));
    m_st64(m, sp_va + 0x20u, m_ld64(m, 0x039d50f0u));
    m_st64(m, sp_va + 0x28u, m_ld64(m, 0x039d50f8u));

    int32_t  unit_idx = (int16_t)(w0 & 0xffffu);
    int32_t  bone_idx = (int32_t)w9 >> 16;
    uint32_t m8a8     = m_ldp32(m, self + 0x8a8u);
    uint32_t arr      = m_ldp32(m, m8a8 + 0x38u);
    uint32_t elem     = m_ldp32(m, (uint32_t)((int32_t)arr + (unit_idx << 3)));
    uint64_t unit     = m_ld64(m, elem);
    uint64_t fn70     = m_ld64(m, m_ldp32(m, (uint32_t)unit) + 0x70u);

    c->x[0] = unit;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)(uint32_t)bone_idx;
    t12_call(c, fn70, 0x017cfab8ull);

    m_st32(m, out_va + 0u, m_ld32(m, sp_va + 0x0cu));
    m_st32(m, out_va + 4u, m_ld32(m, sp_va + 0x1cu));
    m_st32(m, out_va + 8u, m_ld32(m, sp_va + 0x2cu));

    c->sp = saved_sp;
    return 1u;
}

ACNH_HOT void hle_game_017cf9a0(Cpu *c) {
    c->x[0] = (uint64_t)t12_human_get_bone_pos_impl(c, (uint32_t)c->x[0],
                                                    (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

// 41. 0x017d45f0: HumanModelComponent::vfn_560 (99 insns — head/center pos update on Player & Villagers!)
static void t12_human_vfn560_impl(Cpu *c, uint32_t self) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp_va;

    uint32_t w0 = m_ld32(m, self + 0xbf8u);
    uint32_t w8;
    if ((w0 >> 16) == 0xffffu || (w0 & 0xffffu) == 0xffffu) {
        uint64_t m8a8 = m_ld64(m, self + 0x8a8u);
        if (m8a8 == 0ull) {
            w8 = 0xffff0000u;
            w0 = 0x0000ffffu;
        } else {
            t12_call(c, 0x017cc070ull, 0x017d462cull);
            uint32_t tbl      = (uint32_t)c->x[0];
            uint64_t name_ptr = m_ld64(m, tbl + 0x50u);
            uint64_t vtbl_str = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp_va + 0x00u, vtbl_str);
            m_st64(m, sp_va + 0x08u, name_ptr);
            c->x[0] = m8a8;
            c->x[1] = (uint64_t)sp_va;
            t12_call(c, 0x02ab6ad0ull, 0x017d464cull);
            w0 = (uint32_t)c->x[0];
            w8 = w0 & 0xffff0000u;
        }
    } else {
        w8 = w0 & 0xffff0000u;
    }

    if ((w0 & 0xffffu) == 0xffffu || w8 == 0xffff0000u) {
        c->sp = saved_sp;
        return;
    }

    m_st64(m, sp_va + 0x00u, m_ld64(m, 0x039d5680u));
    m_st64(m, sp_va + 0x08u, m_ld64(m, 0x039d5688u));
    m_st64(m, sp_va + 0x10u, m_ld64(m, 0x039d59a0u));
    m_st64(m, sp_va + 0x18u, m_ld64(m, 0x039d59a8u));
    m_st64(m, sp_va + 0x20u, m_ld64(m, 0x039d50f0u));
    m_st64(m, sp_va + 0x28u, m_ld64(m, 0x039d50f8u));

    int32_t  unit_idx = (int16_t)(w0 & 0xffffu);
    int32_t  bone_idx = (int32_t)w8 >> 16;
    uint32_t m8a8     = m_ldp32(m, self + 0x8a8u);
    uint32_t arr      = m_ldp32(m, m8a8 + 0x38u);
    uint32_t elem     = m_ldp32(m, (uint32_t)((int32_t)arr + (unit_idx << 3)));
    uint64_t unit     = m_ld64(m, elem);
    uint64_t fn70     = m_ld64(m, m_ldp32(m, (uint32_t)unit) + 0x70u);

    c->x[0] = unit;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = (uint64_t)(uint32_t)bone_idx;
    t12_call(c, fn70, 0x017d46b8ull);

    uint64_t p_a00 = m_ld64(m, self + 0xa00u);
    if (p_a00 != 0ull) {
        uint64_t p_280 = m_ld64(m, (uint32_t)p_a00 + 0x280u);
        if (p_280 != 0ull) {
            c->x[0] = p_280;
            c->x[1] = 0ull;
            t12_call(c, 0x02f520d0ull, 0x017d46d0ull);
            uint32_t vptr = (uint32_t)c->x[0];
            float vx = m_ldf32(m, vptr + 0u);
            float vy = m_ldf32(m, vptr + 4u);
            float vz = m_ldf32(m, vptr + 8u);
            for (uint32_t r = 0u; r < 3u; r++) {
                uint32_t rb = sp_va + (r << 4);
                float m0 = m_ldf32(m, rb + 0u);
                float m1 = m_ldf32(m, rb + 4u);
                float m2 = m_ldf32(m, rb + 8u);
                float m3 = m_ldf32(m, rb + 12u);
                float s  = m3 + (((m0 * vx) + (m1 * vy)) + (m2 * vz));
                m_stf32(m, rb + 12u, s);
            }
        }
    }

    m_st32(m, self + 0xd24u, m_ld32(m, sp_va + 0x0cu));
    m_st32(m, self + 0xd28u, m_ld32(m, sp_va + 0x1cu));
    m_st32(m, self + 0xd2cu, m_ld32(m, sp_va + 0x2cu));

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017d45f0(Cpu *c) {
    t12_human_vfn560_impl(c, (uint32_t)c->x[0]);
}

// 42. 0x017eadf0: HumanModelComponent::updateAnimEventFlags (100 insns)
static void t12_human_update_anim_evt_impl(Cpu *c, uint32_t dst_va, uint64_t mcomp, uint32_t slot) {
    uint8_t *m = c->mem;
    if (mcomp == 0ull) {
        return;
    }
    uint64_t p890 = m_ld64(m, (uint32_t)mcomp + 0x890u);
    if (p890 == 0ull) {
        return;
    }
    c->x[0] = p890;
    c->x[1] = (uint64_t)slot;
    t12_call(c, 0x02662d70ull, 0x017eae28ull);
    uint64_t x20 = c->x[0];
    if (x20 == 0ull) {
        return;
    }
    uint32_t x20_32 = (uint32_t)x20;
    if ((m_ld8(m, x20_32 + 0x31u) & 0x40u) == 0u) {
        return;
    }
    uint32_t n = m_ld32(m, x20_32 + 0x9cu);
    if (n == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t cap = m_ld32(m, x20_32 + 0x10u);
        uint64_t arr = m_ld64(m, x20_32 + 0x18u);
        uint64_t x22 = ((uint64_t)i < (uint64_t)cap) ? (arr + ((uint64_t)i << 5)) : arr;
        if (x22 == 0ull) {
            continue;
        }
        uint32_t hdr = m_ldp32(m, (uint32_t)x22);
        if (m_ld32(m, hdr + 4u) != 0xeu) {
            continue;
        }
        c->x[0] = x20;
        c->x[1] = x22;
        c->x[2] = 2ull;
        t12_call(c, 0x02f29b60ull, 0x017eae80ull);
        uint32_t w21 = (uint32_t)c->x[0];

        c->x[0] = x20;
        c->x[1] = x22;
        c->x[2] = 1ull;
        t12_call(c, 0x02f29b60ull, 0x017eae94ull);
        uint32_t w23 = (uint32_t)c->x[0];

        c->x[0] = x20;
        c->x[1] = x22;
        c->x[2] = 0ull;
        t12_call(c, 0x02f29940ull, 0x017eaea8ull);
        uint32_t w0 = (uint32_t)c->x[0];

        if ((w23 & 1u) != 0u) {
            if (w0 <= 7u) {
                uint8_t cur = m_ld8(m, dst_va + 1u);
                m_st8(m, dst_va + 1u, (uint8_t)(cur | (uint8_t)(1u << (w0 & 7u))));
            }
            m_st8(m, dst_va, 1u);
        }
        if ((w21 & 1u) != 0u) {
            if (w0 <= 7u) {
                uint8_t cur = m_ld8(m, dst_va + 2u);
                m_st8(m, dst_va + 2u, (uint8_t)(cur | (uint8_t)(1u << (w0 & 7u))));
            }
            m_st8(m, dst_va, 1u);
        }
    }
}

ACNH_HOT void hle_game_017eadf0(Cpu *c) {
    t12_human_update_anim_evt_impl(c, (uint32_t)c->x[0], c->x[1], (uint32_t)c->x[2]);
}

// 43. 0x01046c90: ModelComponent::isPlayingAnimName (73 insns)
static uint32_t t12_model_is_playing_anim_impl(Cpu *c, uint32_t self, uint64_t str_obj, uint32_t slot) {
    uint8_t *m    = c->mem;
    uint64_t p890 = m_ld64(m, self + 0x890u);
    if (p890 == 0ull) {
        return 0u;
    }
    c->x[0] = p890;
    c->x[1] = (uint64_t)slot;
    t12_call(c, 0x026623f0ull, 0x01046cb4ull);
    uint64_t x20 = c->x[0];

    uint64_t fn18_a = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u);
    c->x[0] = x20;
    t12_call(c, fn18_a, 0x01046cc4ull);

    uint64_t fn18_b = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x18u);
    c->x[0] = x20;
    t12_call(c, fn18_b, 0x01046cd4ull);

    uint64_t s1     = m_ld64(m, (uint32_t)x20 + 8u);
    uint64_t fn18_s = m_ld64(m, m_ldp32(m, (uint32_t)str_obj) + 0x18u);
    c->x[0] = str_obj;
    t12_call(c, fn18_s, 0x01046ce8ull);

    uint64_t s2 = m_ld64(m, (uint32_t)str_obj + 8u);
    if (s1 == s2) {
        return 1u;
    }
    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t a1  = (uint32_t)m_ld64(m, (uint32_t)x20 + 8u);
    uint32_t a2  = (uint32_t)s2;
    uint32_t idx = 0u;
    for (;;) {
        uint8_t b1 = m_ld8(m, a1 + idx);
        uint8_t b2 = m_ld8(m, a2 + idx);
        if (b1 != b2) return 0u;
        if (b1 == nul) return 1u;
        if (idx + 1u > 0x80000u) return 0u;
        b1 = m_ld8(m, a1 + idx + 1u);
        b2 = m_ld8(m, a2 + idx + 1u);
        if (b1 != b2) return 0u;
        if (b1 == nul) return 1u;
        idx += 2u;
    }
}

ACNH_HOT void hle_game_01046c90(Cpu *c) {
    c->x[0] = (uint64_t)t12_model_is_playing_anim_impl(c, (uint32_t)c->x[0], c->x[1], (uint32_t)c->x[2]);
}

// 44. 0x017bee00: HumanBase::getGroundNormal (58 insns — returns float3 in s0..s2)
static void t12_human_get_ground_normal_impl(Cpu *c, uint32_t self) {
    uint8_t *m   = c->mem;
    uint64_t pa0 = m_ld64(m, self + 0xa0u);
    if (pa0 != 0ull && (m_ld8(m, (uint32_t)pa0 + 0x178u) & 1u) != 0u) {
        uint32_t p32 = (uint32_t)pa0;
        v_set32(&c->v[0], m_ld32(m, p32 + 0x4fe0u));
        v_set32(&c->v[1], m_ld32(m, p32 + 0x4fe4u));
        v_set32(&c->v[2], m_ld32(m, p32 + 0x4fe8u));
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xc0ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t pos_va = m_ld64(m, self + 0x68u) + 0x278ull;
    c->x[0] = (uint64_t)sp_va;
    t12_call(c, 0x0101ace0ull, 0x017bee3cull);

    uint32_t zvec = m_ldp32(m, 0x042d06b0u);
    m_st64(m, sp_va + 0x48u, 7ull);
    m_st32(m, sp_va + 0x50u, 0u);
    m_st64(m, sp_va + 0x54u, m_ld64(m, zvec));
    m_st32(m, sp_va + 0x5cu, m_ld32(m, zvec + 8u));
    m_st8(m, sp_va + 0x60u, 0u);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t12_call(c, 0x0152b260ull, 0x017bee70ull);

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0de8u));
    m_st32(m, sp_va + 0x78u, 0u);
    c->x[0] = mgr + 0x28ull;
    c->x[1] = pos_va;
    c->x[2] = (uint64_t)sp_va;
    t12_call(c, 0x011573e0ull, 0x017bee90ull);

    uint32_t u0 = m_ld32(m, sp_va + 0x38u);
    uint32_t u1 = m_ld32(m, sp_va + 0x3cu);
    uint32_t u2 = m_ld32(m, sp_va + 0x40u);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t12_call(c, 0x0152b3e0ull, 0x017beea0ull);

    c->x[0] = (uint64_t)sp_va;
    t12_call(c, 0x0101adc0ull, 0x017beea8ull);

    v_set32(&c->v[0], u0);
    v_set32(&c->v[1], u1);
    v_set32(&c->v[2], u2);
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017bee00(Cpu *c) {
    t12_human_get_ground_normal_impl(c, (uint32_t)c->x[0]);
}

// 45-47. 0x017be9c0 (HumanBase::calcPhase3) / 0x01e5a570 / 0x01da9f40 (Player::calcPhase3, #1 grp hotspot!)
static void t12_human_base_calc_p3_impl(Cpu *c, uint32_t self) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xb0ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t x19 = t12_human_get_mcomp_or_dummy(c, self,
                                                0x017bece8ull, 0x017becfcull,
                                                0x017bed14ull, 0x017bed20ull);

#ifndef GAME_HOT_HLE_STANDALONE
    t12_human_get_ground_normal_impl(c, self);
#else
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017bee00ull, 0x017bea14ull);
#endif
    // [x29 - 0x40] = sp_va + 0x60..0x68
    m_st32(m, sp_va + 0x60u, le_ld32(c->v[0].b));
    m_st32(m, sp_va + 0x64u, le_ld32(c->v[1].b));
    m_st32(m, sp_va + 0x68u, le_ld32(c->v[2].b));

    uint32_t xf1 = m_ldp32(m, self + 0x68u);
    m_st32(m, sp_va + 0x30u, m_ld32(m, xf1 + 0x2b4u));
    c->x[0] = (uint64_t)(sp_va + 0x60u);
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t12_call(c, 0x0101d3d0ull, 0x017bea34ull);

    uint64_t vtbl_str = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp_va + 0x30u, vtbl_str);
    m_st64(m, sp_va + 0x38u, 0x039c1878ull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t12_call(c, 0x017d35e0ull, 0x017bea58ull);

    uint32_t xf2 = m_ldp32(m, self + 0x68u);
    m_st32(m, sp_va + 0x30u, m_ld32(m, xf2 + 0x2b4u));
    c->x[0] = (uint64_t)(sp_va + 0x60u);
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t12_call(c, 0x0101d4f0ull, 0x017bea70ull);

    m_st64(m, sp_va + 0x30u, vtbl_str);
    m_st64(m, sp_va + 0x38u, 0x0392a189ull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t12_call(c, 0x017d35e0ull, 0x017bea88ull);

    uint32_t xf3 = m_ldp32(m, self + 0x68u);
    v_set32(&c->v[0], m_ld32(m, xf3 + 0x2dcu));
    m_st64(m, sp_va + 0x30u, vtbl_str);
    m_st64(m, sp_va + 0x38u, 0x03934142ull);
    c->x[0] = x19;
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    t12_call(c, 0x017d35e0ull, 0x017beaa8ull);

    uint64_t mc_now = m_ld64(m, self + 0x60u);
    if (mc_now != 0ull) {
        uint64_t m8a8 = m_ld64(m, (uint32_t)mc_now + 0x8a8u);
        c->x[0] = (uint64_t)(sp_va + 0x30u);
        c->x[1] = m8a8 + 0x238ull;
        t12_call_01058f00(c, 0x017beac0ull);

        uint32_t zvec = m_ldp32(m, 0x042d06b0u);
        m_st64(m, sp_va + 0x20u, m_ld64(m, zvec));
        m_st32(m, sp_va + 0x28u, m_ld32(m, zvec + 8u));

        uint64_t mc1 = t12_human_get_mcomp_or_dummy(c, self,
                                                    0x017bed78ull, 0x017bed8cull,
                                                    0x017beda4ull, 0x017bedb0ull);
        uint32_t ok1;
#ifndef GAME_HOT_HLE_STANDALONE
        ok1 = t12_human_get_bone_pos_impl(c, (uint32_t)mc1, 0xdu, sp_va + 0x20u);
#else
        c->x[0] = mc1;
        c->x[1] = 0xdull;
        c->x[2] = (uint64_t)(sp_va + 0x20u);
        t12_call(c, 0x017cf9a0ull, 0x017beb08ull);
        ok1 = (uint32_t)c->x[0] & 1u;
#endif
        if (ok1 != 0u) {
            t12_mtx34_mul_vec3_inplace(m, sp_va + 0x30u, sp_va + 0x20u);
        }

        m_st64(m, sp_va + 0x10u, m_ld64(m, zvec));
        m_st32(m, sp_va + 0x18u, m_ld32(m, zvec + 8u));

        uint64_t mc2 = t12_human_get_mcomp_or_dummy(c, self,
                                                    0x017bedc0ull, 0x017bedd4ull,
                                                    0x017bedecull, 0x017bedf8ull);
        uint32_t ok2;
#ifndef GAME_HOT_HLE_STANDALONE
        ok2 = t12_human_get_bone_pos_impl(c, (uint32_t)mc2, 0x11u, sp_va + 0x10u);
#else
        c->x[0] = mc2;
        c->x[1] = 0x11ull;
        c->x[2] = (uint64_t)(sp_va + 0x10u);
        t12_call(c, 0x017cf9a0ull, 0x017bebbcull);
        ok2 = (uint32_t)c->x[0] & 1u;
#endif
        if (ok2 != 0u) {
            t12_mtx34_mul_vec3_inplace(m, sp_va + 0x30u, sp_va + 0x10u);
        }

        float z_foot_a = m_ldf32(m, sp_va + 0x18u);
        float z_foot_b = m_ldf32(m, sp_va + 0x28u);
        uint32_t cmp_gt = (z_foot_a > z_foot_b) ? 1u : 0u;
        m_st64(m, sp_va + 0x00u, vtbl_str);
        m_st64(m, sp_va + 0x08u, 0x0398d859ull);
        c->x[0] = x19;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = (uint64_t)cmp_gt;
        t12_call(c, 0x017d04a0ull, 0x017bec60ull);
    }

    uint64_t evt_dst = x19 + 0x46b9ull;
#ifndef GAME_HOT_HLE_STANDALONE
    // Inlined 0x017eb0b0 (3 insns: strh wzr, [x0]; strb wzr, [x0, #2]; ret)
    m_st16(m, (uint32_t)evt_dst, 0u);
    m_st8(m, (uint32_t)evt_dst + 2u, 0u);
#else
    c->x[0] = evt_dst;
    t12_call(c, 0x017eb0b0ull, 0x017bec70ull);
#endif

    uint64_t mc3 = t12_human_get_mcomp_or_dummy(c, self,
                                                0x017bed30ull, 0x017bed44ull,
                                                0x017bed5cull, 0x017bed68ull);
    uint32_t slot;
#ifndef GAME_HOT_HLE_STANDALONE
    // Inlined 0x017d4ff0 (21 insns: bit 1 of [mc3 + 0xdc0] if [mc3 + 0x890] != 0)
    slot = (m_ld64(m, (uint32_t)mc3 + 0x890u) != 0ull &&
            (m_ld32(m, (uint32_t)mc3 + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
#else
    c->x[0] = mc3;
    t12_call(c, 0x017d4ff0ull, 0x017bec98ull);
    slot = (uint32_t)c->x[0];
#endif
    m_st32(m, sp_va + 0x30u, slot);

#ifndef GAME_HOT_HLE_STANDALONE
    t12_human_update_anim_evt_impl(c, (uint32_t)evt_dst, x19, slot);
    if (slot != 0u) {
        t12_human_update_anim_evt_impl(c, (uint32_t)evt_dst, x19, 0u);
    }
#else
    c->x[0] = evt_dst;
    c->x[1] = x19;
    c->x[2] = (uint64_t)slot;
    t12_call(c, 0x017eadf0ull, 0x017becacull);
    if (m_ld32(m, sp_va + 0x30u) != 0u) {
        c->x[0] = evt_dst;
        c->x[1] = x19;
        c->x[2] = 0ull;
        t12_call(c, 0x017eadf0ull, 0x017becc4ull);
    }
#endif

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017be9c0(Cpu *c) {
    t12_human_base_calc_p3_impl(c, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_01e5a570(Cpu *c) {
    t12_human_base_calc_p3_impl(c, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_01da9f40(Cpu *c) {
    t12_human_base_calc_p3_impl(c, (uint32_t)c->x[0]);
}

// 48. 0x017d25e0: HumanModelComponent::calcPhase3 (125 insns — Player + every Villager in Phase 3!)
static void t12_human_model_calc_p3_impl(Cpu *c, uint32_t self) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    c->x[0] = (uint64_t)self;
    t12_call_01044020(c, 0x017d25f8ull);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017d2810ull, 0x017d2600ull);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017d2ac0ull, 0x017d2608ull);

    uint64_t fn560 = m_ld64(m, m_ldp32(m, self) + 0x560u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn560 == 0x017d45f0ull, 1)) {
        t12_human_vfn560_impl(c, self);
    } else {
        c->x[0] = (uint64_t)self;
        t12_call(c, fn560, 0x017d2618ull);
    }
#else
    c->x[0] = (uint64_t)self;
    t12_call(c, fn560, 0x017d2618ull);
#endif

    c->x[0] = (uint64_t)self;
    c->x[1] = 2ull;
    t12_call(c, 0x017d1f10ull, 0x017d2624ull);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017d2cf0ull, 0x017d262cull);

    uint32_t bone_id = m_ld32(m, self + 0x48ccu);
    if (bone_id != 0u) {
        uint32_t zvec = m_ldp32(m, 0x042d06b0u);
        m_st64(m, sp_va + 0x08u, m_ld64(m, zvec));
        m_st32(m, sp_va + 0x10u, m_ld32(m, zvec + 8u));
        uint32_t got_bone;
#ifndef GAME_HOT_HLE_STANDALONE
        got_bone = t12_human_get_bone_pos_impl(c, self, bone_id, sp_va + 0x08u);
#else
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)bone_id;
        c->x[2] = (uint64_t)(sp_va + 0x08u);
        t12_call(c, 0x017cf9a0ull, 0x017d265cull);
        got_bone = (uint32_t)c->x[0] & 1u;
#endif
        if (got_bone != 0u) {
            uint64_t x20   = m_ld64(m, m_ldp32(m, self + 0x48u) + 0x90u);
            uint32_t g_ptr = m_ldp32(m, 0x042d6d90u);
            if ((t12_lda8(c, g_ptr) & 1u) == 0u) {
                c->x[0] = (uint64_t)g_ptr;
                t12_call(c, 0x0320e3e0ull, 0x017d27d4ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d6d98u), m_ld64(m, 0x042d6da0u) + 0x10ull);
                    c->x[0] = (uint64_t)g_ptr;
                    t12_call(c, 0x0320e3f0ull, 0x017d27fcull);
                }
            }
            if (x20 != 0ull) {
                uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u);
                c->x[0] = x20;
                c->x[1] = m_ld64(m, 0x042d6d98u);
                t12_call(c, fn10, 0x017d2694ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = x20;
                    c->x[1] = (uint64_t)(sp_va + 0x08u);
                    t12_call(c, 0x01155b90ull, 0x017d26a4ull);
                }
            }
        }
    }

    m_st32(m, m_ldp32(m, 0x042e8f30u), 0u);
    uint64_t vtbl_str = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp_va + 0x08u, vtbl_str);
    m_st64(m, sp_va + 0x10u, 0x0392a1a2ull);

    uint32_t slot_w2 = 0u;
    if (m_ld64(m, self + 0x890u) != 0ull) {
        slot_w2 = ((m_ld32(m, self + 0xdc0u) & 2u) != 0u) ? 1u : 0u;
    }
    m_st32(m, sp_va + 0x1cu, slot_w2);

    uint32_t is_playing;
#ifndef GAME_HOT_HLE_STANDALONE
    is_playing = t12_model_is_playing_anim_impl(c, self, (uint64_t)(sp_va + 0x08u), slot_w2);
#else
    c->x[0] = (uint64_t)self;
    c->x[1] = (uint64_t)(sp_va + 0x08u);
    c->x[2] = (uint64_t)slot_w2;
    t12_call(c, 0x01046c90ull, 0x017d271cull);
    is_playing = (uint32_t)c->x[0] & 1u;
#endif

    float target = (is_playing != 0u) ? 10.0f : 0.0f;
    float cur    = m_ldf32(m, self + 0x4924u);
    if (cur < target) {
        float nxt = cur + 1.0f;
        int   use_tgt = (nxt >= target) || (nxt < cur);
        m_stf32(m, self + 0x4924u, use_tgt ? target : nxt);
    } else if (cur > target) {
        float nxt = cur + (-1.0f);
        int   use_tgt = (!(nxt > target)) || (cur < nxt);
        m_stf32(m, self + 0x4924u, use_tgt ? target : nxt);
    }

    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    t12_call(c, 0x017cf3f0ull, 0x017d2790ull);
    float f0 = u32_to_f32(le_ld32(c->v[0].b));
    float f1 = m_ldf32(m, self + 0x4924u);
    v_set32(&c->v[0], f32_to_u32(f0 + f1));

    c->x[0] = (uint64_t)self;
    c->x[1] = m_ld64(m, 0x042e8da0u);
    t12_call(c, 0x010470a0ull, 0x017d27a8ull);

    m_st8(m, self + 0x4938u, m_ld8(m, self + 0x4939u));
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017d25e0(Cpu *c) {
    t12_human_model_calc_p3_impl(c, (uint32_t)c->x[0]);
}

// 49. 0x01dbd580: PlayerModelComponent::calcPhase3 (39 insns)
ACNH_HOT void hle_game_01dbd580(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    t12_human_model_calc_p3_impl(c, self);
#else
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017d25e0ull, 0x01dbd594ull);
#endif

    uint64_t owner = m_ld64(m, self + 0x48u);
    uint32_t g_ptr = m_ldp32(m, 0x042d25f0u);
    if ((t12_lda8(c, g_ptr) & 1u) == 0u) {
        c->x[0] = (uint64_t)g_ptr;
        t12_call(c, 0x0320e3e0ull, 0x01dbd5e8ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x042d25f8u), m_ld64(m, 0x042d2610u) + 0x10ull);
            c->x[0] = (uint64_t)g_ptr;
            t12_call(c, 0x0320e3f0ull, 0x01dbd610ull);
        }
    }
    if (owner != 0ull) {
        uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)owner) + 0x20u);
        c->x[0] = owner;
        c->x[1] = m_ld64(m, 0x042d25f8u);
        t12_call(c, fn20, 0x01dbd5c4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = owner;
            c->x[1] = 0ull;
            t12_call(c, 0x01da7b20ull, c->x[30]);
        }
    }
}

// 50. 0x017d2520: HumanModelComponent::calcPhase2 (46 insns — Player + every Villager in Phase 2!)
ACNH_HOT void hle_game_017d2520(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp_va;

    uint64_t fn568 = m_ld64(m, m_ldp32(m, self) + 0x568u);
    c->x[0] = (uint64_t)self;
    t12_call(c, fn568, 0x017d2540ull);

    c->x[0] = (uint64_t)self + 0xb60ull;
    t12_call(c, 0x017f1220ull, 0x017d2548ull);

    c->x[0] = (uint64_t)self + 0xb78ull;
    t12_call(c, 0x017f91c0ull, 0x017d2550ull);

    c->x[0] = (uint64_t)self;
    t12_call(c, 0x017d1030ull, 0x017d2558ull);

    c->x[0] = (uint64_t)self;
    c->x[1] = 0ull;
    t12_call(c, 0x01046e10ull, 0x017d2568ull);
    uint32_t res_p = (uint32_t)c->x[0];
    m_st32(m, sp_va + 0x08u, m_ld32(m, res_p + 0x58u));

    c->x[0] = (uint64_t)(sp_va + 0x08u);
    t12_call(c, 0x017e58c0ull, 0x017d2578ull);
    uint64_t p_info = c->x[0];

    uint8_t flag = 0u;
    if (p_info != 0ull) {
        c->x[0] = p_info;
        t12_call(c, 0x017caf10ull, 0x017d2588ull);
        uint64_t bits = c->x[0];
        if (bits != 0ull) {
            flag = ((m_ld8(m, (uint32_t)bits + 1u) & 0x08u) != 0u) ? 1u : 0u;
        }
    }
    m_st8(m, self + 0x91au, flag);
    c->sp = saved_sp;
}

// 51. 0x01045ad0: ModelComponent::setSubModelFlag40 (64 insns)
static void t12_model_set_flag40_impl(Cpu *c, uint32_t self, uint32_t set_bit) {
    uint8_t *m    = c->mem;
    uint64_t p8a8 = m_ld64(m, self + 0x8a8u);
    if (p8a8 == 0ull) {
        return;
    }
    int32_t cnt = (int32_t)m_ld32(m, (uint32_t)p8a8 + 0x30u);
    if (cnt < 1) {
        return;
    }
    uint32_t n_u = (uint32_t)cnt;
    if ((set_bit & 1u) != 0u) {
        for (uint32_t i = 0u; i < n_u; i++) {
            uint64_t cur8a8 = m_ld64(m, self + 0x8a8u);
            if (cur8a8 == 0ull) continue;
            uint32_t arr  = m_ldp32(m, (uint32_t)cur8a8 + 0x38u);
            uint32_t elem = m_ldp32(m, arr + (i << 3));
            uint64_t unit = m_ld64(m, elem);
            uint64_t sub  = (unit != 0ull) ? m_ld64(m, (uint32_t)unit + 0x70u) : 0ull;
            if (sub == 0ull) continue;
            uint32_t sub32 = (uint32_t)sub;
            int32_t  n     = (int32_t)m_ld32(m, sub32 + 8u);
            if (n < 1) continue;
            for (int32_t k = 0; k < n; ) {
                uint32_t f_arr = m_ldp32(m, sub32 + 0x10u);
                uint32_t off   = (uint32_t)k << 2;
                m_st32(m, f_arr + off, m_ld32(m, f_arr + off) | 0x40u);
                k++;
                n = (int32_t)m_ld32(m, sub32 + 8u);
            }
        }
    } else {
        for (uint32_t i = 0u; i < n_u; i++) {
            uint64_t cur8a8 = m_ld64(m, self + 0x8a8u);
            if (cur8a8 == 0ull) continue;
            uint32_t arr  = m_ldp32(m, (uint32_t)cur8a8 + 0x38u);
            uint32_t elem = m_ldp32(m, arr + (i << 3));
            uint64_t unit = m_ld64(m, elem);
            uint64_t sub  = (unit != 0ull) ? m_ld64(m, (uint32_t)unit + 0x70u) : 0ull;
            if (sub == 0ull) continue;
            uint32_t sub32 = (uint32_t)sub;
            int32_t  n     = (int32_t)m_ld32(m, sub32 + 8u);
            if (n < 1) continue;
            for (int32_t k = 0; k < n; ) {
                uint32_t f_arr = m_ldp32(m, sub32 + 0x10u);
                uint32_t off   = (uint32_t)k << 2;
                m_st32(m, f_arr + off, m_ld32(m, f_arr + off) & ~0x40u);
                k++;
                n = (int32_t)m_ld32(m, sub32 + 8u);
            }
        }
    }
}

ACNH_HOT void hle_game_01045ad0(Cpu *c) {
    t12_model_set_flag40_impl(c, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// 52. 0x010d6e30: ChildAttach::calcPhase3 (44 insns — #2 P3 grp hotspot = 0.18-0.28 ms/f!)
ACNH_HOT void hle_game_010d6e30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp             = (uint64_t)sp_va;

    m_st32(m, sp_va + 0x10u, m_ld32(m, self + 0x234u));
    m_st32(m, sp_va + 0x38u, m_ld32(m, self + 0x230u));

    c->x[0] = (uint64_t)(sp_va + 0x20u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = (uint64_t)(sp_va + 0x38u);
    c->x[3] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0103fef0(c);
#else
    t12_call(c, 0x0103fef0ull, 0x010d6e68ull);
#endif

    uint64_t a1 = m_ld64(m, sp_va + 0x20u);
    if (a1 != 0ull && m_ld8(m, sp_va + 0x28u) != 0u && m_ld8(m, sp_va + 0x2au) != 0u) {
        m_st32(m, sp_va + 0x38u, m_ld32(m, (uint32_t)a1 + 0x234u));
        m_st32(m, sp_va + 0x08u, m_ld32(m, self + 0x234u));

        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)(sp_va + 0x38u);
        c->x[2] = (uint64_t)(sp_va + 0x08u);
        c->x[3] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0103fef0(c);
#else
        t12_call(c, 0x0103fef0ull, 0x010d6ea4ull);
#endif

        uint64_t a2 = m_ld64(m, sp_va + 0x10u);
        if (a2 != 0ull && m_ld8(m, sp_va + 0x18u) != 0u && m_ld8(m, sp_va + 0x1au) != 0u) {
            uint64_t mc2 = m_ld64(m, (uint32_t)a2 + 0x60u);
            if (mc2 != 0ull) {
                uint32_t bit9  = (m_ld32(m, (uint32_t)mc2 + 0x8f8u) >> 9) & 1u;
                uint64_t my_mc = m_ld64(m, self + 0x60u);
#ifndef GAME_HOT_HLE_STANDALONE
                t12_model_set_flag40_impl(c, (uint32_t)my_mc, bit9);
#else
                c->x[0] = my_mc;
                c->x[1] = (uint64_t)bit9;
                t12_call(c, 0x01045ad0ull, 0x010d6ed4ull);
#endif
            }
        }
        // 0x01040040 is a verified 1-insn pure `ret` (0xd65f03c0)
    }

    c->sp = saved_sp;
}

// 53. 0x020806d0: FieldObjState::calcPhase1 (14 insns — 4-insn fast-out when ([this+0x2a0]|2)!=6)
ACNH_HOT void hle_game_020806d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if ((m_ld32(m, self + 0x2a0u) | 2u) != 6u) {
        return;
    }
    c->x[0] = (uint64_t)self;
    t12_call(c, 0x0207ea20ull, 0x020806f4ull);
    c->x[0] = (uint64_t)self + 0x298ull;
    t12_call(c, 0x014654e0ull, c->x[30]);
}

// 54. 0x020785b0: FieldObjGrid::calcPhase1 (3-insn fast-out when [this+0x28c]==-1; else 0x020783e0)
ACNH_HOT void hle_game_020785b0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    if (m_ld32(m, self + 0x28cu) == 0xffffffffu) {
        return;
    }
    t12_call(c, 0x020783e0ull, c->x[30]);
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t12_sys_table[] = {
    { 0x02da7150u, hle_game_02da7150,     "game_02da7150_eui_JobMgr_execute" },
    { 0x029b6e40u, hle_game_029b6e40,     "game_029b6e40_sead_WorkerMgr_sync" },
    { 0x029b6c90u, hle_game_029b6c90,     "game_029b6c90_sead_WorkerMgr_run" },
    { 0x01049f90u, hle_game_01049f90,     "game_01049f90_ActorMultiCalc_loop" },
    { 0x010d3d80u, hle_game_t12_010d3d80, "game_010d3d80_ThreadBarrier_wait" },
    { 0x01af3440u, hle_game_01af3440,     "game_01af3440_IsLargeFont" },
    { 0x01b1c560u, hle_game_01b1c560,     "game_01b1c560_DialogueFontScale" },
    { 0x02d9f220u, hle_game_02d9f220,     "game_02d9f220_eui_getCurrentCoreSlot" },
    { 0x01527fe0u, hle_game_01527fe0,     "game_01527fe0_FieldGridSlot_getSlot" },
    { 0x031ff260u, hle_game_031ff260,     "game_031ff260_mc_JobPool_enqueue" },
    { 0x02a09530u, hle_game_02a09530,     "game_02a09530_PtrArrayImpl_heapSort" },
    { 0x020bf660u, hle_game_020bf660,     "game_020bf660_RotGrid_isActive" },
    { 0x020bf820u, hle_game_t12_020bf820, "game_020bf820_RotGrid_project" },
    { 0x010700f0u, hle_game_010700f0,     "game_010700f0_FieldGrid2D_decay" },
    { 0x019f11a0u, hle_game_019f11a0,     "game_019f11a0_TileArea2x2_check" },
    { 0x01050910u, hle_game_01050910,     "game_01050910_Color4f_lerp3" },
    { 0x01049cd0u, hle_game_01049cd0,     "game_01049cd0_ActorMultiCalc_calc" },
    { 0x01af34d0u, hle_game_01af34d0,     "game_01af34d0_FcpxFontLookup" },
    { 0x01037a50u, hle_game_01037a50,     "game_01037a50_Offset24Getter" },
    { 0x0101e660u, hle_game_0101e660,     "game_0101e660_MsbtTagStack_process" },
    { 0x02da7030u, hle_game_02da7030,     "game_02da7030_eui_JobMgr_start" },
    { 0x02dd43b0u, hle_game_02dd43b0,     "game_02dd43b0_eui_Calc" },
    { 0x0104a1d0u, hle_game_0104a1d0,     "game_0104a1d0_ActorMgr_calc" },
    { 0x02da7390u, hle_game_02da7390,     "game_02da7390_eui_JobMgr_popAndExec" },
    { 0x02da7ac0u, hle_game_02da7ac0,     "game_02da7ac0_eui_JobWorker_loop" },
    { 0x014ddf40u, hle_game_014ddf40,     "game_014ddf40_FieldUnitBitset_setRect_atomic" },
    { 0x014de080u, hle_game_014de080,     "game_014de080_FieldUnitBitset_setCircle_atomic" },
    { 0x0103fef0u, hle_game_0103fef0,     "game_0103fef0_ActorHandle_lock" },
    { 0x017f95b0u, hle_game_017f95b0,     "game_017f95b0_ItemEquipChild_calcP1" },
    { 0x014dca10u, hle_game_014dca10,     "game_014dca10_SyncAnimField_calcP1" },
    { 0x01114dd0u, hle_game_01114dd0,     "game_01114dd0_Camera_calcTargetBounds" },
    { 0x01114910u, hle_game_01114910,     "game_01114910_Camera_calcLookAtBounds" },
    { 0x01102e50u, hle_game_01102e50,     "game_01102e50_Camera_updateViewMtx" },
    { 0x01116d90u, hle_game_01116d90,     "game_01116d90_Camera_calcPhase2" },
    { 0x010b2b50u, hle_game_010b2b50,     "game_010b2b50_WindFieldMgr_queryObb" },
    { 0x017be620u, hle_game_017be620,     "game_017be620_HumanBase_calcPhase2" },
    { 0x01da96d0u, hle_game_01da96d0,     "game_01da96d0_Player_p2EquipCheck" },
    { 0x01da9cc0u, hle_game_01da9cc0,     "game_01da9cc0_Player_p2ModelFlags" },
    { 0x01da95d0u, hle_game_01da95d0,     "game_01da95d0_Player_calcPhase2" },
    { 0x017cf9a0u, hle_game_017cf9a0,     "game_017cf9a0_HumanModelComp_getBonePos" },
    { 0x017d45f0u, hle_game_017d45f0,     "game_017d45f0_HumanModelComp_vfn560" },
    { 0x017eadf0u, hle_game_017eadf0,     "game_017eadf0_HumanModelComp_updateAnimEvt" },
    { 0x01046c90u, hle_game_01046c90,     "game_01046c90_ModelComp_isPlayingAnim" },
    { 0x017bee00u, hle_game_017bee00,     "game_017bee00_HumanBase_getGroundNormal" },
    { 0x017be9c0u, hle_game_017be9c0,     "game_017be9c0_HumanBase_calcPhase3" },
    { 0x01e5a570u, hle_game_01e5a570,     "game_01e5a570_PlayerBase_calcPhase3" },
    { 0x01da9f40u, hle_game_01da9f40,     "game_01da9f40_Player_calcPhase3" },
    { 0x017d25e0u, hle_game_017d25e0,     "game_017d25e0_HumanModelComp_calcPhase3" },
    { 0x01dbd580u, hle_game_01dbd580,     "game_01dbd580_PlayerModelComp_calcPhase3" },
    { 0x017d2520u, hle_game_017d2520,     "game_017d2520_HumanModelComp_calcPhase2" },
    { 0x01045ad0u, hle_game_01045ad0,     "game_01045ad0_ModelComp_setFlag40" },
    { 0x010d6e30u, hle_game_010d6e30,     "game_010d6e30_ChildAttach_calcPhase3" },
    { 0x020806d0u, hle_game_020806d0,     "game_020806d0_FieldObjState_calcP1" },
    { 0x020785b0u, hle_game_020785b0,     "game_020785b0_FieldObjGrid_calcP1" },
};

const GameHotHleEntry *game_hot_hle_t12_sys_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t12_sys_table) / sizeof(g_game_hot_hle_t12_sys_table[0]));
    }
    return g_game_hot_hle_t12_sys_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t12_sys_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t12_sys_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
