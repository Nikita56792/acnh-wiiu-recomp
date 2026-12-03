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
#include "nn_os_hot_hle.h"
#include "wiiu_platform.h"
#include "rt.h"
#include "simd.h"

extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern volatile uint32_t g_gx2_replaying;

// Wave 25: Safe PPC32 rA == 0 host-atomic helpers (ZERO rA != 0 lwarx/stwcx. hazards, ZERO __thread)
// for lock-free spin-first sead::WorkerMgr::run <-> sead::Worker::proc_ wakeup latch.
#ifdef __WIIU__
static inline void t10_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *ptr = v;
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
static inline void t10_host_store_rel32(volatile uint32_t *ptr, uint32_t v) {
    __atomic_store_n(ptr, v, __ATOMIC_RELEASE);
}

static inline uint32_t t10_host_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
    uint32_t exp = expected;
    return __atomic_compare_exchange_n(ptr, &exp, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1u : 0u;
}
#endif

#define T10_WORKER_LATCH_SLOTS 16u

typedef struct __attribute__((aligned(64))) T10WorkerLatch {
    volatile uint32_t worker_va;
    volatile uint32_t state; // 0=IDLE, 1=SPINNING in proc_, 2=CLAIMED by WorkerMgr::run
    uint32_t          _pad[14];
} T10WorkerLatch;

static T10WorkerLatch s_t10_wlatch[T10_WORKER_LATCH_SLOTS];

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
// Atomically hands the next wave directly to a spinning worker (1 -> 2), skipping
// hle_sead_mq_push / g_klock / OSCond completely. Returns 1 on hit, 0 on fallback.
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) {
    if (__builtin_expect(worker_va == 0u, 0)) {
        return 0u;
    }
    for (uint32_t i = 0u; i < T10_WORKER_LATCH_SLOTS; i++) {
        uint32_t va = s_t10_wlatch[i].worker_va;
        if (va == worker_va) {
            if (s_t10_wlatch[i].state != 1u) {
                return 0u;
            }
            return t10_host_cas32(&s_t10_wlatch[i].state, 1u, 2u);
        }
        if (va == 0u) {
            return 0u;
        }
    }
    return 0u;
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

// W27C: Weak hooks overridden strongly by game_hot_hle_t12_sys.c for Phase-2 sz<=1 (grp)
// ClothComponent::calcPhase2 (0x01030fe0 / 0x010317f0) Core-2 fan-out.
__attribute__((weak)) const Cpu *volatile g_t12_amc_grp_p2_cpu = NULL;
__attribute__((weak)) uint32_t t12_amc_try_fanout_p2_cloth(Cpu *c,
                                                           const uint64_t *this_ptrs,
                                                           const uint64_t *targets,
                                                           const uint64_t *ret_lrs,
                                                           uint64_t arg1,
                                                           uint32_t count) {
    (void)c;
    (void)this_ptrs;
    (void)targets;
    (void)ret_lrs;
    (void)arg1;
    (void)count;
    return 0u;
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

#define T10_NOOP_RET_COUNT ((uint32_t)(sizeof(k_t10_noop_ret_pcs) / sizeof(k_t10_noop_ret_pcs[0])))

static inline bool t10_is_noop_ret_pc(uint64_t pc) {
    if (__builtin_expect((pc >> 32) != 0ull, 0)) {
        return false;
    }
    uint32_t pc32 = (uint32_t)pc;
    // Fast-path bounds + hottest ComponentBase/Actor default RET PCs (~90% of all no-ops)
    if (pc32 < 0x010019c0u || pc32 > 0x02650550u || (pc32 & 0xfu) != 0u) {
        return false;
    }
    if (pc32 == 0x010019c0u || pc32 == 0x01026110u || pc32 == 0x01026120u ||
        pc32 == 0x010272c0u || pc32 == 0x010264e0u || pc32 == 0x010264f0u ||
        pc32 == 0x01029ce0u || pc32 == 0x01031c10u || pc32 == 0x010264d0u ||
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
#define T10_CLOTH_FANOUT_MAX 16u

static inline bool t10_is_cloth_p2_pc(uint64_t target) {
    return (target == 0x01030fe0ull || target == 0x010317f0ull);
}

static inline bool t10_resolve_list_cloth_item(const Cpu *c, uint64_t cur_obj,
                                               uint64_t *out_this, uint64_t *out_target) {
    const uint8_t *m = c->mem;
    uint64_t vtbl = m_ld64(m, (uint32_t)cur_obj);
    uint64_t fn   = m_ld64(m, (uint32_t)vtbl);
    if (__builtin_expect(fn != 0x01032490ull, 0)) {
        return false;
    }
    uint64_t comp = m_ld64(m, (uint32_t)cur_obj + 0x08u);
    if (comp == 0ull) {
        return false;
    }
    uint64_t mptr    = m_ld64(m, (uint32_t)cur_obj + 0x10u);
    uint64_t madj    = m_ld64(m, (uint32_t)cur_obj + 0x18u);
    uint64_t is_virt = madj & 1ull;
    if ((is_virt | mptr) == 0ull) {
        return false;
    }
    uint64_t this_ptr = comp + (uint64_t)((int64_t)madj >> 1);
    uint64_t target   = is_virt
        ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)this_ptr) + mptr))
        : mptr;
    if (target == 0x01032100ull) {
        // ComponentBase::calcPhase2 -> comp_vtbl[+0x78]
        uint64_t comp_vtbl = m_ld64(m, (uint32_t)this_ptr);
        target = m_ld64(m, (uint32_t)comp_vtbl + 0x78u);
        if (!t10_is_cloth_p2_pc(target)) {
            return false;
        }
        if (acnh_perf_should_skip_component(c, this_ptr, target, 2u)) {
            return false;
        }
        *out_this   = this_ptr;
        *out_target = target;
        return true;
    }
    if (t10_is_cloth_p2_pc(target)) {
        *out_this   = this_ptr;
        *out_target = target;
        return true;
    }
    return false;
}
#endif

static void ACNH_HOT t10_exec_component_phase(Cpu *c, uint64_t comp_va, uint32_t phase,
                                              uint64_t ret_lr, uint32_t depth) {
    uint8_t *m         = c->mem;
    uint64_t comp_vtbl = m_ld64(m, (uint32_t)comp_va);
    uint64_t target    = m_ld64(m, (uint32_t)comp_vtbl + 0x68u + (phase << 3));

    // Devirtualize ActorMultiComponent::calcPhase0..3 (0x0105af40/afa0/b000/b060)
    if (__builtin_expect(depth < 4u && target >= 0x0105af40ull && target <= 0x0105b060ull &&
                         (target == 0x0105af40ull || target == 0x0105afa0ull ||
                          target == 0x0105b000ull || target == 0x0105b060ull), 0)) {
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
#ifndef GAME_HOT_HLE_STANDALONE
            // W27C: In Phase-2 sz<=1 (grp) runs, fan out >= 2 consecutive ClothComponent::calcPhase2
            // sub-components across Core 1 + idle Core 2 (100% proven thread-safe by ACNH Phase 2).
            if (__builtin_expect(g_t12_amc_grp_p2_cpu == c && sub_phase == 2u, 0)) {
                uint64_t st0 = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)cur_sub) + 0x78u);
                if (t10_is_cloth_p2_pc(st0) && !acnh_perf_should_skip_component(c, cur_sub, st0, 2u)) {
                    uint64_t this_ptrs[T10_CLOTH_FANOUT_MAX];
                    uint64_t targets[T10_CLOTH_FANOUT_MAX];
                    uint64_t ret_lrs[T10_CLOTH_FANOUT_MAX];
                    uint32_t k    = 0u;
                    uint64_t scan = cur_sub;
                    do {
                        uint64_t st = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)scan) + 0x78u);
                        if (!t10_is_cloth_p2_pc(st) || acnh_perf_should_skip_component(c, scan, st, 2u)) {
                            break;
                        }
                        this_ptrs[k] = scan;
                        targets[k]   = st;
                        ret_lrs[k]   = sub_lr;
                        k++;
                        uint64_t nxt = m_ld64(m, (uint32_t)(scan + (uint64_t)sub_off) + 0x08u);
                        scan = nxt - (uint64_t)sub_off;
                    } while (scan != end_sub && k < T10_CLOTH_FANOUT_MAX);
                    if (k >= 2u && t12_amc_try_fanout_p2_cloth(c, this_ptrs, targets, ret_lrs, c->x[1], k) != 0u) {
                        cur_sub = scan;
                        if (cur_sub == end_sub) {
                            break;
                        }
                        continue;
                    }
                }
            }
#endif
            t10_exec_component_phase(c, cur_sub, sub_phase, sub_lr, depth + 1u);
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

    // Zero-dispatch skip of verified no-op RET ComponentBase & Actor PCs
    if (__builtin_expect(t10_is_noop_ret_pc(target), 0)) {
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 18 Stage B2: Safe non-visual component-vtable gating (never skips ModelComponent/StateMachine!)
    if (__builtin_expect(acnh_perf_should_skip_component(c, comp_va, target, phase), 0)) {
        return;
    }
    if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
        uint64_t pt0 = wiiu_time_ns();
        c->x[0] = this_ptr;
        t10_call(c, target, ret_lr);
        acnh_p1_prof_record((uint32_t)target, wiiu_time_ns() - pt0);
        return;
    }
#endif

    c->x[0] = this_ptr;
    t10_call(c, target, ret_lr);
}

ACNH_ALWAYS_INLINE void exec_actor_component_list_native(Cpu *c, uint64_t list_va) {
    uint8_t *m = c->mem;
    uint64_t first_node = m_ld64(m, (uint32_t)list_va + 0x10u);
    uint64_t sentinel   = list_va + 0x08ull;
    if (first_node == sentinel) {
        return;
    }
    int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)list_va + 0x1cu);
    uint64_t end_obj = sentinel - (uint64_t)off;
    uint64_t cur_obj = first_node - (uint64_t)off;
    do {
#ifndef GAME_HOT_HLE_STANDALONE
        // W27C: In Phase-2 sz<=1 (grp) runs, coalesce >= 2 consecutive ClothComponent::calcPhase2
        // (0x01030fe0 / 0x010317f0) list entries and fan out across Core 1 + idle Core 2.
        if (__builtin_expect(g_t12_amc_grp_p2_cpu == c, 0)) {
            uint64_t c_this0 = 0ull, c_tgt0 = 0ull;
            if (t10_resolve_list_cloth_item(c, cur_obj, &c_this0, &c_tgt0)) {
                uint64_t this_ptrs[T10_CLOTH_FANOUT_MAX];
                uint64_t targets[T10_CLOTH_FANOUT_MAX];
                uint64_t ret_lrs[T10_CLOTH_FANOUT_MAX];
                uint32_t k    = 0u;
                uint64_t scan = cur_obj;
                do {
                    uint64_t ct = 0ull, cg = 0ull;
                    if (!t10_resolve_list_cloth_item(c, scan, &ct, &cg)) {
                        break;
                    }
                    this_ptrs[k] = ct;
                    targets[k]   = cg;
                    ret_lrs[k]   = 0x010329b0ull;
                    k++;
                    uint64_t nxt = m_ld64(m, (uint32_t)(scan + (uint64_t)off) + 0x08u);
                    scan = nxt - (uint64_t)off;
                } while (scan != end_obj && k < T10_CLOTH_FANOUT_MAX);
                if (k >= 2u && t12_amc_try_fanout_p2_cloth(c, this_ptrs, targets, ret_lrs, c->x[1], k) != 0u) {
                    cur_obj = scan;
                    if (cur_obj == end_obj) {
                        break;
                    }
                    continue;
                }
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
                        t10_exec_component_phase(c, this_ptr, comp_phase, 0x010329b0ull, 0u);
                    } else if (__builtin_expect(!t10_is_noop_ret_pc(target), 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
                        if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
                            uint64_t pt0 = wiiu_time_ns();
                            c->x[0] = this_ptr;
                            t10_call(c, target, 0x010329b0ull);
                            acnh_p1_prof_record((uint32_t)target, wiiu_time_ns() - pt0);
                        } else
#endif
                        {
                            c->x[0] = this_ptr;
                            t10_call(c, target, 0x010329b0ull);
                        }
                    }
                }
            }
        } else if (__builtin_expect(!t10_is_noop_ret_pc(fn), 1)) {
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(g_acnh_p1_prof_cpu == c, 0)) {
                uint64_t pt0 = wiiu_time_ns();
                c->x[0] = cur_obj;
                t10_call(c, fn, 0x010329b0ull);
                acnh_p1_prof_record((uint32_t)fn, wiiu_time_ns() - pt0);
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

ACNH_HOT void hle_game_01032970(Cpu *c) {
    exec_actor_component_list_native(c, c->x[0]);
}

// ============================================================================
// 2. 0x01028cb0: Actor::executePhase (58 insns, 18.7% incl)
//    Checks weak perf-skip hook first, dispatches ActorComponentList::exec natively,
//    handles phase-1 post-callback (0x01028da0) and atomic actor flag transitions.
// ============================================================================

ACNH_HOT void hle_game_01028cb0(Cpu *c) {
    uint64_t actor = c->x[0];
    uint32_t phase = (uint32_t)c->x[1];

    if (__builtin_expect(acnh_perf_should_skip_actor_phase(c->mem, actor, phase), 0)) {
        return;
    }

    uint8_t *m = c->mem;
    uint32_t flags_va = (uint32_t)actor + 0x248u;
    uint32_t flags    = m_ld32(m, flags_va);

    if (__builtin_expect((flags & 0x2u) == 0u, 1)) {
        uint64_t base = actor + 0xc0ull;
        uint64_t list = (phase < 4u) ? (base + ((uint64_t)(int64_t)(int32_t)phase << 5)) : base;
        exec_actor_component_list_native(c, list);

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
// Wave 23: Fast low-contention batch claim for FixedSizeJQ::run & hoisted Worker::proc_ drain.
//   1. Lock-free empty pre-check skips jq+0x1c spinlock entirely once cur_idx >= total.
//   2. Worker-biased adaptive batching (when worker != 0u):
//        - Main (core_id == 0) while workers participate ([jq+0x68]|[jq+0x6c] != 0): claims 1
//          job at a time so Core 1 never strands a multi-job tail and workers immediately pull work.
//        - Workers (core_id != 0) on Core 0 & Core 2: claim >= 4 jobs while rem > 32 (capped at
//          rem/2 when main participates), 2 jobs while 8 < rem <= 32, and 1 job while rem <= 8 ->
//          cuts spinlock contention 3-4x even when game sets granularity/max_jobs == 1!
//   3. Zero-CAS release store via t10_spinlock_release (stl32 -> lwsync; stwbrx).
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

    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 3u);
    }
    uint32_t lock_va = jq + 0x1cu;
    t10_spinlock_acquire(c, lock_va);
    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 4u);
    }
    uint32_t total     = m_ld32(m, jq + 0xc0u);
    uint32_t start_idx = m_ld32(m, jq + 0xc4u);
    uint32_t rem       = (total > start_idx) ? (total - start_idx) : 0u;

    uint32_t eff_max = max_jobs;
    if (core_id == 0u) {
        if ((m_ld32(m, jq + 0x68u) | m_ld32(m, jq + 0x6cu)) != 0u) {
            eff_max = 1u;
        }
    } else if (worker != 0u) {
        // Wave 25: Core 0 shares CPU with AcnhGx2Owner (prio 10, 4.5-5.2 ms GX2 replay).
        // Force batch = 1 on Core 0 so Core 0 never strands a 2-4 job batch across a GX2
        // preemption; Core 2 (raw_core != 0u) keeps full 4/2/1 adaptive batching.
        uint32_t raw_core = (uint32_t)wiiu_current_core();
        if (raw_core == 0u || rem <= 8u) {
            eff_max = 1u;
        } else if (rem <= 32u) {
            eff_max = 2u;
        } else {
            uint32_t target = (eff_max < 4u) ? 4u : eff_max;
            uint32_t half   = rem >> 1;
            if (target > half) {
                target = half;
            }
            eff_max = (target != 0u) ? target : 1u;
        }
    }

    uint32_t ran_count = (rem > eff_max) ? eff_max : rem;
    uint32_t next      = ran_count + start_idx;
    m_st32(m, jq + 0xc4u, next);
    t10_spinlock_release(c, lock_va);

    *out_start = start_idx;
    *out_end   = (ran_count != 0u) ? (next - 1u) : 0xffffffffu;
    *out_ran   = ran_count;
    return (next >= total) ? 1u : 0u;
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

    // Per-core ring counter increment modulo 9 (exact magic multiply 0x38e38e39 >> 33)
    int64_t  cid64   = (int64_t)(int32_t)core_id;
    uint32_t cnt_cap = m_ld32(m, jq + 0x90u);
    uint32_t cnt_arr = m_ldp32(m, jq + 0x98u);
    int64_t  cnt_off = (cnt_cap > (uint32_t)cid64) ? (cid64 << 2) : 0LL;
    uint32_t cnt_va  = (uint32_t)((int64_t)cnt_arr + cnt_off);
    uint32_t cv      = m_ld32(m, cnt_va) + 1u;
    uint32_t q9      = (uint32_t)(((uint64_t)cv * 0x38e38e39ull) >> 33);
    cv -= q9 + (q9 << 3);
    m_st32(m, cnt_va, cv);

    if (worker != 0u) {
        m_st32(m, worker + 0x108u, 5u);
    }

    if ((int32_t)start_idx <= (int32_t)end_idx) {
        int64_t  i       = (int64_t)(int32_t)start_idx;
        int64_t  end     = (int64_t)(int32_t)end_idx;
        uint32_t job_cap = m_ld32(m, jq + 0xb0u);
        uint32_t job_arr = m_ldp32(m, jq + 0xb8u);
        do {
            int64_t  job_off = (job_cap > (uint32_t)i) ? (i << 3) : 0LL;
            uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
            uint64_t vtbl    = m_ld64(m, (uint32_t)job);
            uint64_t fn      = m_ld64(m, (uint32_t)vtbl + 0x10u);
            if (__builtin_expect(fn != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                c->x[0] = job;
                t10_call(c, fn, 0x029b672cull);
            }
            i++;
        } while (i <= end);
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
            // Wave 25: Core-aware time-bounded read-only spin (zero lwarx, zero WAIT_ARBITER)
            // before sleeping on OS LightEvent. Core 1 spins up to 200 us, Core 2 up to 100 us,
            // Core 0 up to 20 us (exiting immediately if AcnhGx2Owner is replaying).
            uint32_t raw_core = (core_idx == 0u) ? 1u : (uint32_t)wiiu_current_core();
            if (!(raw_core == 0u && g_gx2_replaying != 0u)) {
                uint64_t spin_ns = (raw_core == 1u) ? 200000ull :
                                   (raw_core == 2u) ? 100000ull : 20000ull;
                uint64_t t0 = wiiu_time_ns();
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
                    if (chunk >= 256u ||
                        (raw_core == 0u && g_gx2_replaying != 0u) ||
                        (wiiu_time_ns() - t0) >= spin_ns) {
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
restart_proc:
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
                uint32_t is_done;
                do {
                    uint32_t start_idx = 0u, end_idx = 0xffffffffu, ran_count = 0u;
                    is_done = t10_jq_claim_batch_wiiu(c, jq32, batch, core_id, worker,
                                                      &start_idx, &end_idx, &ran_count);
                    uint32_t cv = m_ld32(m, cnt_va) + 1u;
                    uint32_t q9 = (uint32_t)(((uint64_t)cv * 0x38e38e39ull) >> 33);
                    cv -= q9 + (q9 << 3);
                    m_st32(m, cnt_va, cv);

                    m_st32(m, worker + 0x108u, 5u);
                    if ((int32_t)start_idx <= (int32_t)end_idx) {
                        int64_t  i       = (int64_t)(int32_t)start_idx;
                        int64_t  end     = (int64_t)(int32_t)end_idx;
                        uint32_t job_cap = m_ld32(m, jq32 + 0xb0u);
                        uint32_t job_arr = m_ldp32(m, jq32 + 0xb8u);
                        do {
                            int64_t  job_off = (job_cap > (uint32_t)i) ? (i << 3) : 0LL;
                            uint64_t job     = m_ld64(m, (uint32_t)((int64_t)job_arr + job_off));
                            uint64_t jvtbl   = m_ld64(m, (uint32_t)job);
                            uint64_t jfn     = m_ld64(m, (uint32_t)jvtbl + 0x10u);
                            if (__builtin_expect(jfn != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                                c->x[0] = job;
                                t10_call(c, jfn, 0x029b672cull);
                            }
                            i++;
                        } while (i <= end);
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
    sead_event_signal_native(c, (uint64_t)worker + 0x158ull, 0x029b77d4ull);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 25: Lock-free spin-first wakeup latch for background sead::Worker threads.
    // After signaling completion (w+0x158), spin briefly (read-only lwz, zero lwarx)
    // checking if WorkerMgr::run hands us the next consecutive wave directly (state 1 -> 2)
    // before falling back to sead::Thread::run_ -> hle_sead_mq_pop (g_klock + OSCond).
    // Immediately exits spin if any message (including quit) arrives in w+0x30 MQ (cnt at +0x5c).
    if (core_init != 0) {
        uint32_t wvt = m_ldp32(m, worker);
        if (wvt != 0u &&
            m_ld64(m, wvt + 0x88u) == 0x029b7330ull &&
            m_ld64(m, wvt + 0x98u) == 0x029b7460ull &&
            m_ld32(m, worker + 0x5cu) == 0u) {
            T10WorkerLatch *slot = t10_worker_latch_get(worker);
            if (slot != NULL && t10_host_cas32(&slot->state, 0u, 1u) != 0u) {
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                uint32_t raw_core  = (uint32_t)wiiu_current_core();
                uint64_t spin_ns   = (raw_core == 0u) ? 30000ull : 250000ull; // 30 us Core 0, 250 us Core 2
                uint64_t t_spin0   = (raw_core == 0u && g_gx2_replaying != 0u) ? 0ull : wiiu_time_ns();
                uint32_t woke      = 0u;
                if (t_spin0 != 0ull) {
                    for (uint32_t chunk = 0u; chunk < 512u; chunk++) {
                        for (uint32_t sp = 0u; sp < 512u; sp++) {
                            if (__builtin_expect(slot->state == 2u, 0)) {
                                woke = 1u;
                                break;
                            }
                            if (__builtin_expect(m_ld32(m, worker + 0x5cu) != 0u, 0)) {
                                chunk = 512u;
                                break;
                            }
                            __asm__ __volatile__("" ::: "memory");
                        }
                        if (woke != 0u || chunk >= 512u) {
                            break;
                        }
                        if ((raw_core == 0u && g_gx2_replaying != 0u) ||
                            (wiiu_time_ns() - t_spin0) >= spin_ns) {
                            break;
                        }
                    }
                }
                if (woke != 0u || t10_host_cas32(&slot->state, 1u, 0u) == 0u) {
                    __atomic_thread_fence(__ATOMIC_ACQUIRE);
                    t10_host_store_rel32(&slot->state, 0u);
                    goto restart_proc;
                }
            }
        }
    }
#endif
}

// ============================================================================
// 5. 0x0297a220: sead::MethodTreeNode::callRec (22 insns, 25.7% incl)
// 6. 0x0297a1d0: sead::MethodTreeNode::call (17 insns)
//    Native PPC recursion, direct hle_sead_cs_lock/unlock, skips 0x010019c0 no-ops.
// ============================================================================

static void ACNH_HOT method_tree_call_rec_native(Cpu *c, uint64_t node) {
    uint8_t *m = c->mem;
    if ((m_ld8(m, (uint32_t)node + 0x84u) & 1u) == 0u) {
        uint64_t dlg_va = node + 0x58ull;
        uint64_t vtbl   = m_ld64(m, (uint32_t)dlg_va);
        uint64_t fn     = m_ld64(m, (uint32_t)vtbl);
        if (__builtin_expect(fn != ACNH_EMPTY_VIRTUAL_PC, 1)) {
            c->x[0] = dlg_va;
            t10_call(c, fn, 0x0297a248ull);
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
        c->x[0] = self;
        c->x[1] = render_info;
        t10_call(c, fn_pre, 0x02a26160ull);
    }

    int64_t count = (int64_t)(int32_t)m_ld32(m, (uint32_t)step_buf + 0x08u);
    if ((uint32_t)count != 0u) {
        uint64_t ptr   = m_ld64(m, (uint32_t)step_buf + 0x10u);
        uint64_t bytes = (uint64_t)count << 3;
        do {
            uint64_t draw_method = m_ld64(m, (uint32_t)ptr);

            uint64_t fn_pre_m = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)self) + 0x58u);
            if (__builtin_expect(fn_pre_m != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                c->x[0] = self;
                c->x[1] = render_info;
                c->x[2] = draw_method;
                t10_call(c, fn_pre_m, 0x02a2618cull);
            }

            if ((m_ld8(m, (uint32_t)draw_method + 0x38u) & 1u) != 0u) {
                uint64_t dlg_va = draw_method + 0x3cull;
                uint64_t vtbl   = m_ld64(m, (uint32_t)dlg_va);
                uint64_t fn_dlg = m_ld64(m, (uint32_t)vtbl);
                if (__builtin_expect(fn_dlg != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                    c->x[0] = dlg_va;
                    c->x[1] = render_info;
                    t10_call(c, fn_dlg, 0x02a261a8ull);
                }
            }

            uint64_t fn_post_m = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)self) + 0x60u);
            if (__builtin_expect(fn_post_m != ACNH_EMPTY_VIRTUAL_PC, 1)) {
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
    if (__builtin_expect(fn_post != ACNH_EMPTY_VIRTUAL_PC, 1)) {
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
            if (__builtin_expect(fn_enter != ACNH_EMPTY_VIRTUAL_PC, 1)) {
                c->x[0] = obj;
                t10_call(c, fn_enter, 0x02f069c8ull);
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
        if (__builtin_expect(fn_exec != ACNH_EMPTY_VIRTUAL_PC, 1)) {
            c->x[0] = obj;
            t10_call(c, fn_exec, 0x02f06954ull);
        }
        if (m_ld8(m, sm + 0x21u) != 0u) {
            return;
        }
    }

    m_st32(m, sm + 0x0cu, m_ld32(m, sm + 0x0cu) + 1u);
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
