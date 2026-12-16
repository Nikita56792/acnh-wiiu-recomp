// Native C HLE implementations of Tier-40 (Wave H Eng 4):
//   - Section A: Bone Matrix NEON Transpose + nvnBufferMap Strike (8 PCs)
//   - Section B: Layer3D Draw Monsters + PostFX/Bloom + WorldField Draw Leaves (14 PCs)
//   - Section C: Stage-0 (0x02b4f1a0 / 0x02b4e5c0 / 0x02a2a7f0) COLD Callees (7 PCs)
//   - Section D: Job #2 (0x02af3540) Top COLD Callees (23 PCs; 0x02a25050 in t42_main_outside.c)
//
// Total: 74 newly registered guest PCs (52 Wave H + 22 Wave I; 0 duplicates across runtime/hle/*.c).
//
// Real Wii U (Espresso PPC32-BE) safety contracts:
//   - All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian safe).
//   - Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on PPC32.
//   - FP contraction is disabled (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf()
//     is used ONLY where ARM64 guest emits fused fmla/fmadd for 0-ULP parity.
//   - All guest 32-bit atomics delegate to out-of-line ldx32/stx32 -> ZERO lwarx/stwcx.
//   - ZERO 64-bit atomics, ZERO __thread/TLS, ZERO eieio/dcbi, ZERO __int128.
//   - ZERO undefined weak relocations (every cross-TU weak import has a weak fallback body).
//   - All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
extern uint32_t rt_current_core(const Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, integer, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE void t40_ld_f4(const uint8_t *m, uint32_t a, float out[4]) {
    out[0] = m_ldf32(m, a + 0x0u);
    out[1] = m_ldf32(m, a + 0x4u);
    out[2] = m_ldf32(m, a + 0x8u);
    out[3] = m_ldf32(m, a + 0xcu);
}

ACNH_ALWAYS_INLINE void t40_st_f4(uint8_t *m, uint32_t a, const float v[4]) {
    m_stf32(m, a + 0x0u, v[0]);
    m_stf32(m, a + 0x4u, v[1]);
    m_stf32(m, a + 0x8u, v[2]);
    m_stf32(m, a + 0xcu, v[3]);
}

ACNH_ALWAYS_INLINE uint32_t t40_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t40_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t40_fneg_s(float x) {
    return t40_u32_to_f32(t40_f32_to_u32(x) ^ 0x80000000u);
}

// Exact ARM64 `fcvtzs w, s` (NaN -> 0, saturate to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t t40_fcvtzs_f32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

// Exact ARM64 `fcvtzu w, s` (NaN or < 0 -> 0, >= 2^32 -> UINT32_MAX).
ACNH_ALWAYS_INLINE uint32_t t40_fcvtzu_f32(float x) {
    if (x != x || x < 0.0f) return 0u;
    if (x >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)x;
}

// Exact ARM64 `sdiv w, w, w` (div-by-0 -> 0, INT32_MIN / -1 -> INT32_MIN).
ACNH_ALWAYS_INLINE int32_t t40_sdiv32(int32_t a, int32_t b) {
    if (b == 0) return 0;
    if (a == INT32_MIN && b == -1) return INT32_MIN;
    return a / b;
}

// Portable 64x64->hi64 signed multiply (exact ARM64 `smulh`, zero __int128 for PPC32).
ACNH_ALWAYS_INLINE int64_t t40_smulh(int64_t a, int64_t b) {
    uint64_t ua   = (uint64_t)a;
    uint64_t ub   = (uint64_t)b;
    uint64_t a_lo = ua & 0xffffffffull;
    uint64_t a_hi = ua >> 32;
    uint64_t b_lo = ub & 0xffffffffull;
    uint64_t b_hi = ub >> 32;
    uint64_t p0   = a_lo * b_lo;
    uint64_t p1   = a_lo * b_hi;
    uint64_t p2   = a_hi * b_lo;
    uint64_t p3   = a_hi * b_hi;
    uint64_t mid  = (p0 >> 32) + (p1 & 0xffffffffull) + (p2 & 0xffffffffull);
    uint64_t uhi  = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    if (a < 0) uhi -= ub;
    if (b < 0) uhi -= ua;
    return (int64_t)uhi;
}

ACNH_ALWAYS_INLINE void t40_v_set_u32_zero_hi(Cpu *c, unsigned reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t40_v_set_f32_zero_hi(Cpu *c, unsigned reg, float val) {
    t40_v_set_u32_zero_hi(c, reg, t40_f32_to_u32(val));
}

ACNH_ALWAYS_INLINE float t40_v_get_f32(const Cpu *c, unsigned reg) {
    return t40_u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void t40_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t40_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// Exact AArch64 `fsqrt s_out, x; fcmp s_out, s_out; b.vs call_0320e570(x)`
ACNH_ALWAYS_INLINE float t40_sqrtf_exact(Cpu *c, float x, uint64_t fallback_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(r != r, 0)) {
        t40_v_set_f32_zero_hi(c, 0u, x);
        t40_call(c, 0x0320e570ull, fallback_lr);
        return t40_v_get_f32(c, 0u);
    }
    return r;
}

// Out-of-line 32-bit guest atomics via cpu_atomics.c (ZERO lwarx/stwcx. emitted in this TU!)
ACNH_ALWAYS_INLINE uint32_t t40_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t add) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + add);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + add)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_atomic_fetch_or32(Cpu *c, uint32_t a, uint32_t mask) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old | mask);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old | mask)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t40_atomic_and_or32(Cpu *c, uint32_t a, uint32_t and_m, uint32_t or_m) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, (old & and_m) | or_m);
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)((old & and_m) | or_m)) != 0u);
#endif
}

ACNH_ALWAYS_INLINE void t40_atomic_store_zero32(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, a, 0u);
#else
    do {
        (void)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, 0ull) != 0u);
#endif
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t40_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

// Inline sead core-number lookup (matches t15/t36; zero PLT/dispatch hops on Wii U).
ACNH_ALWAYS_INLINE int32_t t40_get_sead_core_id(Cpu *c, uint64_t tls_lr, uint64_t core_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ld32(m, m_ldp32(m, 0x042d2198u));
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t40_call(c, 0x0320e5c0ull, tls_lr);
    if (c->x[0] != 0ull) {
        return (int32_t)((uint32_t)c->x[0] - 1u);
    }
    t40_call(c, 0x0320e5e0ull, core_lr);
    return (int32_t)(uint32_t)c->x[0];
#else
    (void)tls_lr;
    (void)core_lr;
    uint32_t tp      = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
    if (__builtin_expect(tls_val != 0ull, 1)) {
        return (int32_t)((uint32_t)tls_val - 1u);
    }
    return (int32_t)rt_current_core(c);
#endif
}

ACNH_ALWAYS_INLINE uint64_t t40_get_system_tick(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t40_call(c, 0x0320e420ull, ret_lr);
    return c->x[0];
#else
    (void)c;
    (void)ret_lr;
    return rt_ticks();
#endif
}

#ifdef __WIIU__
// Espresso PPC750CL Paired-Singles (0-ULP IEEE-754 single-precision, GQR0 = 0 unscaled f32)
// with batched LE/BE integer staging to eliminate per-element GPR<->stack<->FPR stalls.
typedef union __attribute__((aligned(8))) {
    float    f[4];
    uint32_t u[4];
} T40PsVec4;

ACNH_ALWAYS_INLINE void t40_ps_stage_in4(const uint8_t *m, uint32_t va, T40PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

ACNH_ALWAYS_INLINE void t40_ps_stage_out4(uint8_t *m, uint32_t va, const T40PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}

// ModelObj::CalculateView bone affine mul:
//   dst[0..2] = src[0..2] * m[0..2]
//   dst[3]    = m[3] + src[3] * m[0..2]
// (10 volatile FPRs, zero spills)
static inline void t40_ps_mul_bone_view(T40PsVec4 dst[4], const T40PsVec4 src[4], const T40PsVec4 m[4]) {
    double m00, m01, m10, m11, m20, m21, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l     %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l     %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l     %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l     %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l     %[m21], 40(%[m]),   0, 0\n\t"
        // Row 0
        "psq_l     %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l     %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l     %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[dst]), 0, 0\n\t"
        // Row 3: m[3] + src[3] * m[0..2]
        "psq_l     %[s01], 48(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 56(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "psq_l     %[s01], 48(%[m]),   0, 0\n\t"
        "psq_l     %[s23], 56(%[m]),   0, 0\n\t"
        "ps_add    %[t0],  %[s01], %[t0]\n\t"
        "ps_add    %[t1],  %[s23], %[t1]\n\t"
        "psq_st    %[t0],  48(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  56(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [s01] "=&f"(s01), [s23] "=&f"(s23),
          [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(T40PsVec4 (*)[4])dst)
        : [m] "b"(m), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T40PsVec4 (*)[4])m), "m"(*(const T40PsVec4 (*)[4])src));
}

// dst[0..2] = src[0..2] * m[0..3] (12 volatile FPRs, zero spills)
static inline void t40_ps_mul_3x4_m4(T40PsVec4 dst[3], const T40PsVec4 src[3], const T40PsVec4 m[4]) {
    double m00, m01, m10, m11, m20, m21, m30, m31, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l     %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l     %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l     %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l     %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l     %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l     %[m30], 48(%[m]),   0, 0\n\t"
        "psq_l     %[m31], 56(%[m]),   0, 0\n\t"
        // Row 0
        "psq_l     %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l     %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l     %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [m30] "=&f"(m30), [m31] "=&f"(m31),
          [s01] "=&f"(s01), [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(T40PsVec4 (*)[3])dst)
        : [m] "b"(m), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T40PsVec4 (*)[4])m), "m"(*(const T40PsVec4 (*)[3])src));
}

// dst[r][k] = ((k==3)?src[r][3]:0) + fmaf(m[2][k], src[r][2], fmaf(m[1][k], src[r][1], m[0][k]*src[r][0]))
// for r = 0..3 (12 volatile FPRs, zero spills)
static inline void t40_ps_mul_4x4_m3_addw(T40PsVec4 dst[4], const T40PsVec4 src[4], const T40PsVec4 m[3]) {
    static const T40PsVec4 k_zero = { .f = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const T40PsVec4 *zp = &k_zero;
    double m00, m01, m10, m11, m20, m21, z, s01, s23, t0, t1, w;
    __asm__ volatile(
        "psq_l      %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l      %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l      %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l      %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l      %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l      %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l      %[z],    0(%[zp]),  0, 0\n\t"
        // Row 0
        "psq_l      %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l      %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l      %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l      %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  40(%[dst]), 0, 0\n\t"
        // Row 3
        "psq_l      %[s01], 48(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 56(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  48(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  56(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [z]   "=&f"(z),   [s01] "=&f"(s01),
          [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),  [w]   "=&f"(w),
          "=m"(*(T40PsVec4 (*)[4])dst)
        : [m] "b"(m), [zp] "b"(zp), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T40PsVec4 (*)[3])m), "m"(*zp), "m"(*(const T40PsVec4 (*)[4])src));
}

// dst = p + (v * s)  (separate mul + add, 0-ULP exact to ARM64 fmul.4s + fadd.4s)
static inline void t40_ps_add_muls(T40PsVec4 *dst, const T40PsVec4 *p, const T40PsVec4 *v, float s) {
    double vp0, vp1, vv0, vv1, vt0, vt1;
    __asm__ volatile(
        "psq_l    %[vp0], 0(%[p]), 0, 0\n\t"
        "psq_l    %[vp1], 8(%[p]), 0, 0\n\t"
        "psq_l    %[vv0], 0(%[v]), 0, 0\n\t"
        "psq_l    %[vv1], 8(%[v]), 0, 0\n\t"
        "ps_muls0 %[vt0], %[vv0], %[s]\n\t"
        "ps_muls0 %[vt1], %[vv1], %[s]\n\t"
        "ps_add   %[vt0], %[vp0], %[vt0]\n\t"
        "ps_add   %[vt1], %[vp1], %[vt1]\n\t"
        "psq_st   %[vt0], 0(%[d]), 0, 0\n\t"
        "psq_st   %[vt1], 8(%[d]), 0, 0"
        : [vp0] "=&f"(vp0), [vp1] "=&f"(vp1), [vv0] "=&f"(vv0), [vv1] "=&f"(vv1),
          [vt0] "=&f"(vt0), [vt1] "=&f"(vt1), "=m"(*dst)
        : [p] "b"(p), [v] "b"(v), [d] "b"(dst), [s] "f"(s), "m"(*p), "m"(*v));
}

// dst = v * s
static inline void t40_ps_muls(T40PsVec4 *dst, const T40PsVec4 *v, float s) {
    double vv0, vv1, vt0, vt1;
    __asm__ volatile(
        "psq_l    %[vv0], 0(%[v]), 0, 0\n\t"
        "psq_l    %[vv1], 8(%[v]), 0, 0\n\t"
        "ps_muls0 %[vt0], %[vv0], %[s]\n\t"
        "ps_muls0 %[vt1], %[vv1], %[s]\n\t"
        "psq_st   %[vt0], 0(%[d]), 0, 0\n\t"
        "psq_st   %[vt1], 8(%[d]), 0, 0"
        : [vv0] "=&f"(vv0), [vv1] "=&f"(vv1), [vt0] "=&f"(vt0), [vt1] "=&f"(vt1),
          "=m"(*dst)
        : [v] "b"(v), [d] "b"(dst), [s] "f"(s), "m"(*v));
}

// Local gravity 3x3 matvec + dt integration:
//   dst[k] = vcur[k] + (fmaf(col[2][k], g[2], fmaf(col[1][k], g[1], col[0][k]*g[0])) * g[3])
// (12 volatile FPRs, zero spills; separate final mul+add for 0-ULP match to ARM64)
static inline void t40_ps_local_grav(T40PsVec4 *dst, const T40PsVec4 *vcur,
                                     const T40PsVec4 col[3], const T40PsVec4 *g) {
    double c00, c01, c10, c11, c20, c21, v0, v1, g01, g23, t0, t1;
    __asm__ volatile(
        "psq_l     %[c00],  0(%[col]), 0, 0\n\t"
        "psq_l     %[c01],  8(%[col]), 0, 0\n\t"
        "psq_l     %[c10], 16(%[col]), 0, 0\n\t"
        "psq_l     %[c11], 24(%[col]), 0, 0\n\t"
        "psq_l     %[c20], 32(%[col]), 0, 0\n\t"
        "psq_l     %[c21], 40(%[col]), 0, 0\n\t"
        "psq_l     %[v0],   0(%[vc]),  0, 0\n\t"
        "psq_l     %[v1],   8(%[vc]),  0, 0\n\t"
        "psq_l     %[g01],  0(%[g]),   0, 0\n\t"
        "psq_l     %[g23],  8(%[g]),   0, 0\n\t"
        "ps_muls0  %[t0],  %[c00], %[g01]\n\t"
        "ps_muls0  %[t1],  %[c01], %[g01]\n\t"
        "ps_madds1 %[t0],  %[c10], %[g01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[c11], %[g01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[c20], %[g23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[c21], %[g23], %[t1]\n\t"
        "ps_muls1  %[t0],  %[t0],  %[g23]\n\t"
        "ps_muls1  %[t1],  %[t1],  %[g23]\n\t"
        "ps_add    %[t0],  %[v0],  %[t0]\n\t"
        "ps_add    %[t1],  %[v1],  %[t1]\n\t"
        "psq_st    %[t0],   0(%[d]),   0, 0\n\t"
        "psq_st    %[t1],   8(%[d]),   0, 0"
        : [c00] "=&f"(c00), [c01] "=&f"(c01), [c10] "=&f"(c10), [c11] "=&f"(c11),
          [c20] "=&f"(c20), [c21] "=&f"(c21), [v0]  "=&f"(v0),  [v1]  "=&f"(v1),
          [g01] "=&f"(g01), [g23] "=&f"(g23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*dst)
        : [col] "b"(col), [vc] "b"(vcur), [g] "b"(g), [d] "b"(dst),
          "m"(*(const T40PsVec4 (*)[3])col), "m"(*vcur), "m"(*g));
}
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T40_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

// Wave I/N/O/Q16 Eng 3/4/5: weak fallbacks for perf cuts & CPU governor (overridden by acnh_perf_hooks.c)
__attribute__((weak)) bool     acnh_perf_is_refl_cut(void) { return false; }
__attribute__((weak)) bool     acnh_perf_depth_shadow_clean_off_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_shadow_frame_skipped_this_frame(void) { return false; }
__attribute__((weak)) bool     acnh_perf_should_skip_zprepass(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool     acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
// Wave W.1 Eng W1.5: weak fallback for UI map tile-batch sequence exported by t51_wave_m_nonamc_other.c
__attribute__((weak)) volatile uint32_t g_t51_ui_map_tile_seq = 0u;

#ifndef __WIIU__
__attribute__((weak)) size_t g_guest_arena_size = 0;
#endif

static inline bool t40_va_ok(uint64_t va, uint64_t len) {
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    return va >= (uint64_t)GUEST_LO && len <= hi && va <= hi - len;
}

// Wave R2 Eng 7: Lockstep predicate matching hle_game_02aa1200 (t53_wave_q4.c) and
// hle_tbl2_unified (t12_mdl.c): true ONLY when Clean DepthShadow OFF is active for
// main view 0 AND its directional DepthShadow entry is single-cascade non-cube
// ([ds+0x3c8] != 1 && w9 == 1). Never touches shadows when clean-off is false!
ACNH_ALWAYS_INLINE bool t40_depth_shadow_view_clean_off(const uint8_t *m, uint32_t shad, uint32_t vid) {
    if (vid != 0u || !acnh_perf_depth_shadow_clean_off_active()) return false;
    uint32_t cap478 = m_ld32(m, shad + 0x478u);
    uint32_t arr480 = m_ldp32(m, shad + 0x480u);
    if (arr480 == 0u) return false;
    uint32_t ds = (cap478 > vid) ? (arr480 + vid * 0x1010u) : arr480;
    if (m_ld32(m, ds + 0x3c8u) == 1u) return false;
    int32_t c_num = (int32_t)m_ld32(m, ds + 0x238u);
    int32_t c_cap = (int32_t)m_ld32(m, ds + 0x370u);
    int32_t w9    = (c_num > 1) ? c_num : 1;
    if (w9 >= c_cap) w9 = c_cap;
    return (w9 == 1);
}

// EventFlowMgr singleton cutscene check (*GOT[0x042d3d98] + 0x1da0 != 0 while cutscene/EventFlow active).
static inline bool t40_in_event_cutscene(const uint8_t *m) {
    if (!t40_va_ok(0x042d3d98ull, 8ull)) return false;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t40_va_ok(efm_slot, 8ull)) return false;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t40_va_ok(efm, 0x1da8ull)) return false;
    return m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull;
}

// Reads live main LookAtCamera focus target `at` (*GOT[0x042e8158]->larr[0]->+0x78->+0x44..0x4c),
// optional view matrix rows r0 (+0x08..0x14) & r2 (+0x28..0x34) with WorldCurve z_off unshift,
// and ACNH's authoritative 3D-pausable gameplay world EffectMgr group mask (*GOT[0x042e7db8]->+0x3ec..0x3f3).
typedef struct T40VfxGroupCtx {
    bool     can_decimate;
    bool     cam_cut;
    bool     has_view;
    uint32_t gov;
    uint32_t frame;
    float    ax, ay, az;
    float    r0[4];
    float    r2[4];
    uint64_t world_mask;
} T40VfxGroupCtx;

static inline bool t40_read_cam_at_and_world_mask(const uint8_t *m,
                                                  float *out_ax, float *out_ay, float *out_az,
                                                  uint64_t *out_world_mask,
                                                  float out_r0[4], float out_r2[4],
                                                  bool *out_has_view) {
    if (!t40_va_ok(0x042e8158ull, 8ull) || !t40_va_ok(0x042e7db8ull, 8ull)) return false;
    uint64_t r_slot = m_ld64(m, 0x042e8158u);
    if (!t40_va_ok(r_slot, 8ull)) return false;
    uint64_t renderer = m_ld64(m, (uint32_t)r_slot);
    if (!t40_va_ok(renderer, 0x30ull)) return false;
    uint32_t lcnt = m_ld32(m, (uint32_t)renderer + 0x20u);
    uint64_t larr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (lcnt == 0u || !t40_va_ok(larr, 8ull)) return false;
    uint64_t layer0 = m_ld64(m, (uint32_t)larr);
    if (!t40_va_ok(layer0, 0x80ull)) return false;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t40_va_ok(cam, 0x50ull)) return false;
    uint32_t cam32 = (uint32_t)cam;
    float ax = m_ldf32(m, cam32 + 0x44u);
    float ay = m_ldf32(m, cam32 + 0x48u);
    float az = m_ldf32(m, cam32 + 0x4cu);

    float r0[4], r2[4];
    for (uint32_t k = 0u; k < 4u; k++) {
        r0[k] = m_ldf32(m, cam32 + 0x08u + (k << 2));
        r2[k] = m_ldf32(m, cam32 + 0x28u + (k << 2));
    }

    // WorldCurve z_off unshift when outdoor curved world is active ([WorldCurve+0x3c] != 0)
    if (t40_va_ok(0x042d0780ull, 8ull)) {
        uint64_t ms = m_ld64(m, 0x042d0780u);
        if (t40_va_ok(ms, 8ull)) {
            uint64_t mgr = m_ld64(m, (uint32_t)ms);
            if (t40_va_ok(mgr, 0x80ull)) {
                uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                if (t40_va_ok(wc, 0x40ull) && m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                    float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                    if (isfinite(z_off)) {
                        az    -= z_off;
                        r0[3] += r0[2] * z_off;
                        r2[3] += r2[2] * z_off;
                    }
                }
            }
        }
    }
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az)) return false;

    uint64_t e_slot = m_ld64(m, 0x042e7db8u);
    if (!t40_va_ok(e_slot, 8ull)) return false;
    uint64_t eff_mgr = m_ld64(m, (uint32_t)e_slot);
    if (!t40_va_ok(eff_mgr, 0x3f4ull)) return false;
    uint64_t wmask = (uint64_t)m_ld32(m, (uint32_t)eff_mgr + 0x3ecu) |
                     ((uint64_t)m_ld32(m, (uint32_t)eff_mgr + 0x3f0u) << 32);
    if (wmask == 0ull) return false;

    bool has_view = isfinite(r0[0]) && isfinite(r0[1]) && isfinite(r0[2]) && isfinite(r0[3]) &&
                    isfinite(r2[0]) && isfinite(r2[1]) && isfinite(r2[2]) && isfinite(r2[3]);
    if (has_view) {
        float n0 = (r0[0] * r0[0]) + (r0[1] * r0[1]) + (r0[2] * r0[2]);
        float n2 = (r2[0] * r2[0]) + (r2[1] * r2[1]) + (r2[2] * r2[2]);
        has_view = (n0 > 0.5f && n0 < 1.5f && n2 > 0.5f && n2 < 1.5f);
    }

    *out_ax         = ax;
    *out_ay         = ay;
    *out_az         = az;
    *out_world_mask = wmask;
    if (out_r0) {
        out_r0[0] = r0[0]; out_r0[1] = r0[1]; out_r0[2] = r0[2]; out_r0[3] = r0[3];
    }
    if (out_r2) {
        out_r2[0] = r2[0]; out_r2[1] = r2[1]; out_r2[2] = r2[2]; out_r2[3] = r2[3];
    }
    if (out_has_view) {
        *out_has_view = has_view;
    }
    return true;
}

// Wave W Eng W7: Hoist group-invariant VFX decimation context ONCE per CalculateGroup (0x028f0430)
static inline void t40_vfx_prepare_group_ctx(const uint8_t *m, T40VfxGroupCtx *ctx) {
    ctx->can_decimate = false;
    if (!acnh_perf_dense_island_active()) return;
    uint32_t gov = acnh_perf_cpu_gov_level();
    if (gov < 1u) return;
    if (t40_in_event_cutscene(m) && !acnh_perf_outdoor_dialogue_ev_active()) return;
    if (!t40_read_cam_at_and_world_mask(m, &ctx->ax, &ctx->ay, &ctx->az,
                                        &ctx->world_mask, ctx->r0, ctx->r2, &ctx->has_view)) {
        return;
    }
    ctx->gov          = gov;
    ctx->cam_cut      = acnh_perf_is_cam_cut_cooldown();
    ctx->frame        = acnh_perf_get_frame_count32();
    ctx->can_decimate = true;
}

T40_WEAK_FALLBACK(hle_game_01058f00, 0x01058f00ull)
T40_WEAK_FALLBACK(hle_game_01565070, 0x01565070ull)
T40_WEAK_FALLBACK(hle_game_01667160, 0x01667160ull)
T40_WEAK_FALLBACK(hle_game_029a25a0, 0x029a25a0ull)
T40_WEAK_FALLBACK(hle_game_029a25c0, 0x029a25c0ull)
T40_WEAK_FALLBACK(hle_game_029a6380, 0x029a6380ull)
T40_WEAK_FALLBACK(hle_game_029a6c70, 0x029a6c70ull)
T40_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T40_WEAK_FALLBACK(hle_game_029aa0e0, 0x029aa0e0ull)
T40_WEAK_FALLBACK(hle_game_029c3350, 0x029c3350ull)
T40_WEAK_FALLBACK(hle_game_029c33f0, 0x029c33f0ull)
T40_WEAK_FALLBACK(hle_game_029d9dc0, 0x029d9dc0ull)
T40_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
T40_WEAK_FALLBACK(hle_game_02a25050, 0x02a25050ull)
T40_WEAK_FALLBACK(hle_game_02a25090, 0x02a25090ull)
T40_WEAK_FALLBACK(hle_game_02a69780, 0x02a69780ull)
T40_WEAK_FALLBACK(hle_game_02a88870, 0x02a88870ull)
T40_WEAK_FALLBACK(hle_game_02a8f6c0, 0x02a8f6c0ull)
T40_WEAK_FALLBACK(hle_game_02a93a20, 0x02a93a20ull)
T40_WEAK_FALLBACK(hle_game_02ab8640, 0x02ab8640ull)
T40_WEAK_FALLBACK(hle_game_02acd1c0, 0x02acd1c0ull)
T40_WEAK_FALLBACK(hle_game_02adea80, 0x02adea80ull)
T40_WEAK_FALLBACK(hle_game_02ae3d90, 0x02ae3d90ull)
T40_WEAK_FALLBACK(hle_game_02af9640, 0x02af9640ull)
// Wave J Eng 3 direct weak calls into t36_jq_nngfx.c
T40_WEAK_FALLBACK(hle_game_02b24a80, 0x02b24a80ull)
T40_WEAK_FALLBACK(hle_game_02b24c40, 0x02b24c40ull)
T40_WEAK_FALLBACK(hle_game_029e70d0, 0x029e70d0ull)
// Wave O Eng 5 direct weak calls into t7.c / t11.c / t14_gfx.c for VFX hot chain
T40_WEAK_FALLBACK(hle_game_028d7a50, 0x028d7a50ull)
T40_WEAK_FALLBACK(hle_game_028d92f0, 0x028d92f0ull)
T40_WEAK_FALLBACK(hle_game_028d7d70, 0x028d7d70ull)
#undef T40_WEAK_FALLBACK

ACNH_ALWAYS_INLINE void t40_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t40_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}

#else
#define t40_call_hle(c, fn, pc, ret_lr) t40_call((c), (pc), (ret_lr))
#define t40_tailcall_hle(c, fn, pc)     t40_tailcall((c), (pc))
#endif

// Fast-path agl::UniformBlock vfn+0x20 (almost always 0x029c4910: ldr w0, [x0, #0x7c]).
ACNH_ALWAYS_INLINE uint32_t t40_call_ubo_vfn20(Cpu *c, uint32_t ubo, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x029c4910ull, 1)) {
        uint32_t v = m_ld32(m, ubo + 0x7cu);
        c->x[0] = (uint64_t)v;
        return v;
    }
#endif
    c->x[0] = (uint64_t)ubo;
    t40_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// Inline TLS RNG lookup (0x042d2b68 -> nn::os::GetTlsValue -> sead::Random::getU32 0x029aa0e0)
ACNH_ALWAYS_INLINE uint32_t t40_rand_u32_tls(Cpu *c, uint32_t tls_slot_va,
                                             uint64_t tls_lr, uint64_t rng_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ld32(m, tls_slot_va);
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t40_call(c, 0x0320e5c0ull, tls_lr);
    t40_call(c, 0x029aa0e0ull, rng_lr);
    return (uint32_t)c->x[0];
#else
    (void)tls_lr;
    uint32_t tp  = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t rng = m_ld64(m, tp + 0x80u + (slot << 3));
    c->x[0] = rng;
    t40_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, rng_lr);
    return (uint32_t)c->x[0];
#endif
}

// Intra-TU forward declarations
ACNH_HOT void hle_game_02965b80(Cpu *c);
ACNH_HOT void hle_game_0295f8a0(Cpu *c);
ACNH_HOT void hle_game_02b004d0(Cpu *c);
ACNH_HOT void hle_game_02b08c70(Cpu *c);
ACNH_HOT void hle_game_02b00500(Cpu *c);
ACNH_HOT void hle_game_02b47990(Cpu *c);
ACNH_HOT void hle_game_02b481f0(Cpu *c);
ACNH_HOT void hle_game_02b08c20(Cpu *c);
ACNH_HOT void hle_game_029f98b0(Cpu *c);
ACNH_HOT void hle_game_02ae0880(Cpu *c);
ACNH_HOT void hle_game_028f0430(Cpu *c);
ACNH_HOT void hle_game_028f0120(Cpu *c);
ACNH_HOT void hle_game_02a25480(Cpu *c);
ACNH_HOT void hle_game_02a27b50(Cpu *c);
ACNH_HOT void hle_game_02a2b8c0(Cpu *c);
ACNH_HOT void hle_game_02a24400(Cpu *c);
ACNH_HOT void hle_game_02a27a90(Cpu *c);
ACNH_HOT void hle_game_02a62a80(Cpu *c);
ACNH_HOT void hle_game_02a7cd60(Cpu *c);
ACNH_HOT void hle_game_02a7cd90(Cpu *c);
ACNH_HOT void hle_game_02a69790(Cpu *c);
ACNH_HOT void hle_game_02aaa670(Cpu *c);
ACNH_HOT void hle_game_02a2ecd0(Cpu *c);
ACNH_HOT void hle_game_02a2ed20(Cpu *c);
ACNH_HOT void hle_game_02a52940(Cpu *c);
ACNH_HOT void hle_game_02a53680(Cpu *c);
ACNH_HOT void hle_game_02acd1a0(Cpu *c);
ACNH_HOT void hle_game_02acd1b0(Cpu *c);
ACNH_HOT void hle_game_02b20570(Cpu *c);
ACNH_HOT void hle_game_010322f0(Cpu *c);
ACNH_HOT void hle_game_02b1e830(Cpu *c);
// Wave J Eng 3 intra-TU forward declarations
ACNH_HOT void hle_game_02ade860(Cpu *c);
ACNH_HOT void hle_game_02ad1a50(Cpu *c);
ACNH_HOT void hle_game_02b09700(Cpu *c);
ACNH_HOT void hle_game_02af9a90(Cpu *c);
ACNH_HOT void hle_game_028efe90(Cpu *c);
ACNH_HOT void hle_game_02b520d0(Cpu *c);
ACNH_HOT void hle_game_02b42080(Cpu *c);
ACNH_HOT void hle_game_02ae4680(Cpu *c);
// Wave O Eng 5 VFX HLE forward declarations (exported non-static for t5.c / t7.c direct calls)
ACNH_HOT void hle_game_028d34a0(Cpu *c);
ACNH_HOT void hle_game_028d3860(Cpu *c);
ACNH_HOT void hle_game_028d75e0(Cpu *c);
ACNH_HOT void hle_game_028dfc50(Cpu *c);
ACNH_HOT void hle_game_028db9a0(Cpu *c);

// ============================================================================
// Direct NVN C bridge dispatch (matches t39/t36; zero rt_dispatch on Wii U)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T40_NVN_PROCS(X) \
    X(nvnBufferMap) \
    X(nvnBufferGetAddress) \
    X(nvnBufferFlushMappedRange) \
    X(nvnCommandBufferBeginRecording) \
    X(nvnCommandBufferEndRecording) \
    X(nvnCommandBufferDrawElements) \
    X(nvnQueueSubmitCommands) \
    X(nvnQueueFlush)

#define T40_DECL_NVN(name) \
    static HostFn   s_t40_fn_##name   = NULL; \
    static uint32_t s_t40_va_##name   = 0u; \
    static uint32_t s_t40_slot_##name = 0u;
T40_NVN_PROCS(T40_DECL_NVN)
#undef T40_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t40_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t40_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t40_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t40_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE void t40_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t expected_va, HostFn direct_fn,
                                            uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = t40_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        direct_fn(c);
        return;
    }
    t40_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T40_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t40_call_nvn_direct((c), (got_va), &s_t40_slot_##proc_name, s_t40_va_##proc_name, \
                        s_t40_fn_##proc_name, (ret_lr))

#else
#define T40_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t40_call((c), m_ld64((c)->mem, m_ldp32((c)->mem, (got_va))), (ret_lr))
#endif

// ============================================================================
// Pure-leaf inlined micro-helpers (unstubbed in Unicorn tests -> 0-ULP proven!)
// ============================================================================

// 0x02adcf00 (21 insns, 0 BLs): gsys::ModelRenderArg::ModelRenderArg
ACNH_ALWAYS_INLINE void t40_inline_02adcf00(uint8_t *m, uint32_t dst, uint32_t str_obj,
                                            uint64_t list_va, uint32_t mask_ptr,
                                            uint32_t w4, uint32_t w5, uint32_t w6,
                                            uint32_t w7, uint32_t w8) {
    m_st64(m, dst + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, dst + 0x08u, m_ld64(m, str_obj + 8u));
    m_st64(m, dst + 0x10u, list_va);
    m_st32(m, dst + 0x18u, m_ld32(m, mask_ptr));
    m_st32(m, dst + 0x1cu, w4);
    m_st32(m, dst + 0x20u, w5);
    m_st32(m, dst + 0x24u, w6);
    m_st32(m, dst + 0x28u, w7);
    m_st32(m, dst + 0x2cu, w8);
    m_st64(m, dst + 0x30u, 0x000000010000000full);
    m_st64(m, dst + 0x38u, 0xffffffff00000000ull);
    m_st64(m, dst + 0x40u, 0x00000000ffffffffull);
    m_st64(m, dst + 0x48u, m_ld64(m, 0x0431a9e0u) + 0x10ull);
}

// 0x029d7880 (6 insns, 0 BLs): agl::TextureData::getHeight / mip slice
ACNH_ALWAYS_INLINE uint32_t t40_inline_029d7880(const uint8_t *m, uint32_t td) {
    return (m_ld16(m, td + 0x3au) == 3u) ? (uint32_t)m_ld16(m, td + 0x32u) : 1u;
}

// 0x02ade800 (5 insns, 0 BLs): ModelSceneView::pushTexSlot
ACNH_ALWAYS_INLINE void t40_inline_02ade800(uint8_t *m, uint32_t view, int32_t slot, uint64_t val) {
    uint32_t p = (uint32_t)((int64_t)view + ((int64_t)slot << 3));
    uint64_t prev = m_ld64(m, p + 0x20u);
    m_st64(m, p + 0x20u, val);
    m_st64(m, p + 0x178u, prev);
}

// 0x02ade820 (9 insns, 0 BLs): ModelSceneView::popTexSlot
ACNH_ALWAYS_INLINE void t40_inline_02ade820(uint8_t *m, uint32_t view, int32_t slot) {
    uint32_t p = (uint32_t)((int64_t)view + ((int64_t)slot << 3));
    uint64_t val = m_ld64(m, p + 0x178u);
    if (val != 0ull) {
        m_st64(m, p + 0x20u, val);
        m_st64(m, p + 0x178u, 0ull);
    }
}

// 0x02a25090 (15 insns, 0 BLs): agl::lyr::Layer::getProjection
ACNH_ALWAYS_INLINE uint64_t t40_inline_02a25090(const uint8_t *m, uint32_t cam) {
    uint16_t h = m_ld16(m, cam + 0x8au);
    if ((h & 2u) != 0u && (h & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, cam + 0x1f8u);
        if (p != 0ull) {
            return m_ld64(m, (uint32_t)p + 0x100u);
        }
    }
    uint64_t f80 = m_ld64(m, cam + 0x80u);
    return (f80 != 0ull) ? f80 : m_ld64(m, 0x0431a0c8u);
}

// Common agl::ShaderProgram variation lock-sync used in 0x02b481f0 (3x) and 0x02a09740 (3x)
static void t40_shader_lock_sync(Cpu *c, uint32_t prog, uint64_t lr_update, uint64_t lr_sleep) {
    const uint8_t *m = c->mem;
    uint32_t lock_va = prog + 0x14u;
    uint32_t prev    = t40_atomic_fetch_or32(c, lock_va, 0x80000000u);
    if ((prev & 0x7fffffffu) != 0u) {
        if ((prev & 0x80000000u) == 0u) {
            c->x[0] = (uint64_t)prog;
            c->x[1] = (uint64_t)prev;
            t40_call(c, 0x029d5320ull, lr_update);
        } else {
            if ((m_ld32(m, lock_va) & 0x80000000u) != 0u) {
                int64_t freq  = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
                int64_t hi    = t40_smulh(freq, (int64_t)0x431bde82d7b634dbull);
                uint64_t span = (uint64_t)((hi >> 18) + (int64_t)((uint64_t)hi >> 63));
                do {
                    c->x[0] = span;
                    t40_call(c, 0x029a2f90ull, lr_sleep);
                } while ((m_ld32(m, lock_va) & 0x80000000u) != 0u);
            }
        }
    }
    t40_atomic_store_zero32(c, lock_va);
}

// Exact ARM64 4x3 bone/shape matrix transpose (column-major 4x4 -> row-major 3x4).
// Pure bitwise u32 copy: 0-ULP bit-exact for all IEEE floats, subnormals, -0.0, and NaNs.
ACNH_ALWAYS_INLINE void t40_transpose_4x4_to_3x4(uint8_t *m, uint32_t dst, uint32_t src) {
    uint32_t a0 = m_ld32(m, src + 0x00u), a1 = m_ld32(m, src + 0x04u), a2 = m_ld32(m, src + 0x08u);
    uint32_t b0 = m_ld32(m, src + 0x10u), b1 = m_ld32(m, src + 0x14u), b2 = m_ld32(m, src + 0x18u);
    uint32_t c0 = m_ld32(m, src + 0x20u), c1 = m_ld32(m, src + 0x24u), c2 = m_ld32(m, src + 0x28u);
    uint32_t d0 = m_ld32(m, src + 0x30u), d1 = m_ld32(m, src + 0x34u), d2 = m_ld32(m, src + 0x38u);

    m_st32(m, dst + 0x00u, a0); m_st32(m, dst + 0x04u, b0);
    m_st32(m, dst + 0x08u, c0); m_st32(m, dst + 0x0cu, d0);
    m_st32(m, dst + 0x10u, a1); m_st32(m, dst + 0x14u, b1);
    m_st32(m, dst + 0x18u, c1); m_st32(m, dst + 0x1cu, d1);
    m_st32(m, dst + 0x20u, a2); m_st32(m, dst + 0x24u, b2);
    m_st32(m, dst + 0x28u, c2); m_st32(m, dst + 0x2cu, d2);
}

// Exact scalar quaternion vector rotation used in 0x02957cd0 (NO fmaf; matches ARM64 fmul/fadd/fsub)
ACNH_ALWAYS_INLINE void t40_quat_rot_vec3_02957cd0(uint8_t *m, uint32_t dst_va, uint32_t quat_va) {
    float s3 = m_ldf32(m, dst_va + 0x10u);
    float s4 = m_ldf32(m, dst_va + 0x14u);
    float s0 = m_ldf32(m, dst_va + 0x18u);
    float q0 = m_ldf32(m, quat_va + 0x00u);
    float q1 = m_ldf32(m, quat_va + 0x04u);
    float q2 = m_ldf32(m, quat_va + 0x08u);
    float q3 = m_ldf32(m, quat_va + 0x0cu);

    float s2  = (s0 * q1 + s3 * q3) - (s4 * q2);
    float s5  = (s3 * q2 + s4 * q3) - (s0 * q0);
    float s6  = (s0 * q3 + s4 * q0) - (s3 * q1);
    float s0p = (s0 * q2) + (s3 * q0 + s4 * q1);

    float r0 = (s2 * q3) + ((s0p * q0) + ((s6 * q1) - (s5 * q2)));
    m_stf32(m, dst_va + 0x10u, r0);
    float r1 = (s5 * q3) + ((s0p * q1) + ((s2 * q2) - (s6 * q0)));
    m_stf32(m, dst_va + 0x14u, r1);
    float r2 = (s6 * q3) + ((s0p * q2) + ((s5 * q0) - (s2 * q1)));
    m_stf32(m, dst_va + 0x18u, r2);
}

// ============================================================================
// SECTION A: Priority 1 — Bone Matrix NEON Transpose + nvnBufferMap Strike (8 PCs)
// ============================================================================

// 1. 0x02ad7820 (23 insns, 0.74% PC!): 4x3 NEON bone matrix transpose + vec3 copy
ACNH_HOT void hle_game_02ad7820(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    int32_t  w3 = (int32_t)c->x[3];

    uint32_t base = m_ldp32(m, m_ldp32(m, x0 + 0x110u) + 0x18u);
    uint32_t bone = (uint32_t)((int64_t)base + (int64_t)w3 * 0x60LL);

    t40_transpose_4x4_to_3x4(m, x1, bone + 0x20u);

    m_st32(m, x2 + 0x0u, m_ld32(m, bone + 0x10u));
    m_st32(m, x2 + 0x4u, m_ld32(m, bone + 0x14u));
    m_st32(m, x2 + 0x8u, m_ld32(m, bone + 0x18u));
}

// 2. 0x028fa070 (5 insns, 0.74% PC!): nn::gfx::BufferImpl::Map (inlined nvnBufferMap!)
ACNH_HOT void hle_game_028fa070(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t nvn_buf = m_ld64(m, (uint32_t)c->x[0] + 8u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t slot = t40_nvn_resolve_slot(m, 0x04317b10u, &s_t40_slot_nvnBufferMap);
    if (__builtin_expect(s_t40_va_nvnBufferMap != 0u &&
                         m_ld32(m, slot) == s_t40_va_nvnBufferMap &&
                         m_ld32(m, slot + 4u) == 0u, 1)) {
        // Exact match to runtime/nvn/objects.c:729 NVN_FN(nvnBufferMap) { RET(g_ld64(A(0) + 0x00)); }
        c->x[0] = m_ld64(m, (uint32_t)nvn_buf);
        return;
    }
#endif
    c->x[0] = nvn_buf;
    t40_tailcall(c, m_ld64(m, m_ldp32(m, 0x04317b10u)));
}

// 3. 0x02965b80 (58 insns, 0.62% SELF!): nn::g3d::ShapeObj::CalculateShape
//    Inlines nvnBufferMap (0x028fa070), NEON 4x3 transpose, memcpy, FlushMappedRange, no-op Unmap!
ACNH_HOT void hle_game_02965b80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)c->x[3];

    if (m_ld8(m, x19 + 0xeu) == 0u) return;

    uint64_t x20;
    if ((m_ld8(m, x19 + 8u) & 1u) == 0u) {
        x20 = 0ull;
    } else {
        uint8_t  b0d = m_ld8(m, x19 + 0xdu);
        uint64_t x8  = m_ld64(m, x19 + 0x20u);
        if (b0d != 0u) {
            if (x8 == 0ull) {
                x20 = 0ull;
            } else {
                int32_t idx = (int32_t)((uint32_t)m_ld8(m, x19 + 0xfu) * w1 + (uint32_t)w3);
                x20 = x8 + (uint64_t)((int64_t)idx * 0x48LL);
            }
        } else {
            x20 = (x8 != 0ull) ? (x8 + (uint64_t)((int64_t)w3 * 0x48LL)) : 0ull;
        }
    }

    uint32_t dst;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t map_slot = t40_nvn_resolve_slot(m, 0x04317b10u, &s_t40_slot_nvnBufferMap);
    if (__builtin_expect(s_t40_va_nvnBufferMap != 0u &&
                         m_ld32(m, map_slot) == s_t40_va_nvnBufferMap &&
                         m_ld32(m, map_slot + 4u) == 0u, 1)) {
        dst = (uint32_t)m_ld64(m, m_ldp32(m, (uint32_t)x20 + 8u));
    } else {
        c->x[0] = x20;
        t40_call(c, 0x028fa070ull, 0x02965bf0ull);
        dst = (uint32_t)c->x[0];
    }
#else
    c->x[0] = x20;
    t40_call(c, 0x028fa070ull, 0x02965bf0ull);
    dst = (uint32_t)c->x[0];
#endif

    t40_transpose_4x4_to_3x4(m, dst, x21);
    m_st32(m, dst + 0x30u, (uint32_t)m_ld8(m, m_ldp32(m, x19) + 0x5au));

    uint64_t src50  = m_ld64(m, x19 + 0x50u);
    uint64_t raw58  = m_ld64(m, x19 + 0x58u);
    int64_t  cnt_s  = (int64_t)(int32_t)(uint32_t)(raw58 >> 2);
    uint64_t nbytes = (uint64_t)cnt_s << 2;
#ifndef GAME_HOT_HLE_STANDALONE
    if (nbytes != 0ull) {
        memcpy(m + dst + 0x40u, m + (uint32_t)src50, (size_t)nbytes);
    }
    if ((m_ld8(m, (uint32_t)x20 + 1u) & 2u) != 0u) {
        c->x[0] = m_ld64(m, (uint32_t)x20 + 8u);
        c->x[1] = 0ull;
        c->x[2] = 0x100ull;
        T40_CALL_NVN(c, 0x04317b18u, nvnBufferFlushMappedRange, 0x02965c54ull);
    }
    // Tail call 0x028fa090 is a single `ret` (no-op).
#else
    c->x[0] = (uint64_t)(dst + 0x40u);
    c->x[1] = src50;
    c->x[2] = nbytes;
    t40_call(c, 0x0320e430ull, 0x02965c44ull);

    c->x[0] = x20;
    c->x[1] = 0ull;
    c->x[2] = 0x100ull;
    t40_call(c, 0x028fa0a0ull, 0x02965c54ull);

    c->x[0] = x20;
    t40_tailcall(c, 0x028fa090ull);
#endif
}

// 4. 0x0295f8a0 (104 insns): nn::g3d::ModelObj::CalculateView
ACNH_HOT void hle_game_0295f8a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)sp32;
    m_st64(m, sp32, x2);

    if (m_ld8(m, x22 + 0x19u) == 0u || m_ld16(m, x22 + 0x30u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t wm_base = m_ldp32(m, m_ldp32(m, x22 + 0x38u) + 0x20u);
    m_st64(m, sp32 + 8u, (uint64_t)wm_base);

    uint32_t w28 = 0xffffffffu;
    uint32_t idx = 0u;
    uint32_t off = 0u;
    do {
        uint32_t x23 = m_ldp32(m, x22 + 0x40u) + off;
        uint32_t res = m_ldp32(m, x23);
        int run = 1;
        if (m_ld8(m, res + 0x5au) != 0u && m_ld8(m, x22 + 0x88u) == 0u) {
            run = 0;
        } else if (m_ld8(m, x23 + 0xdu) == 0u) {
            run = 0;
        }
        if (run) {
            uint32_t skel  = m_ldp32(m, x22 + 0x38u);
            uint32_t w24   = (uint32_t)m_ld16(m, res + 0x54u);
            uint32_t bones = m_ldp32(m, skel + 0x10u);
            uint32_t b_ent = bones + w24 * 0x60u;
            uint32_t x2_arg;
            if ((m_ld8(m, b_ent + 0x36u) & 7u) == 0u) {
                x2_arg = m_ldp32(m, sp32 + 8u) + (w24 << 6);
            } else {
                uint32_t w25 = (uint32_t)m_ld16(m, b_ent + 0x30u);
                if (w25 == 0xffffu) {
                    if (w28 != w24) {
                        c->x[0] = (uint64_t)skel;
                        c->x[1] = (uint64_t)(sp32 + 0x50u);
                        c->x[2] = m_ld64(m, sp32);
                        c->x[3] = (uint64_t)w24;
                        c->x[4] = 1ull;
                        t40_call(c, 0x02962bf0ull, 0x0295f9f4ull);
                        w28 = w24;
                    }
                    x2_arg = sp32 + 0x50u;
                } else {
                    if (w28 != w25) {
                        c->x[0] = (uint64_t)skel;
                        c->x[1] = (uint64_t)(sp32 + 0x50u);
                        c->x[2] = m_ld64(m, sp32);
                        c->x[3] = (uint64_t)w25;
                        c->x[4] = 0ull;
                        t40_call(c, 0x02962bf0ull, 0x0295f96cull);
                        w28 = w25;
                    }
                    uint32_t wm = m_ldp32(m, sp32 + 8u) + (w24 << 6);
#ifdef __WIIU__
                    T40PsVec4 bm[4], src_m[4], dst_m[4];
                    t40_ps_stage_in4(m, sp32 + 0x50u, &bm[0]);
                    t40_ps_stage_in4(m, sp32 + 0x60u, &bm[1]);
                    t40_ps_stage_in4(m, sp32 + 0x70u, &bm[2]);
                    t40_ps_stage_in4(m, sp32 + 0x80u, &bm[3]);
                    t40_ps_stage_in4(m, wm + 0x00u, &src_m[0]);
                    t40_ps_stage_in4(m, wm + 0x10u, &src_m[1]);
                    t40_ps_stage_in4(m, wm + 0x20u, &src_m[2]);
                    t40_ps_stage_in4(m, wm + 0x30u, &src_m[3]);
                    t40_ps_mul_bone_view(dst_m, src_m, bm);
                    t40_ps_stage_out4(m, sp32 + 0x10u, &dst_m[0]);
                    t40_ps_stage_out4(m, sp32 + 0x20u, &dst_m[1]);
                    t40_ps_stage_out4(m, sp32 + 0x30u, &dst_m[2]);
                    t40_ps_stage_out4(m, sp32 + 0x40u, &dst_m[3]);
#else
                    float v0[4], v4[4], v17[4], v4b[4];
                    float v1[4], v2[4], v16[4], v6[4];
                    t40_ld_f4(m, sp32 + 0x50u, v0);
                    t40_ld_f4(m, sp32 + 0x60u, v4);
                    t40_ld_f4(m, sp32 + 0x70u, v17);
                    t40_ld_f4(m, sp32 + 0x80u, v4b);
                    t40_ld_f4(m, wm + 0x00u, v1);
                    t40_ld_f4(m, wm + 0x10u, v2);
                    t40_ld_f4(m, wm + 0x20u, v16);
                    t40_ld_f4(m, wm + 0x30u, v6);

                    float r0[4], r1[4], r2[4], r3[4];
                    for (int k = 0; k < 4; k++) {
                        r0[k] = fmaf(v17[k], v1[2],  fmaf(v4[k], v1[1],  v0[k] * v1[0]));
                        r1[k] = fmaf(v17[k], v2[2],  fmaf(v4[k], v2[1],  v0[k] * v2[0]));
                        r2[k] = fmaf(v17[k], v16[2], fmaf(v4[k], v16[1], v0[k] * v16[0]));
                        float t7 = fmaf(v17[k], v6[2], fmaf(v4[k], v6[1], v0[k] * v6[0]));
                        r3[k] = v4b[k] + t7;
                    }
                    t40_st_f4(m, sp32 + 0x10u, r0);
                    t40_st_f4(m, sp32 + 0x20u, r1);
                    t40_st_f4(m, sp32 + 0x30u, r2);
                    t40_st_f4(m, sp32 + 0x40u, r3);
#endif
                    x2_arg = sp32 + 0x10u;
                }
            }
            c->x[0] = (uint64_t)x23;
            c->x[1] = (uint64_t)w21;
            c->x[2] = (uint64_t)x2_arg;
            c->x[3] = (uint64_t)w19;
            t40_call_hle(c, hle_game_02965b80, 0x02965b80ull, 0x0295fa0cull);
        }
        idx++;
        off += 0x70u;
    } while (idx < (uint32_t)m_ld16(m, x22 + 0x30u));

    c->sp = saved_sp;
}

// 5. 0x0295fa40 (51 insns): nn::g3d::ModelObj::CalculateShape
ACNH_HOT void hle_game_0295fa40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];

    if (m_ld16(m, x20 + 0x30u) == 0u) return;

    uint32_t x24 = m_ldp32(m, m_ldp32(m, x20 + 0x38u) + 0x20u);
    uint32_t idx = 0u;
    uint32_t off = 0u;
    do {
        uint32_t x21 = m_ldp32(m, x20 + 0x40u) + off;
        uint32_t res = m_ldp32(m, x21);
        int do_shape = 0;
        if (m_ld8(m, res + 0x5au) == 0u || m_ld8(m, x20 + 0x88u) != 0u) {
            if (m_ld8(m, x21 + 0xdu) == 0u) {
                do_shape = 1;
            }
        }
        if (do_shape) {
            uint32_t bidx = (uint32_t)m_ld16(m, res + 0x54u);
            c->x[0] = (uint64_t)x21;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)(x24 + (bidx << 6));
            c->x[3] = (uint64_t)w19;
            t40_call_hle(c, hle_game_02965b80, 0x02965b80ull, 0x0295fa90ull);
        }
        if ((m_ld32(m, x21 + 8u) & 0xcu) == 0xcu) {
            c->x[0] = (uint64_t)x21;
            c->x[1] = (uint64_t)w19;
            t40_call(c, 0x02964d90ull, 0x0295fae4ull);
        }
        idx++;
        off += 0x70u;
    } while (idx < (uint32_t)m_ld16(m, x20 + 0x30u));
}

// 6. 0x02ad9020 (167 insns, 0.41% INCL): gsys::ModelUnit::calcView (NEON 3x4->4x4 transpose!)
ACNH_HOT void hle_game_02ad9020(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    uint32_t w8_a8 = m_ld32(m, x19 + 0xa8u);
    if (w8_a8 != 0u) {
        m_st8(m, x19 + 0x2e4u, (uint8_t)(m_ld8(m, x19 + 0x2e5u) & 3u));
    } else {
        m_st8(m, x19 + 0x2e4u, 0xffu);
    }

    if (m_ld64(m, x19 + 0x10u) == 0ull) {
        if (m_ld8(m, x19 + 0xf1u) != 0u && w3 >= 1) {
            uint32_t x26 = x2 + 0x18u;
            uint32_t rem = (uint32_t)w3;
            uint32_t cur_a8 = w8_a8;
            for (;;) {
                uint32_t mask = (uint32_t)m_ld16(m, x26 - 0x16u);
                if ((cur_a8 & mask) != 0u) {
                    uint32_t slot = (uint32_t)m_ld8(m, x19 + 0xafu);
                    uint32_t mat  = m_ldp32(m, x26 + (slot << 3));
                    // 3x4 row-major -> 4x4 column-major (w=0) bitwise transpose
                    uint32_t a0 = m_ld32(m, mat + 0x00u), a1 = m_ld32(m, mat + 0x04u);
                    uint32_t a2 = m_ld32(m, mat + 0x08u), a3 = m_ld32(m, mat + 0x0cu);
                    uint32_t b0 = m_ld32(m, mat + 0x10u), b1 = m_ld32(m, mat + 0x14u);
                    uint32_t b2 = m_ld32(m, mat + 0x18u), b3 = m_ld32(m, mat + 0x1cu);
                    uint32_t c0 = m_ld32(m, mat + 0x20u), c1 = m_ld32(m, mat + 0x24u);
                    uint32_t c2 = m_ld32(m, mat + 0x28u), c3 = m_ld32(m, mat + 0x2cu);

                    m_st32(m, sp32 + 0x00u, a0); m_st32(m, sp32 + 0x04u, b0);
                    m_st32(m, sp32 + 0x08u, c0); m_st32(m, sp32 + 0x0cu, 0u);
                    m_st32(m, sp32 + 0x10u, a1); m_st32(m, sp32 + 0x14u, b1);
                    m_st32(m, sp32 + 0x18u, c1); m_st32(m, sp32 + 0x1cu, 0u);
                    m_st32(m, sp32 + 0x20u, a2); m_st32(m, sp32 + 0x24u, b2);
                    m_st32(m, sp32 + 0x28u, c2); m_st32(m, sp32 + 0x2cu, 0u);
                    m_st32(m, sp32 + 0x30u, a3); m_st32(m, sp32 + 0x34u, b3);
                    m_st32(m, sp32 + 0x38u, c3); m_st32(m, sp32 + 0x3cu, 0u);

                    c->x[0] = (uint64_t)(x19 + 0xd8u);
                    c->x[1] = (uint64_t)m_ld16(m, x26 - 0x18u);
                    c->x[2] = (uint64_t)sp32;
                    c->x[3] = (uint64_t)(m_ld8(m, x19 + 0x2e5u) & 3u);
                    t40_call_hle(c, hle_game_0295f8a0, 0x0295f8a0ull, 0x02ad9118ull);
                }
                rem--;
                if (rem == 0u) break;
                cur_a8 = m_ld32(m, x19 + 0xa8u);
                x26 += 0x3d8u;
            }
        }

        c->x[0] = (uint64_t)x19;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0x2c8u), 0x02ad912cull);

        uint64_t p180 = m_ld64(m, x19 + 0x180u);
        if (p180 != 0ull) {
            uint16_t hba = m_ld16(m, x19 + 0xbau);
            c->x[0] = p180;
            c->x[1] = x20;
            c->x[2] = m_ld64(m, x19 + 0x38u);
            c->x[3] = (uint64_t)((hba >> 2) & 1u);
            c->x[4] = (uint64_t)((hba >> 3) & 1u);
            c->x[5] = (uint64_t)x19;
            c->x[6] = 0ull;
            t40_call(c, 0x02aca9a0ull, 0x02ad9154ull);
        }
    }

    uint32_t bit = 1u << (m_ld8(m, x19 + 0x2e5u) & 3u);
    uint8_t  b2e1 = m_ld8(m, x19 + 0x2e1u);
    if ((b2e1 & bit) != 0u) {
        m_st8(m, x19 + 0x2e1u, (uint8_t)(b2e1 & 0xf0u));
        c->x[0] = (uint64_t)x19;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0x1e0u), 0x02ad919cull);
        int32_t cnt = (int32_t)(uint32_t)c->x[0];
        if (cnt >= 1) {
            uint32_t n = (uint32_t)cnt;
            for (uint32_t i = 0u, off70 = 0u; i < n; i++, off70 += 0x70u) {
                uint32_t x25 = m_ldp32(m, x19 + 0x170u);
                uint32_t b2  = (uint32_t)(m_ld8(m, x19 + 0x2e5u) & 3u);
                uint8_t  fl  = m_ld8(m, x25 + i);
                if ((fl & (1u << b2)) != 0u) {
                    c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x168u) + (i << 3));
                    c->x[1] = (uint64_t)b2;
                    t40_call(c, 0x02ae75c0ull, 0x02ad91e0ull);
                    uint32_t b2_new = (uint32_t)(m_ld8(m, x19 + 0x2e5u) & 3u);
                    fl = (uint8_t)(m_ld8(m, x25 + i) & ~(1u << b2_new));
                    m_st8(m, x25 + i, fl);
                    b2 = (uint32_t)(m_ld8(m, x19 + 0x2e5u) & 3u);
                }
                m_st8(m, x19 + 0x2e1u, (uint8_t)(m_ld8(m, x19 + 0x2e1u) | fl));
                uint32_t mat_obj = m_ldp32(m, m_ldp32(m, x19 + 0x168u) + (i << 3));
                c->x[0] = (uint64_t)(mat_obj + 0x268u);
                c->x[1] = (uint64_t)(m_ldp32(m, x19 + 0x118u) + off70);
                c->x[2] = (uint64_t)b2;
                c->x[3] = (uint64_t)m_ld8(m, x19 + 0x2e2u);
                t40_call(c, 0x02b29e20ull, 0x02ad9228ull);
            }
        }
    }

    uint32_t bit2 = 1u << (4u | (m_ld8(m, x19 + 0x2e5u) & 3u));
    uint8_t  b2e1_2 = m_ld8(m, x19 + 0x2e1u);
    if ((b2e1_2 & bit2) != 0u) {
        m_st8(m, x19 + 0x2e1u, (uint8_t)(b2e1_2 & ~bit2));
        c->x[0] = (uint64_t)x19;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0xb8u), 0x02ad926cull);
        int32_t cnt2 = (int32_t)(uint32_t)c->x[0];
        if (cnt2 >= 1) {
            uint32_t n2 = (uint32_t)cnt2;
            for (uint32_t i = 0u, off80 = 0u; i < n2; i++, off80 += 0x80u) {
                c->x[0] = (uint64_t)(m_ldp32(m, x19 + 0x120u) + off80);
                c->x[1] = (uint64_t)(m_ld8(m, x19 + 0x2e5u) & 3u);
                t40_call(c, 0x029604d0ull, 0x02ad9290ull);
            }
        }
    }

    c->sp = saved_sp;
}

// 7. 0x02adaa40 (2 insns, 0.22% PC!): gsys::ModelUnit::getFlagF0
ACNH_HOT void hle_game_02adaa40(Cpu *c) {
    c->x[0] = (uint64_t)m_ld8(c->mem, (uint32_t)c->x[0] + 0xf0u);
}

// 8. 0x02957cd0 (202 insns, 0.44% SELF!): nn::g3d::SkeletalAnimObj::Calculate (quaternion rot!)
ACNH_HOT void hle_game_02957cd0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    float    s8  = m_ldf32(m, m_ldp32(m, x19 + 8u));
    int32_t  w8  = (int32_t)m_ld32(m, x19 + 0x3cu);
    uint32_t x20 = m_ldp32(m, x19 + 0x48u);

    uint32_t cnt = (uint32_t)m_ld16(m, x19 + 0x64u);
    if (cnt == 0u) return;

    if (w8 >= 1 && w8 <= (int32_t)m_ld32(m, x19 + 0x38u)) {
        uint32_t curve_idx = 0u;
        for (uint32_t i = 0u, off38 = 0u; i < cnt; i++, off38 += 0x38u, x20 += 0x30u) {
            uint32_t bone_anim = m_ldp32(m, x19 + 0x70u) + off38;
            uint32_t next_idx  = curve_idx + (uint32_t)m_ld8(m, bone_anim + 0x2eu);
            uint32_t bind_w    = m_ld32(m, m_ldp32(m, x19 + 0x58u) + (i << 2));
            if ((bind_w & 0x40000000u) == 0u) {
                uint8_t fl29 = m_ld8(m, bone_anim + 0x29u);
                if ((fl29 & 0xe0u) != 0u) {
                    uint32_t base_p = m_ldp32(m, bone_anim + 0x10u) +
                                      ((uint32_t)m_ld8(m, bone_anim + 0x2fu) << 2);
                    m_st64(m, x20 + 0x10u, m_ld64(m, base_p));
                    m_st32(m, x20 + 0x18u, m_ld32(m, base_p + 8u));
                    c->x[0] = (uint64_t)bone_anim;
                    c->x[1] = (uint64_t)x20;
                    c->x[2] = m_ld64(m, x19 + 0x30u) + (uint64_t)curve_idx * 12ull;
                    t40_v_set_f32_zero_hi(c, 0u, s8);
                    t40_call(c, 0x02953910ull, 0x02957d8cull);
                    t40_quat_rot_vec3_02957cd0(m, x20, m_ldp32(m, x19 + 0x80u) + (i << 4));
                } else {
                    c->x[0] = (uint64_t)bone_anim;
                    c->x[1] = (uint64_t)x20;
                    c->x[2] = m_ld64(m, x19 + 0x30u) + (uint64_t)curve_idx * 12ull;
                    t40_v_set_f32_zero_hi(c, 0u, s8);
                    t40_call(c, 0x02953910ull, 0x02957e70ull);
                }
            }
            curve_idx = next_idx;
        }
    } else {
        for (uint32_t i = 0u, off38 = 0u; i < cnt; i++, off38 += 0x38u, x20 += 0x30u) {
            uint32_t bind_w = m_ld32(m, m_ldp32(m, x19 + 0x58u) + (i << 2));
            if ((bind_w & 0x40000000u) == 0u) {
                uint32_t bone_anim = m_ldp32(m, x19 + 0x70u) + off38;
                uint8_t  fl29      = m_ld8(m, bone_anim + 0x29u);
                if ((fl29 & 0xe0u) != 0u) {
                    uint32_t base_p = m_ldp32(m, bone_anim + 0x10u) +
                                      ((uint32_t)m_ld8(m, bone_anim + 0x2fu) << 2);
                    m_st32(m, x20 + 0x18u, m_ld32(m, base_p + 8u));
                    m_st64(m, x20 + 0x10u, m_ld64(m, base_p));
                    c->x[0] = (uint64_t)bone_anim;
                    c->x[1] = (uint64_t)x20;
                    t40_v_set_f32_zero_hi(c, 0u, s8);
                    t40_call(c, 0x02953880ull, 0x02957eecull);
                    t40_quat_rot_vec3_02957cd0(m, x20, m_ldp32(m, x19 + 0x80u) + (i << 4));
                } else {
                    c->x[0] = (uint64_t)bone_anim;
                    c->x[1] = (uint64_t)x20;
                    t40_v_set_f32_zero_hi(c, 0u, s8);
                    t40_call(c, 0x02953880ull, 0x02957fc8ull);
                }
            }
        }
    }
}

// ============================================================================
// SECTION B: Priority 2 — Layer3D Draw Monsters + PostFX + WorldField (14 PCs)
// ============================================================================

// 9. 0x02af2580 (59 insns, 1.76% INCL): ModelScene::drawReducedBufferXlu
ACNH_HOT void hle_game_02af2580(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    int32_t  w2  = (int32_t)c->x[2];

    uint32_t v_cap = m_ld32(m, x0 + 0x108u);
    uint32_t v_arr = m_ldp32(m, x0 + 0x110u);
    uint32_t view  = (v_cap > (uint32_t)w2)
                   ? (uint32_t)((int64_t)v_arr + (int64_t)w2 * 0x430LL)
                   : v_arr;

    uint32_t rb    = m_ldp32(m, x0 + 0x3468u);
    uint32_t vid   = (uint32_t)m_ld8(m, view + 8u);
    uint32_t r_cap = m_ld32(m, rb + 8u);
    uint32_t r_arr = m_ldp32(m, rb + 0x10u);
    uint32_t r_ent = (r_cap > vid) ? (r_arr + vid * 0x2558u) : r_arr;

    uint32_t fl4 = m_ld32(m, r_ent + 4u);
    if ((fl4 & 0x200000u) == 0u) return;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M: Skip empty ReducedBuffer/Xlu RT alloc+bind+clear+resolve when list 1 mask 0xc is empty!
    {
        uint64_t dl_p = m_ld64(m, view + 0x3e8u);
        if (dl_p == 0ull) return;
        uint32_t ent1 = (uint32_t)dl_p + 0x40u;
        if ((int32_t)m_ld32(m, ent1 + 0x3cu) < 1 || (m_ld32(m, ent1 + 0x1cu) & 0xcu) == 0u) {
            return;
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    uint32_t x21 = x0 + 0x3220u;
    c->x[0] = (uint64_t)x21;
    c->x[1] = x19;
    c->x[2] = (uint64_t)view;
    c->x[3] = (uint64_t)((fl4 >> 22) & 1u);
    t40_call_hle(c, hle_game_02b004d0, 0x02b004d0ull, 0x02af25f0ull);

    if ((c->x[0] & 1ull) != 0ull) {
        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x18u, 0x0397deabull); // "Model(ReducedBuffer/Xlu)"
        m_st32(m, sp32 + 0x28u, 0xcu);
        m_st32(m, sp32 + 0x00u, 0x40u);
        m_st32(m, sp32 + 0x08u, 0xffffu);

        c->x[0] = (uint64_t)view;
        c->x[1] = x19;
        c->x[2] = (uint64_t)(sp32 + 0x10u);
        c->x[3] = 1ull;
        c->x[4] = (uint64_t)(sp32 + 0x28u);
        c->x[5] = 0ull;
        c->x[6] = 0ull;
        c->x[7] = 1ull;
        t40_call_hle(c, hle_game_02b08c70, 0x02b08c70ull, 0x02af2648ull);

        c->x[0] = (uint64_t)x21;
        c->x[1] = x19;
        c->x[2] = (uint64_t)view;
        t40_call_hle(c, hle_game_02b00500, 0x02b00500ull, 0x02af2658ull);
    }

    c->sp = saved_sp;
}

// 10. 0x02b004d0 (4 insns): ModelRenderBufMgr::beginReducedBuffer thunk
ACNH_HOT void hle_game_02b004d0(Cpu *c) {
    const uint8_t *m = c->mem;
    c->x[0] = m_ld64(m, (uint32_t)c->x[0] + 0x248u);
    c->x[2] = (uint64_t)m_ld8(m, (uint32_t)c->x[2] + 8u);
    c->x[3] = c->x[3] & 1ull;
    t40_tailcall_hle(c, hle_game_02b47990, 0x02b47990ull);
}

// 11. 0x02b08c70 (29 insns, 17 callers!): ModelSceneView::drawModelList
ACNH_HOT void hle_game_02b08c70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)c->x[3];
    uint32_t x4  = (uint32_t)c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w6  = (uint32_t)c->x[6];
    uint32_t w7  = (uint32_t)c->x[7];

    uint64_t saved_sp = c->sp;
    uint32_t s_arg0   = m_ld32(m, (uint32_t)saved_sp + 0u);
    uint32_t s_arg1   = m_ld32(m, (uint32_t)saved_sp + 8u);
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint64_t list_va = m_ld64(m, x19 + 0x3e8u) + (uint64_t)((int64_t)w3 << 6);
    m_st32(m, sp32, s_arg1);
    t40_inline_02adcf00(m, sp32 + 8u, x2, list_va, x4, w5, w6, w7, s_arg0, s_arg1);

    c->x[0] = (uint64_t)x19;
    c->x[1] = x20;
    c->x[2] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_02adea80, 0x02adea80ull, 0x02b08cd4ull);

    c->sp = saved_sp;
}

// 12. 0x02b00500 (3 insns): ModelRenderBufMgr::endReducedBuffer thunk
ACNH_HOT void hle_game_02b00500(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    c->x[2] = (uint64_t)m_ld8(m, (uint32_t)c->x[2] + 8u);
    c->x[0] = m_ld64(m, x0 + 0x248u);
    t40_tailcall_hle(c, hle_game_02b481f0, 0x02b481f0ull);
}

// 13. 0x02b52f80 (40 insns, pure leaf!): gsys::EffectMgr::hasGroupMaskA
ACNH_HOT void hle_game_02b52f80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x9  = m_ldp32(m, (uint32_t)c->x[0] + 0x18u);
    uint32_t x1  = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
    int32_t  cnt = (int32_t)m_ld32(m, x9 + 0x1b0u);

    if (cnt >= 1) {
        uint32_t base = m_ldp32(m, x9 + 0x1b8u);
        for (int32_t i = 0; i < w2; i++) {
            int32_t  gidx = (int32_t)m_ld32(m, x1 + ((uint32_t)i << 2));
            uint32_t p    = (uint32_t)((int64_t)base + ((int64_t)gidx << 2));
            for (int32_t j = 0; j < cnt; j++, p += 0x300u) {
                if ((m_ld32(m, p) & w3) != 0u) {
                    c->x[0] = 1ull;
                    return;
                }
            }
        }
        uint32_t p2 = base + 0xfcu;
        for (int32_t j = 0; j < cnt; j++, p2 += 0x300u) {
            if ((m_ld32(m, p2) & w3) != 0u) {
                c->x[0] = 1ull;
                return;
            }
        }
    }
    c->x[0] = 0ull;
}

// 14. 0x02b47990 (97 insns): gsys::ModelRenderBuffer::beginReducedBuffer
ACNH_HOT void hle_game_02b47990(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];

    uint32_t cap = m_ld32(m, x20 + 8u);
    uint32_t arr = m_ldp32(m, x20 + 0x10u);
    uint32_t x25 = (cap > (uint32_t)w2)
                 ? (uint32_t)((int64_t)arr + (int64_t)w2 * 0x2558LL)
                 : arr;
    uint32_t fl18 = m_ld32(m, x20 + 0x18u);
    if ((fl18 & 0x10u) != 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    uint32_t x21 = x25 + 0x1b80u;
    uint32_t w4  = t40_fcvtzu_f32(m_ldf32(m, x25 + 0xb58u) - m_ldf32(m, x25 + 0xb50u));
    uint32_t w5  = t40_fcvtzu_f32(m_ldf32(m, x25 + 0xb5cu) - m_ldf32(m, x25 + 0xb54u));
    uint32_t w6  = ((w3 & 1u) == 0u) ? 1u : (((fl18 & 0x1000u) != 0u) ? 2u : 1u);

    m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x28u, 0x0396d6cfull); // "gsys::RenderBuffer::color(ReducedBuffer)"
    m_st32(m, sp32 + 0x00u, 0u);
    m_st8(m,  sp32 + 0x08u, 1u);
    m_st8(m,  sp32 + 0x10u, 0u);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
    c->x[1] = x19;
    c->x[2] = (uint64_t)(sp32 + 0x20u);
    c->x[3] = (uint64_t)m_ld32(m, x20 + 0x2cu);
    c->x[4] = (uint64_t)w4;
    c->x[5] = (uint64_t)w5;
    c->x[6] = (uint64_t)w6;
    c->x[7] = 0ull;
    // Call via t40_call so loader.c's hle_dyn_tex_alloc_wrap is invoked!
    t40_call(c, 0x02a08280ull, 0x02b47a50ull);

    uint64_t x23 = c->x[0];
    m_st64(m, x25 + 0x1ce0u, x23);
    uint32_t x24 = x25 + 0x1be8u;
    c->x[0] = (uint64_t)x24;
    c->x[1] = x23;
    c->x[2] = (uint64_t)m_ld8(m, x25 + 0x1cbeu);
    c->x[3] = (uint64_t)m_ld16(m, x25 + 0x1cbcu);
    t40_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02b47a78ull);

    c->x[0] = (uint64_t)(x25 + 0x1ce8u);
    c->x[1] = x23;
    t40_call(c, 0x029d9c00ull, 0x02b47a88ull);

    m_st64(m, x25 + 0x1ba0u, (uint64_t)x24);
    m_st64(m, x25 + 0x1be0u, (uint64_t)(x25 + 0xe90u));
    c->x[0] = (uint64_t)x21;
    c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q11 Cut #3: Inlined 0x029a6140: vtable[+0x38](rb, ctx)
    {
        uint64_t vfn38 = m_ld64(m, m_ldp32(m, x21) + 0x38u);
        t40_call(c, vfn38, 0x02b47aa0ull);
    }
#else
    t40_call(c, 0x029a6140ull, 0x02b47aa0ull);
#endif

    uint32_t x23_vp = x25 + 0x1dc8u;
    c->x[0] = (uint64_t)x23_vp;
    c->x[1] = x19;
    c->x[2] = (uint64_t)x21;
    t40_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02b47ab8ull);

    if ((m_ld8(m, x20 + 0x1du) & 8u) == 0u) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = x19;
        c->x[2] = 0ull;
        c->x[3] = 1ull;
        c->x[4] = (uint64_t)(x20 + 0xa8u);
        c->x[5] = 0ull;
        c->x[6] = (uint64_t)x23_vp;
        c->x[7] = 1ull;
        t40_v_set_f32_zero_hi(c, 0u, 1.0f);
        t40_call(c, 0x029d0c00ull, 0x02b47aecull);
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// 15. 0x02b481f0 (288 insns): gsys::ModelRenderBuffer::endReducedBuffer
ACNH_HOT void hle_game_02b481f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    int32_t  w22 = (int32_t)c->x[2];

    if ((m_ld8(m, x20 + 0x18u) & 0x10u) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp32;

    uint32_t cap0 = m_ld32(m, x20 + 8u);
    uint32_t arr0 = m_ldp32(m, x20 + 0x10u);
    uint32_t x25  = (cap0 > (uint32_t)w22)
                  ? (uint32_t)((int64_t)arr0 + (int64_t)w22 * 0x2558LL)
                  : arr0;

    c->x[0] = m_ld64(m, x25 + 0x1ba0u);
    t40_call(c, 0x029d1360ull, 0x02b48244ull);

    uint32_t sh_mgr = m_ldp32(m, m_ldp32(m, 0x0431a8b0u));
    uint32_t x23_sh = (m_ld32(m, sh_mgr + 0x38u) >= 5u) ? (m_ldp32(m, sh_mgr + 0x40u) + 0x640u) : 0u;

    uint32_t x21_rb = x25 + 0x320u;
    c->x[0] = (uint64_t)x21_rb;
    c->x[1] = (uint64_t)x19;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q11 Cut #3: Inlined 0x029a6140: vtable[+0x38](rb, ctx)
    {
        uint64_t vfn38 = m_ld64(m, m_ldp32(m, x21_rb) + 0x38u);
        t40_call(c, vfn38, 0x02b4827cull);
    }
#else
    t40_call(c, 0x029a6140ull, 0x02b4827cull);
#endif

    c->x[0] = (uint64_t)(x25 + 0xb18u);
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)x21_rb;
    t40_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02b4828cull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call(c, 0x029a62e0ull, 0x02b48294ull);
    m_st16(m, sp32 + 0x08u, 0u);
    m_st32(m, sp32 + 0x0cu, 0u);
    m_st32(m, sp32 + 0x24u, 7u);

    uint32_t w27  = m_ld32(m, x25 + 8u);
    uint32_t fl18 = m_ld32(m, x20 + 0x18u);
    uint32_t sh9  = m_ldp32(m, x23_sh + 8u);
    uint32_t prog;
    if ((fl18 & 0x800u) != 0u) {
        uint32_t s_cap = m_ld32(m, sh9 + 0x20u);
        uint32_t s_arr = m_ldp32(m, sh9 + 0x28u);
        uint32_t s_idx = ((w27 & 0x2000u) != 0u) ? 4u : 3u;
        prog = (s_cap > s_idx) ? (s_arr + s_idx * 0x190u) : s_arr;
    } else {
        prog = m_ldp32(m, sh9 + 0x18u);
    }
    if ((fl18 & 0x10000000u) == 0u) {
        m_st32(m, sp32 + 0x30u, 0x05050202u);
        m_st32(m, sp32 + 0x0cu, 1u);
    }

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = (uint64_t)x19;
    t40_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x02b4830cull);

    c->x[0] = (uint64_t)prog;
    c->x[1] = (uint64_t)x19;
    t40_call(c, 0x029d4d90ull, 0x02b48318ull);

    c->x[0] = (uint64_t)prog;
    c->x[1] = (uint64_t)x19;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)(x25 + 0x2118u);
    c->x[4] = 0ull;
    t40_call(c, 0x01660eb0ull, 0x02b48334ull);

    // Sampler bind 1: slot 1 -> x25 + 0x1ce8
    t40_shader_lock_sync(c, prog, 0x02b48364ull, 0x02b483a0ull);
    {
        uint32_t s_arr = m_ldp32(m, prog + 0x68u);
        uint32_t s_loc = (m_ld32(m, prog + 0x60u) > 1u) ? (s_arr + 0x18u) : s_arr;
        c->x[0] = (uint64_t)(x25 + 0x1ce8u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)s_loc;
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t40_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02b483dcull);
    }

    // Sampler bind 2: slot 0 -> ent + 0x940
    {
        uint32_t c1 = m_ld32(m, x20 + 8u);
        uint32_t a1 = m_ldp32(m, x20 + 0x10u);
        uint32_t e1 = (c1 > (uint32_t)w22) ? (uint32_t)((int64_t)a1 + (int64_t)w22 * 0x2558LL) : a1;
        t40_shader_lock_sync(c, prog, 0x02b4841cull, 0x02b48458ull);
        c->x[0] = (uint64_t)(e1 + 0x940u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = m_ld64(m, prog + 0x68u);
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t40_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02b48484ull);
    }

    // Sampler bind 3: slot 2 -> ent + (w27&0x2000 ? 0x2290 : 0x1160)
    {
        uint32_t c2 = m_ld32(m, x20 + 8u);
        uint32_t a2 = m_ldp32(m, x20 + 0x10u);
        uint32_t e2 = (c2 > (uint32_t)w22) ? (uint32_t)((int64_t)a2 + (int64_t)w22 * 0x2558LL) : a2;
        uint32_t tex3;
        if ((w27 & 0x2000u) != 0u) {
            t40_shader_lock_sync(c, prog, 0x02b484ccull, 0x02b48538ull);
            tex3 = e2 + 0x2290u;
        } else {
            t40_shader_lock_sync(c, prog, 0x02b484fcull, 0x02b48588ull);
            tex3 = e2 + 0x1160u;
        }
        uint32_t s_arr = m_ldp32(m, prog + 0x68u);
        uint32_t s_loc = (m_ld32(m, prog + 0x60u) > 2u) ? (s_arr + 0x30u) : s_arr;
        c->x[0] = (uint64_t)tex3;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)s_loc;
        c->x[3] = 0xffffffffull;
        c->x[4] = 0ull;
        t40_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02b485c4ull);
    }

    c->x[0] = (uint64_t)(m_ldp32(m, m_ldp32(m, 0x042e8360u)) + 0xf08u);
    c->x[1] = (uint64_t)x19;
    t40_call(c, 0x029db560ull, 0x02b485dcull);

    if ((m_ld8(m, x20 + 0x1du) & 2u) == 0u) {
        uint32_t quad = m_ldp32(m, m_ldp32(m, 0x042e8368u));
        uint32_t cnt  = m_ld32(m, quad + 0x480u);
        if (cnt != 0u) {
            uint32_t mode   = m_ld32(m, quad + 0x464u);
            uint64_t cmdbuf = m_ld64(m, x19 + 0xc0u);
            c->x[0] = (uint64_t)(quad + 0x488u);
            T40_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02b48614ull);
            uint64_t idx_addr = c->x[0];

            c->x[0] = cmdbuf;
            c->x[1] = (uint64_t)mode;
            c->x[2] = (uint64_t)m_ld32(m, quad + 0x460u);
            c->x[3] = (uint64_t)cnt;
            c->x[4] = idx_addr;
            T40_CALL_NVN(c, 0x042e7898u, nvnCommandBufferDrawElements, 0x02b48638ull);
        }
    }

    m_st64(m, x25 + 0x1be0u, 0ull);
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
    c->x[1] = m_ld64(m, x25 + 0x1ce0u);
    t40_call(c, 0x02a08b80ull, 0x02b48650ull);

    c->sp = saved_sp;
}

// 16. 0x02b00000 (115 insns, 0.29% SELF): ModelScene::drawOutlinePass
ACNH_HOT void hle_game_02b00000(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x21 = c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    if (m_ld64(m, x20 + 0x14b8u) == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x730u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    m_st32(m, sp32 + 0x10u, 4u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)(sp32 + 0x10u);
    t40_call_hle(c, hle_game_02b08c20, 0x02b08c20ull, 0x02b00054ull);
    if ((c->x[0] & 1ull) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t outline = m_ldp32(m, x20 + 0x14b8u);
    if (m_ld32(m, outline + 0x18u) != 1u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t rb    = m_ldp32(m, x20 + 0x248u);
    uint32_t vid   = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t r_cap = m_ld32(m, rb + 8u);
    uint32_t r_arr = m_ldp32(m, rb + 0x10u);
    uint32_t r_ent = (r_cap > vid) ? (r_arr + vid * 0x2558u) : r_arr;

    int32_t w = t40_fcvtzs_f32(m_ldf32(m, r_ent + 0x338u) - m_ldf32(m, r_ent + 0x330u));
    int32_t h = t40_fcvtzs_f32(m_ldf32(m, r_ent + 0x33cu) - m_ldf32(m, r_ent + 0x334u));
    c->x[0] = (uint64_t)outline;
    c->x[1] = (uint64_t)(uint32_t)w;
    c->x[2] = (uint64_t)(uint32_t)h;
    c->x[3] = (uint64_t)vid;
    t40_call(c, 0x02b3ec50ull, 0x02b000acull);

    c->x[0] = m_ld64(m, x20 + 0x14b8u);
    c->x[1] = x21;
    c->x[2] = (uint64_t)m_ld8(m, x19 + 8u);
    t40_call(c, 0x02b3ecc0ull, 0x02b000bcull);

    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp32 + 0x10u, str_vt);
    m_st64(m, sp32 + 0x18u, 0x0396d4cbull); // "Model(Outline/ZOnly)"
    m_st32(m, sp32 + 0x28u, 4u);
    m_st32(m, sp32 + 0x00u, 0x42u);
    m_st32(m, sp32 + 0x08u, 0xffffu);
    c->x[0] = (uint64_t)x19;
    c->x[1] = x21;
    c->x[2] = (uint64_t)(sp32 + 0x10u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)(sp32 + 0x28u);
    c->x[5] = 0ull;
    c->x[6] = 1ull;
    c->x[7] = 0ull;
    t40_call_hle(c, hle_game_02b08c70, 0x02b08c70ull, 0x02b00110ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = x21;
    t40_call(c, 0x02adf330ull, 0x02b0011cull);

    c->x[0] = m_ld64(m, x20 + 0x14b8u);
    c->x[1] = x21;
    c->x[2] = (uint64_t)m_ld8(m, x19 + 8u);
    t40_call(c, 0x02b3ede0ull, 0x02b0012cull);

    c->x[0] = m_ld64(m, x20 + 0x14b8u);
    c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
    t40_call(c, 0x02b3ee30ull, 0x02b00138ull);

    t40_inline_02ade800(m, x19, 0x12, c->x[0]);

    m_st64(m, sp32 + 0x10u, str_vt);
    m_st64(m, sp32 + 0x18u, 0x0392c449ull); // "Model(Outline/Opa+AlphaMask)"
    m_st32(m, sp32 + 0x28u, 4u);
    m_st32(m, sp32 + 0x00u, 0x440u);
    m_st32(m, sp32 + 0x08u, 0xffffu);
    c->x[0] = (uint64_t)x19;
    c->x[1] = x21;
    c->x[2] = (uint64_t)(sp32 + 0x10u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)(sp32 + 0x28u);
    c->x[5] = 0ull;
    c->x[6] = 5ull;
    c->x[7] = 0ull;
    t40_call_hle(c, hle_game_02b08c70, 0x02b08c70ull, 0x02b0018cull);

    c->x[0] = m_ld64(m, x20 + 0x14b8u);
    c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
    t40_call(c, 0x02b3ee30ull, 0x02b00198ull);

    c->x[0] = m_ld64(m, x20 + 0x14b8u);
    c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
    t40_call(c, 0x02b3ee10ull, 0x02b001a4ull);

    t40_inline_02ade820(m, x19, 0x12);
    c->sp = saved_sp;
}

// 17. 0x02b08c20 (16 insns, pure leaf!): ModelSceneView::hasDrawListMask
ACNH_HOT void hle_game_02b08c20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t list = m_ldp32(m, (uint32_t)c->x[0] + 0x3e8u);
    if (list == 0u) {
        c->x[0] = 0ull;
        return;
    }
    int32_t  idx = (int32_t)c->x[1];
    uint32_t ent = (uint32_t)((int64_t)list + ((int64_t)idx << 6));
    if ((int32_t)m_ld32(m, ent + 0x3cu) < 1) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t mask = m_ld32(m, (uint32_t)c->x[2]);
    c->x[0] = ((m_ld32(m, ent + 0x1cu) & mask) != 0u) ? 1ull : 0ull;
}

// 18. 0x029f9720 (99 insns, 0.83% INCL): agl::pfx::Bloom::draw
ACNH_HOT void hle_game_029f9720(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    int32_t  w23 = (int32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint64_t x21 = c->x[4];
    uint32_t w25 = (uint32_t)c->x[5];
    uint32_t w24 = (uint32_t)c->x[6];
    float    s9  = t40_v_get_f32(c, 0u);
    float    s8  = t40_v_get_f32(c, 1u);

    if (m_ld8(m, x19 + 0x12d0u) == 0u) return;
    if ((m_ld32(m, x19 + 8u) & (1u << ((uint32_t)w23 & 31u))) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = m_ld64(m, x22 + 0x20u);
    t40_call(c, 0x029d1360ull, 0x029f978cull);

    uint32_t mode = m_ld32(m, x19 + 0x7d0u);
    if (mode == 1u) {
        c->sp   = saved_sp;
        c->x[0] = (uint64_t)(x19 + 0x1458u);
        c->x[1] = x20;
        c->x[2] = (uint64_t)(uint32_t)w23;
        c->x[3] = (uint64_t)x22;
        t40_v_set_f32_zero_hi(c, 0u, s9);
        t40_v_set_f32_zero_hi(c, 1u, s8);
        t40_tailcall(c, 0x029fdb70ull);
        return;
    }
    if (mode != 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t c5b8 = m_ld32(m, x19 + 0x5b8u);
    uint32_t a5c0 = m_ldp32(m, x19 + 0x5c0u);
    uint32_t x26  = (c5b8 > (uint32_t)w23)
                  ? (uint32_t)((int64_t)a5c0 + (int64_t)w23 * 0x6b8LL)
                  : a5c0;
    uint32_t idx  = m_ld32(m, x19 + 0x18u) & (uint32_t)w23;
    uint32_t c5c8 = m_ld32(m, x19 + 0x5c8u);
    uint32_t a5d0 = m_ldp32(m, x19 + 0x5d0u);
    uint32_t p_e  = (c5c8 > idx) ? (uint32_t)((int64_t)a5d0 + ((int64_t)(int32_t)idx << 3)) : a5d0;
    uint64_t ctx8 = m_ld64(m, p_e);

    m_st32(m, sp32 + 0x08u, (uint32_t)w23);
    m_st32(m, sp32 + 0x0cu, 1u);
    m_st64(m, sp32 + 0x10u, (uint64_t)x26);
    m_st64(m, sp32 + 0x18u, ctx8);
    m_st64(m, sp32 + 0x20u, (uint64_t)x22);
    m_stf32(m, sp32 + 0x28u, s9);
    m_stf32(m, sp32 + 0x2cu, s8);

    uint32_t x23_cb = m_ldp32(m, x22 + 0x20u);
    uint32_t h38    = (uint32_t)m_ld16(m, x23_cb + 0x38u);
    uint32_t w_eff  = (h38 > 1u) ? h38 : 1u;
    m_st32(m, sp32 + 0x30u, w_eff);

    int32_t r7880 = (int32_t)t40_inline_029d7880(m, x23_cb + 8u);
    int32_t h3a   = (int32_t)(uint32_t)m_ld16(m, x23_cb + 0x3au);
    m_st32(m, sp32 + 0x34u, (uint32_t)((r7880 > h3a) ? r7880 : h3a));
    m_st8(m,  sp32 + 0x38u, (uint8_t)(w25 & 1u));
    m_st8(m,  sp32 + 0x39u, (uint8_t)(w24 & 1u));

    c->x[0] = (uint64_t)x26;
    c->x[1] = m_ld64(m, x22 + 0x20u) + 8ull;
    t40_call(c, 0x029d9c00ull, 0x029f9834ull);

    c->x[0] = (uint64_t)(x26 + 0xe0u);
    c->x[1] = x21;
    t40_call(c, 0x029d9c00ull, 0x029f9840ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = x20;
    c->x[2] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_029f98b0, 0x029f98b0ull, 0x029f9850ull);

    c->sp = saved_sp;
}

// Helper for exact floor(s0) == 0 check in 0x029f98b0
ACNH_ALWAYS_INLINE int t40_bloom_floor_is_zero(float s0) {
    int32_t  i8  = t40_fcvtzs_f32(s0);
    float    s1  = (float)i8;
    uint32_t ne  = (s0 != s1) ? 1u : 0u;
    // ARM64 `fcmp s0, #0.0; cset lt` (N != V): true for s0 < 0.0f AND NaN (NZCV=0011 -> N=0, V=1)!
    uint32_t lt  = (!(s0 >= 0.0f)) ? 1u : 0u;
    int32_t  adj = ((ne & lt) != 0u) ? -1 : 0;
    return ((uint32_t)i8 + (uint32_t)adj) == 0u;
}

// 19. 0x029f98b0 (204 insns, 0.99% INCL): agl::pfx::Bloom::drawImpl_
ACNH_HOT void hle_game_029f98b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x100ull);
    c->sp = (uint64_t)sp32;

    uint32_t w22  = m_ld32(m, x19);
    uint32_t idx  = m_ld32(m, x21 + 0x18u) & w22;
    uint32_t c5c8 = m_ld32(m, x21 + 0x5c8u);
    uint32_t a5d0 = m_ldp32(m, x21 + 0x5d0u);
    uint32_t off  = (c5c8 > idx) ? (uint32_t)((int64_t)(int32_t)idx << 3) : 0u;
    uint32_t x25  = m_ldp32(m, a5d0 + off);

    int do_blur = 0;
    float s0 = 0.0f;
    if (m_ld8(m, x25 + 0x18u) != 0u || m_ld8(m, x25 + 0x38u) != 0u) {
        s0 = m_ldf32(m, x25 + 0x238u);
        if (s0 > 0.0f) {
            do_blur = 1;
        } else if (m_ld8(m, x25 + 0x118u) != 0u &&
                   m_ld64(m, x25 + 0x548u) != 0ull &&
                   m_ld8(m, x25 + 0x38u) != 0u &&
                   (t40_bloom_floor_is_zero(s0) || m_ld8(m, x25 + 0x198u) != 0u)) {
            do_blur = 1;
        }
    }
    if (!do_blur && m_ld8(m, x25 + 0x98u) != 0u) {
        s0 = m_ldf32(m, x25 + 0x238u);
        if (s0 > 0.0f) {
            do_blur = 1;
        } else if (m_ld8(m, x25 + 0x118u) != 0u &&
                   m_ld64(m, x25 + 0x548u) != 0ull &&
                   m_ld8(m, x25 + 0x38u) != 0u &&
                   (t40_bloom_floor_is_zero(s0) || m_ld8(m, x25 + 0x198u) != 0u)) {
            do_blur = 1;
        }
    }

    if (do_blur) {
        uint32_t x26 = m_ldp32(m, m_ldp32(m, x19 + 0x18u) + 0x20u);
        uint32_t h38 = (uint32_t)m_ld16(m, x26 + 0x38u);
        uint32_t w23 = (uint32_t)m_ld16(m, x26 + 0xa0u);
        uint32_t w24 = (h38 > 1u) ? h38 : 1u;
        int32_t  r78 = (int32_t)t40_inline_029d7880(m, x26 + 8u);
        int32_t  h3a = (int32_t)(uint32_t)m_ld16(m, x26 + 0x3au);

        c->x[0] = (uint64_t)x21;
        c->x[1] = x20;
        c->x[2] = (uint64_t)w22;
        c->x[3] = (uint64_t)w23;
        c->x[4] = (uint64_t)w24;
        c->x[5] = (uint64_t)(uint32_t)((r78 > h3a) ? r78 : h3a);
        t40_call(c, 0x029f9370ull, 0x029f99b8ull);

        if (m_ld8(m, x25 + 0x18u) != 0u && m_ld8(m, x25 + 0x58u) != 0u &&
            m_ldf32(m, x25 + 0x238u) > 0.0f) {
            m_st32(m, x19 + 4u, 2u);
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20;
            c->x[2] = (uint64_t)x19;
            t40_call(c, 0x029f9d50ull, 0x029f99ecull);
        }

        m_st32(m, x19 + 4u, 1u);
        c->x[0] = (uint64_t)x21;
        c->x[1] = x20;
        c->x[2] = (uint64_t)x19;
        t40_call(c, 0x029fa3d0ull, 0x029f9a04ull);

        if (m_ld32(m, x21 + 0x8c0u) == 2u) {
            uint32_t vp_va = sp32 + 0x88u; // x29 - 0x68 = (sp32 + 0xf0) - 0x68
            c->x[0] = (uint64_t)vp_va;
            c->x[1] = m_ld64(m, x19 + 0x18u);
            t40_call(c, 0x029a9880ull, 0x029f9a1cull);

            uint64_t rb_va = m_ld64(m, x19 + 0x18u);
            c->x[0] = rb_va;
            c->x[1] = x20;
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q11 Cut #3: Inlined 0x029a6140: vtable[+0x38](rb, ctx)
            {
                uint64_t vfn38 = m_ld64(m, m_ldp32(m, (uint32_t)rb_va) + 0x38u);
                t40_call(c, vfn38, 0x029f9a28ull);
            }
#else
            t40_call(c, 0x029a6140ull, 0x029f9a28ull);
#endif

            c->x[0] = (uint64_t)vp_va;
            c->x[1] = x20;
            c->x[2] = m_ld64(m, x19 + 0x18u);
            t40_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x029f9a38ull);

            c->x[0] = (uint64_t)(sp32 + 0x10u);
            t40_call(c, 0x029a62e0ull, 0x029f9a40ull);

            m_st32(m, sp32 + 0x2cu, m_ld32(m, sp32 + 0x2cu) | 0xfu);
            m_st16(m, sp32 + 0x10u, 0u);
            m_st32(m, sp32 + 0x14u, m_ld32(m, sp32 + 0x14u) & 0xfffffffeu);

            c->x[0] = (uint64_t)(sp32 + 0x10u);
            c->x[1] = x20;
            t40_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x029f9a68ull);

            uint32_t p8  = m_ldp32(m, x19 + 8u);
            uint32_t p9  = m_ldp32(m, x19 + 0x10u);
            float    val = m_ldf32(m, p9 + 0x238u) + (-1.0f);
            uint32_t gv  = m_ldp32(m, 0x042e8bf8u);
            float    g1  = m_ldf32(m, gv);
            float    g2  = m_ldf32(m, gv + 4u);
            m_stf32(m, sp32 + 0x08u, g1 + g1);
            m_stf32(m, sp32 + 0x0cu, g2 + g2);

            c->x[0] = x20;
            c->x[1] = (uint64_t)(p8 + 0x328u);
            c->x[2] = (uint64_t)vp_va;
            c->x[3] = (uint64_t)(sp32 + 8u);
            c->x[4] = m_ld64(m, 0x042d1748u);
            t40_v_set_f32_zero_hi(c, 0u, val);
            t40_call(c, 0x02a09f00ull, 0x029f9aacull);
        } else {
            m_st32(m, x19 + 4u, 3u);
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20;
            c->x[2] = (uint64_t)x19;
            t40_call(c, 0x029fb010ull, 0x029f9b14ull);
        }

        int32_t  vi    = (int32_t)m_ld32(m, x19);
        uint32_t c5b8  = m_ld32(m, x21 + 0x5b8u);
        uint32_t a5c0  = m_ldp32(m, x21 + 0x5c0u);
        uint32_t x23   = (c5b8 > (uint32_t)vi)
                       ? (uint32_t)((int64_t)a5c0 + (int64_t)vi * 0x6b8LL)
                       : a5c0;
        uint64_t alloc = m_ld64(m, m_ldp32(m, 0x042e70c0u));
        static const uint32_t s_tex_offs[3] = { 0x320u, 0x408u, 0x4f0u };
        for (int k = 0; k < 3; k++) {
            uint64_t t = m_ld64(m, x23 + s_tex_offs[k]);
            if (t != 0ull) {
                c->x[0] = alloc;
                c->x[1] = t;
                t40_call(c, 0x02a08b80ull, 0x029f9b4cull + (uint64_t)k * 0x14ull);
                m_st64(m, x23 + s_tex_offs[k], 0ull);
            }
        }
    }

    if (m_ld8(m, x25 + 0x78u) != 0u) {
        uint8_t b98 = m_ld8(m, x25 + 0x98u);
        int do_comp = 1;
        if (b98 != 0u && m_ld8(m, x25 + 0xb8u) == 0u &&
            m_ld32(m, x25 + 0x380u) == 0u &&
            !(m_ldf32(m, x25 + 0x238u) <= 0.0f)) {
            do_comp = 0;
        }
        if (do_comp) {
            m_st32(m, x19 + 4u, 4u);
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20;
            c->x[2] = (uint64_t)x19;
            t40_call(c, 0x029fb410ull, 0x029f9ba8ull);
        }
    }

    c->sp = saved_sp;
}

// 20. 0x02a09740 (293 insns, 0.25% SELF, 12 callers!): agl::utl::DevTools::drawTextureTexCoord
ACNH_HOT void hle_game_02a09740(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t x24 = (uint32_t)c->x[3];
    uint32_t x22 = (uint32_t)c->x[4];
    uint32_t x23 = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp = (uint64_t)sp32;

    uint32_t h30a = (uint32_t)m_ld16(m, x21 + 0x30u);
    float s8 = (float)((h30a > 1u) ? h30a : 1u);
    int32_t r78a = (int32_t)t40_inline_029d7880(m, x21);
    int32_t h32a = (int32_t)(uint32_t)m_ld16(m, x21 + 0x32u);
    float s9 = (float)(uint32_t)((r78a > h32a) ? r78a : h32a);

    uint32_t h30b = (uint32_t)m_ld16(m, x21 + 0x30u);
    float s11 = 1.0f / (float)((h30b > 1u) ? h30b : 1u);
    int32_t r78b = (int32_t)t40_inline_029d7880(m, x21);
    int32_t h32b = (int32_t)(uint32_t)m_ld16(m, x21 + 0x32u);
    float s0_inv = 1.0f / (float)(uint32_t)((r78b > h32b) ? r78b : h32b);

    m_stf32(m, sp32 + 0x70u, s8);
    m_stf32(m, sp32 + 0x74u, s9);
    m_stf32(m, sp32 + 0x78u, s11);
    m_stf32(m, sp32 + 0x7cu, s0_inv);

    // Uniform bind 1: texSize/invTexSize
    t40_shader_lock_sync(c, x20, 0x02a0980cull, 0x02a09848ull);
    {
        uint32_t u_arr = m_ldp32(m, x20 + 0x38u);
        uint32_t u_loc = (m_ld32(m, x20 + 0x30u) > 1u) ? (u_arr + 0x18u) : u_arr;
        if (m_ld32(m, u_loc) != 0xffffffffu) {
            c->x[0] = (uint64_t)u_loc;
            c->x[1] = (uint64_t)x19;
            c->x[2] = 4ull;
            c->x[3] = (uint64_t)(sp32 + 0x70u);
            t40_call(c, 0x029d1e10ull, 0x02a0988cull);
        }
    }

    c->x[0] = (uint64_t)(sp32 + 0x70u);
    c->x[1] = (uint64_t)x24;
    t40_v_set_f32_zero_hi(c, 0u, 0.0f);
    t40_v_set_f32_zero_hi(c, 1u, 1.0f);
    t40_call(c, 0x029a7620ull, 0x02a098a0ull);

    float vp0 = m_ldf32(m, x24 + 0x08u);
    float vp1 = m_ldf32(m, x24 + 0x0cu);
    float vp2 = m_ldf32(m, x24 + 0x10u);
    float vp3 = m_ldf32(m, x24 + 0x14u);
    float mid_y = (vp1 + vp3) * 0.5f;
    float mid_x = (vp0 + vp2) * 0.5f;
    float half_y = mid_y - vp1;
    float half_x = mid_x - vp0;
    float pos_x = m_ldf32(m, x23 + 0x0u);
    float pos_y = m_ldf32(m, x23 + 0x4u);
    float off_y = pos_y - half_y;
    float off_x = pos_x - half_x;

    float sc_x0 = m_ldf32(m, x22 + 0x0u);
    float sc_y0 = m_ldf32(m, x22 + 0x4u);
    uint32_t w30c = (uint32_t)m_ld16(m, x21 + 0x30u);
    float sx = sc_x0 * (float)((w30c > 1u) ? w30c : 1u);
    int32_t r78c = (int32_t)t40_inline_029d7880(m, x21);
    int32_t h32c = (int32_t)(uint32_t)m_ld16(m, x21 + 0x32u);
    float sy = sc_y0 * (float)(uint32_t)((r78c > h32c) ? r78c : h32c);

    uint32_t w30d = (uint32_t)m_ld16(m, x21 + 0x30u);
    float sc_x1 = m_ldf32(m, x22 + 0x0u);
    float sc_y1 = m_ldf32(m, x22 + 0x4u);
    float tx = off_x + ((sc_x1 * (float)((w30d > 1u) ? w30d : 1u)) * 0.5f);
    int32_t r78d = (int32_t)t40_inline_029d7880(m, x21);
    int32_t h32d = (int32_t)(uint32_t)m_ld16(m, x21 + 0x32u);
    float ty = t40_fneg_s(off_y + ((sc_y1 * (float)(uint32_t)((r78d > h32d) ? r78d : h32d)) * 0.5f));

    float q18[4] = { sx,   0.0f, 0.0f, tx };
    float q20[4] = { 0.0f, sy,   0.0f, ty };
    t40_st_f4(m, sp32 + 0x20u, q18);
    t40_st_f4(m, sp32 + 0x10u, q20);
    m_stf32(m, sp32 + 0x00u, tx);

    c->x[0] = (uint64_t)(sp32 + 0x70u);
    t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02a09990ull);
    uint32_t proj_va = (uint32_t)c->x[0];

    float pm[4][4];
    for (int r = 0; r < 4; r++) {
        t40_ld_f4(m, proj_va + (uint32_t)(r << 4), pm[r]);
    }
    for (int r = 0; r < 4; r++) {
        float out[4];
        for (int k = 0; k < 4; k++) {
            float acc = fmaf(0.0f, pm[r][2], fmaf(q20[k], pm[r][1], q18[k] * pm[r][0]));
            float base_k = (k == 3) ? pm[r][3] : 0.0f;
            out[k] = base_k + acc;
        }
        t40_st_f4(m, sp32 + 0x30u + (uint32_t)(r << 4), out);
    }

    // Sampler bind 0
    t40_shader_lock_sync(c, x20, 0x02a09a3cull, 0x02a09a78ull);
    c->x[0] = (uint64_t)x21;
    c->x[1] = (uint64_t)x19;
    c->x[2] = m_ld64(m, x20 + 0x68u);
    c->x[3] = 0xffffffffull;
    c->x[4] = 0ull;
    t40_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x02a09aa4ull);

    // Uniform bind 0: MVP matrix (16 floats @ sp+0x30)
    t40_shader_lock_sync(c, x20, 0x02a09ac8ull, 0x02a09b04ull);
    {
        uint32_t u0 = m_ldp32(m, x20 + 0x38u);
        if (m_ld32(m, u0) != 0xffffffffu) {
            c->x[0] = (uint64_t)u0;
            c->x[1] = (uint64_t)x19;
            c->x[2] = 0x10ull;
            c->x[3] = (uint64_t)(sp32 + 0x30u);
            t40_call(c, 0x029d1e10ull, 0x02a09b38ull);
        }
    }

    c->x[0] = (uint64_t)(m_ldp32(m, m_ldp32(m, 0x042e8360u)) + 0xd28u);
    c->x[1] = (uint64_t)x19;
    t40_call(c, 0x029db560ull, 0x02a09b50ull);

    {
        uint32_t quad = m_ldp32(m, m_ldp32(m, 0x042e8368u));
        uint32_t cnt  = m_ld32(m, quad + 0x1f8u);
        if (cnt != 0u) {
            uint32_t mode   = m_ld32(m, quad + 0x1dcu);
            uint64_t cmdbuf = m_ld64(m, x19 + 0xc0u);
            c->x[0] = (uint64_t)(quad + 0x200u);
            T40_CALL_NVN(c, 0x042e7890u, nvnBufferGetAddress, 0x02a09b80ull);
            uint64_t idx_addr = c->x[0];

            c->x[0] = cmdbuf;
            c->x[1] = (uint64_t)mode;
            c->x[2] = (uint64_t)m_ld32(m, quad + 0x1d8u);
            c->x[3] = (uint64_t)cnt;
            c->x[4] = idx_addr;
            T40_CALL_NVN(c, 0x042e7898u, nvnCommandBufferDrawElements, 0x02a09ba4ull);
        }
    }

    c->x[0] = (uint64_t)(sp32 + 0x70u);
    t40_call(c, 0x029a6c50ull, 0x02a09bacull);

    c->sp = saved_sp;
}

// Helper for exact 4x4*3x4 + NDC->UV bias-scale matrix computation in 0x016654f0
static void t40_016654f0_pv_bias(uint8_t *m, uint32_t dst_va, uint32_t p_va, uint32_t v_va) {
    float p[4][4], v[3][4];
    for (int r = 0; r < 4; r++) t40_ld_f4(m, p_va + (uint32_t)(r << 4), p[r]);
    for (int r = 0; r < 3; r++) t40_ld_f4(m, v_va + (uint32_t)(r << 4), v[r]);

    float pv[4][4];
    for (int r = 0; r < 4; r++) {
        for (int k = 0; k < 4; k++) {
            float acc = fmaf(v[2][k], p[r][2], fmaf(v[1][k], p[r][1], v[0][k] * p[r][0]));
            float b   = (k == 3) ? p[r][3] : 0.0f;
            pv[r][k]  = b + acc;
        }
    }
    // Exact ARM64 fmul/fmla/fadd sequence with 0.0f, 0.5f, -0.5f for 0-ULP parity
    float o0[4], o1[4], o2[4], o3[4];
    for (int k = 0; k < 4; k++) {
        float t0 = pv[0][k] * 0.5f;
        float tz = pv[0][k] * 0.0f;
        t0 = fmaf(0.0f, pv[1][k], t0);
        float t1 = fmaf(-0.5f, pv[1][k], tz);
        float t3 = fmaf(0.0f, pv[1][k], tz);
        t0 = fmaf(0.0f, pv[2][k], t0);
        t1 = fmaf(0.0f, pv[2][k], t1);
        float t2 = fmaf(0.5f, pv[2][k], t3);
        t3 = fmaf(0.0f, pv[2][k], t3);
        o0[k] = fmaf(0.5f, pv[3][k], t0);
        o1[k] = fmaf(0.5f, pv[3][k], t1);
        o2[k] = fmaf(0.5f, pv[3][k], t2);
        o3[k] = pv[3][k] + t3;
    }
    t40_st_f4(m, dst_va + 0x00u, o0);
    t40_st_f4(m, dst_va + 0x10u, o1);
    t40_st_f4(m, dst_va + 0x20u, o2);
    t40_st_f4(m, dst_va + 0x30u, o3);
}

// 21. 0x016654f0 (379 insns, 0.34% SELF): WorldField shadow/water draw pass
ACNH_HOT void hle_game_016654f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint64_t x1_arg = c->x[1];
    uint32_t x19 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1b0ull);
    c->sp = (uint64_t)sp32;

    uint32_t x25 = m_ldp32(m, m_ldp32(m, x21 + 0x280u) + 8u);
    m_st64(m, sp32 + 0x128u, x1_arg); // x29 - 0x78

    c->x[0] = m_ld64(m, x21 + 0x6f8u);
    t40_call(c, 0x02ae3d80ull, 0x0166553cull);

    uint32_t x20_dl = m_ldp32(m, x19 + 0x3e8u);
    int32_t  w22    = (int32_t)m_ld32(m, x20_dl + 0x3cu);
    if (w22 >= 1) {
        uint32_t n = (uint32_t)w22;
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t x26 = m_ldp32(m, m_ldp32(m, x20_dl + 0x28u) + (i << 3));
            if ((m_ld8(m, x26 + 0xau) & 0x80u) == 0u) continue;
            c->x[0] = m_ld64(m, m_ldp32(m, x26) + 8u);
            t40_call(c, 0x0175e250ull, 0x0166556cull);
            uint32_t res = (uint32_t)c->x[0];
            if (res == 0u) continue;
            uint32_t h16 = (uint32_t)m_ld16(m, m_ldp32(m, x26) + 0x16u);
            if ((m_ld32(m, m_ldp32(m, res + 0x10u) + (h16 << 2)) & 0x2000u) != 0u) continue;
            uint32_t lst = m_ldp32(m, x21 + 0x6f8u);
            uint32_t arr = m_ldp32(m, lst + 0x30u);
            int32_t  slot = (int32_t)t40_atomic_fetch_add32(c, lst + 0x3cu, 1u);
            m_st64(m, (uint32_t)((int64_t)arr + ((int64_t)slot << 3)), (uint64_t)x26);
        }
    }

    c->x[0] = m_ld64(m, x21 + 0x6f8u);
    t40_call_hle(c, hle_game_02ae3d90, 0x02ae3d90ull, 0x016655bcull);

    uint32_t x22_p = x25 + 0x1c8u;
    uint32_t x26_id = m_ldp32(m, 0x042d17b0u);
    uint32_t x20_vt = m_ldp32(m, 0x042d5cc8u);
    uint32_t x27_up = m_ldp32(m, 0x042d4a50u);
    uint64_t cam_fn = m_ld64(m, x20_vt + 0x30u);

    // Camera pass 1
    c->x[0] = (uint64_t)x22_p;
    t40_call(c, m_ld64(m, m_ldp32(m, x22_p) + 0xf0u), 0x016655d0ull);
    uint32_t pos_va = (uint32_t)c->x[0];
    uint32_t px = m_ld32(m, pos_va + 0u), py = m_ld32(m, pos_va + 4u), pz = m_ld32(m, pos_va + 8u);
    float s10 = t40_u32_to_f32(px);
    float s11 = t40_u32_to_f32(pz);

    m_st64(m, sp32 + 0xb8u, (uint64_t)(x20_vt + 0x10u));
    memcpy(m + sp32 + 0xc0u, m + x26_id, 0x30u);
    m_st32(m, sp32 + 0xf0u, px); m_st32(m, sp32 + 0xf4u, py);
    m_st32(m, sp32 + 0xf8u, pz); m_st32(m, sp32 + 0xfcu, px);
    m_st32(m, sp32 + 0x100u, 0u); m_st32(m, sp32 + 0x104u, pz);
    {
        float ux = m_ldf32(m, x27_up + 0u), uy = m_ldf32(m, x27_up + 4u), uz = m_ldf32(m, x27_up + 8u);
        float nx = t40_fneg_s(ux), ny = t40_fneg_s(uy), nz = t40_fneg_s(uz);
        float sq = (ux * ux + uy * uy) + uz * uz;
        m_stf32(m, sp32 + 0x108u, nx);
        m_stf32(m, sp32 + 0x10cu, ny);
        m_stf32(m, sp32 + 0x110u, nz);
        float len = t40_sqrtf_exact(c, sq, 0x01665abcu);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            m_stf32(m, sp32 + 0x108u, inv * nx);
            m_stf32(m, sp32 + 0x10cu, inv * ny);
            m_stf32(m, sp32 + 0x110u, inv * nz);
        }
    }
    c->x[0] = (uint64_t)(sp32 + 0xb8u);
    c->x[1] = (uint64_t)(sp32 + 0xc0u);
    t40_call(c, cam_fn, 0x016656a4ull);

    uint32_t x23_v = m_ldp32(m, x19 + 0x18u);
    memcpy(m + x23_v + 0x69a0u, m + sp32 + 0xc0u, 0x30u);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_v_set_f32_zero_hi(c, 0u, 1.0f);
    t40_v_set_f32_zero_hi(c, 1u, 200.0f);
    t40_v_set_f32_zero_hi(c, 2u, s11);
    t40_v_set_f32_zero_hi(c, 3u, t40_fneg_s(s11));
    t40_v_set_f32_zero_hi(c, 4u, t40_fneg_s(s10));
    t40_v_set_f32_zero_hi(c, 5u, s10);
    t40_call(c, 0x029a75a0ull, 0x016656ecull);

    uint32_t x28_v = m_ldp32(m, x19 + 0x18u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x016656f8ull);
    uint32_t p1_va = (uint32_t)c->x[0];
    memcpy(m + x28_v + 0x6a60u, m + p1_va, 0x40u);
    t40_016654f0_pv_bias(m, x21 + 0x740u, p1_va, x23_v + 0x69a0u);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
    c->x[1] = 0ull;
    t40_call(c, 0x01795ae0ull, 0x01665800ull);
    memcpy(m + (uint32_t)c->x[0] + 0x59cu, m + x21 + 0x740u, 0x40u);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call(c, 0x029a6c50ull, 0x01665838ull);
    c->x[0] = (uint64_t)(sp32 + 0xb8u);
    t40_call(c, 0x029a4dd0ull, 0x01665840ull);

    // Camera pass 2
    c->x[0] = (uint64_t)x22_p;
    t40_call(c, m_ld64(m, m_ldp32(m, x22_p) + 0xf0u), 0x01665850ull);
    uint32_t pos2 = (uint32_t)c->x[0];
    uint32_t p2x = m_ld32(m, pos2 + 0u), p2y = m_ld32(m, pos2 + 4u), p2z = m_ld32(m, pos2 + 8u);
    m_st64(m, sp32 + 0xb8u, (uint64_t)(m_ldp32(m, 0x042d5cc8u) + 0x10u));
    memcpy(m + sp32 + 0xc0u, m + x26_id, 0x30u);
    m_st32(m, sp32 + 0xf0u, p2x); m_st32(m, sp32 + 0xf4u, p2y);
    m_st32(m, sp32 + 0xf8u, p2z); m_st32(m, sp32 + 0xfcu, p2x);
    m_st32(m, sp32 + 0x100u, 0u); m_st32(m, sp32 + 0x104u, p2z);
    {
        float ux = m_ldf32(m, x27_up + 0u), uy = m_ldf32(m, x27_up + 4u), uz = m_ldf32(m, x27_up + 8u);
        float nx = t40_fneg_s(ux), ny = t40_fneg_s(uy), nz = t40_fneg_s(uz);
        float sq = (ux * ux + uy * uy) + uz * uz;
        m_stf32(m, sp32 + 0x108u, nx);
        m_stf32(m, sp32 + 0x10cu, ny);
        m_stf32(m, sp32 + 0x110u, nz);
        float len = t40_sqrtf_exact(c, sq, 0x01665ad0ull);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            m_stf32(m, sp32 + 0x108u, inv * nx);
            m_stf32(m, sp32 + 0x10cu, inv * ny);
            m_stf32(m, sp32 + 0x110u, inv * nz);
        }
    }
    c->x[0] = (uint64_t)(sp32 + 0xb8u);
    c->x[1] = (uint64_t)(sp32 + 0xc0u);
    t40_call(c, cam_fn, 0x01665908ull);

    uint32_t x20_v2 = m_ldp32(m, x19 + 0x18u);
    memcpy(m + x20_v2 + 0x6590u, m + sp32 + 0xc0u, 0x30u);

    c->x[0] = (uint64_t)(x25 + 0x190u);
    t40_call(c, m_ld64(m, m_ldp32(m, x25 + 0x190u) + 0xf0u), 0x01665934ull);
    float s5_w = m_ldf32(m, (uint32_t)c->x[0] + 0u);
    float s2_h = m_ldf32(m, (uint32_t)c->x[0] + 4u);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_v_set_f32_zero_hi(c, 0u, 1.0f);
    t40_v_set_f32_zero_hi(c, 1u, 200.0f);
    t40_v_set_f32_zero_hi(c, 2u, s2_h);
    t40_v_set_f32_zero_hi(c, 3u, t40_fneg_s(s2_h));
    t40_v_set_f32_zero_hi(c, 4u, t40_fneg_s(s5_w));
    t40_v_set_f32_zero_hi(c, 5u, s5_w);
    t40_call(c, 0x029a75a0ull, 0x01665950ull);

    uint32_t x22_v2 = m_ldp32(m, x19 + 0x18u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x0166595cull);
    uint32_t p2_va = (uint32_t)c->x[0];
    memcpy(m + x22_v2 + 0x6650u, m + p2_va, 0x40u);
    t40_016654f0_pv_bias(m, x21 + 0x700u, p2_va, x20_v2 + 0x6590u);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call(c, 0x029a6c50ull, 0x01665a5cull);
    c->x[0] = (uint64_t)(sp32 + 0xb8u);
    t40_call(c, 0x029a4dd0ull, 0x01665a64ull);

    uint64_t x20_saved = m_ld64(m, sp32 + 0x128u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M (M3.5) + Wave Q8 (Cut B1): Dirty-check gate for FieldUnitMap (0x01665ae0, 384x384)
    // & FieldUnitUIMap (0x01665d60, 320x320).
    // Both write persistent (non-aliased) top-down island textures (x21+0x298 & x21->0x798[idx*0xa0]).
    // ALL matrix/env updates above ran unconditionally every frame; gate only redundant offscreen
    // RT redraws:
    //   - Hash ONLY 0x800000-flagged item pointers + count of matching 0x800000 items + PV-bias
    //     matrix (+0x740) + dimensions (+0x6e8/+0x6ec) (removed frustum-culled dl_main total count
    //     & +0x1c flags that broke dirty-check on every camera move!).
    //   - Latch valid after 2 settled initial renders even when g140 < 2 (Flyover & CharaMake),
    //     resetting cleanly on stage (g140), WorldField pointer (x21), or PV-bias/dims change.
    //   - Staggered safety cadences: 120f (FieldUnitMap) & 180f (FieldUnitUIMap), never same-frame;
    //     during Flyover / CharaMake / cutscenes when ui_dirty==0 && h_ui==s_fui_hash, skip
    //     periodic FieldUnitUIMap safety refresh completely!
    {
        uint32_t g0780_ptr = m_ldp32(m, 0x042d0780u);
        uint32_t g0780     = (g0780_ptr != 0u) ? m_ldp32(m, g0780_ptr) : 0u;
        int32_t  g140      = (g0780 != 0u) ? (int32_t)m_ld32(m, g0780 + 0x140u) : 0;

        bool in_ev = false;
        {
            uint32_t efm_slot = m_ldp32(m, 0x042d3d98u);
            if (efm_slot >= 0x03200000u &&
                (g_guest_arena_size == 0u ||
                 (uint64_t)(efm_slot - 0x03200000u) + 8ull <= (uint64_t)g_guest_arena_size)) {
                uint32_t efm = m_ldp32(m, efm_slot);
                if (efm >= 0x03200000u &&
                    (g_guest_arena_size == 0u ||
                     (uint64_t)(efm - 0x03200000u) + 0x1da8ull <= (uint64_t)g_guest_arena_size) &&
                    m_ld64(m, efm + 0x1da0u) != 0ull) {
                    in_ev = true;
                }
            }
        }

        // Wave W.1 Eng W1.5: Detect cDeparture scene ([*[0x042ffe30] + 0x38] == 0x85721acf)
        // safely within guest arena bounds.
        bool is_departure = false;
        {
            if (t40_va_ok(0x042ffe30ull, 8ull)) {
                uint64_t stg_mgr = m_ld64(m, 0x042ffe30u);
                if (t40_va_ok(stg_mgr, 0x40ull)) {
                    is_departure = (m_ld32(m, (uint32_t)stg_mgr + 0x38u) == 0x85721acfu);
                }
            }
        }

        // Hash FieldUnitMap inputs: x21, w/h (+0x6e8/+0x6ec), 64B PV-bias (+0x740),
        // and ONLY 0x800000-flagged item pointers + count of matching 0x800000 items.
        uint64_t h_map_mtx = 0xcbf29ce484222325ull;
        h_map_mtx ^= (uint64_t)x21;
        h_map_mtx *= 0x100000001b3ull;
        h_map_mtx ^= m_ld64(m, x21 + 0x6e8u);
        h_map_mtx *= 0x100000001b3ull;
        for (uint32_t o = 0u; o < 0x40u; o += 8u) {
            h_map_mtx ^= m_ld64(m, x21 + 0x740u + o);
            h_map_mtx *= 0x100000001b3ull;
        }
        uint64_t h_map        = h_map_mtx;
        uint32_t dl_main      = m_ldp32(m, x19 + 0x3e8u);
        uint32_t cnt_m        = (dl_main != 0u) ? m_ld32(m, dl_main + 0x3cu) : 0u;
        uint32_t m_arr        = (dl_main != 0u) ? m_ldp32(m, dl_main + 0x28u) : 0u;
        uint32_t match_m      = 0u;
        bool     map_overflow = (cnt_m > 4096u);
        if (m_arr != 0u && !map_overflow) {
            for (uint32_t i = 0u; i < cnt_m; i++) {
                uint32_t it = m_ldp32(m, m_arr + (i << 3));
                if (it != 0u && (m_ld32(m, it + 8u) & 0x800000u) != 0u) {
                    h_map ^= (uint64_t)it;
                    h_map *= 0x100000001b3ull;
                    match_m++;
                }
            }
        }
        h_map ^= (uint64_t)match_m;
        h_map *= 0x100000001b3ull;

        static uint64_t s_fum_hash      = 0ull;
        static uint64_t s_fum_mtx_hash  = 0ull;
        static uint32_t s_fum_skip      = 0u;
        static uint32_t s_fum_valid     = 0u;
        static int32_t  s_fum_last_g140 = 0;
        static uint32_t s_fum_last_x21  = 0u;
        static uint32_t s_fum_epoch     = 0u;

        uint32_t cur_heap_epoch = rt_heap_destroy_epoch();
        bool fum_reset = (s_fum_valid == 0u) ||
                         (!is_departure && (cur_heap_epoch != s_fum_epoch)) ||
                         (g140 != s_fum_last_g140) ||
                         (x21 != s_fum_last_x21) || (h_map_mtx != s_fum_mtx_hash);
        if (fum_reset) {
            s_fum_valid    = 0u;
            s_fum_last_x21 = 0u;
        }
        bool need_map = is_departure
            ? (s_fum_valid == 0u)
            : (map_overflow || (s_fum_valid < 2u) || (h_map != s_fum_hash) ||
               (s_fum_skip >= 120u));
        if (need_map) {
            bool hash_changed = fum_reset || (h_map != s_fum_hash);
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20_saved;
            c->x[3] = (uint64_t)x19;
            t40_call(c, 0x01665ae0ull, 0x01665a78ull);
            s_fum_hash      = h_map;
            s_fum_mtx_hash  = h_map_mtx;
            s_fum_last_g140 = g140;
            s_fum_last_x21  = x21;
            s_fum_epoch     = cur_heap_epoch;
            s_fum_skip      = 0u;
            if (s_fum_valid < 2u) {
                s_fum_valid = hash_changed ? 1u : (s_fum_valid + 1u);
            }
        } else {
            s_fum_skip++;
        }

        // Hash FieldUnitUIMap inputs (x21, idx +0x7a0, dirty byte x21->0x788[idx], w/h +0x6f0/+0x6f4,
        // 64B PV-bias +0x700, and filtered list x21->0x6f8)
        uint32_t ui_idx = m_ld32(m, x21 + 0x7a0u);
        uint32_t ui_cap = m_ld32(m, x21 + 0x780u);
        uint32_t ui_arr = m_ldp32(m, x21 + 0x788u);
        uint8_t  ui_dirty = (ui_arr != 0u) ? m_ld8(m, ui_arr + ((ui_cap > ui_idx) ? ui_idx : 0u)) : 1u;

        uint64_t h_ui_mtx = 0xcbf29ce484222325ull;
        h_ui_mtx ^= (uint64_t)x21 | ((uint64_t)ui_idx << 32);
        h_ui_mtx *= 0x100000001b3ull;
        h_ui_mtx ^= m_ld64(m, x21 + 0x6f0u);
        h_ui_mtx *= 0x100000001b3ull;
        for (uint32_t o = 0u; o < 0x40u; o += 8u) {
            h_ui_mtx ^= m_ld64(m, x21 + 0x700u + o);
            h_ui_mtx *= 0x100000001b3ull;
        }
        uint64_t h_ui        = h_ui_mtx;
        uint32_t lst6f8      = m_ldp32(m, x21 + 0x6f8u);
        uint32_t cnt_u       = (lst6f8 != 0u) ? m_ld32(m, lst6f8 + 0x3cu) : 0u;
        uint32_t u_arr       = (lst6f8 != 0u) ? m_ldp32(m, lst6f8 + 0x28u) : 0u;
        bool     ui_overflow = (cnt_u > 4096u);
        h_ui ^= (uint64_t)cnt_u;
        h_ui *= 0x100000001b3ull;
        if (u_arr != 0u && !ui_overflow) {
            for (uint32_t i = 0u; i < cnt_u; i++) {
                h_ui ^= m_ld64(m, u_arr + (i << 3));
                h_ui *= 0x100000001b3ull;
            }
        }

        static uint64_t s_fui_hash      = 0ull;
        static uint64_t s_fui_mtx_hash  = 0ull;
        static uint32_t s_fui_skip      = 0u;
        static uint32_t s_fui_valid     = 0u;
        static int32_t  s_fui_last_g140 = 0;
        static uint32_t s_fui_last_x21  = 0u;
        static uint32_t s_fui_epoch     = 0u;
        static uint32_t s_fui_tile_seq  = 0u;

        uint32_t cur_tile_seq = __atomic_load_n(&g_t51_ui_map_tile_seq, __ATOMIC_ACQUIRE);
        bool fui_reset = (s_fui_valid == 0u) ||
                         (!is_departure && (cur_heap_epoch != s_fui_epoch)) ||
                         (g140 != s_fui_last_g140) ||
                         (x21 != s_fui_last_x21) || (h_ui_mtx != s_fui_mtx_hash);
        if (fui_reset) {
            s_fui_valid    = 0u;
            s_fui_last_x21 = 0u;
        }
        bool no_ui_safety  = (g140 < 2) || in_ev;
        bool ui_safety_due = !no_ui_safety && !need_map && (s_fui_skip >= 180u);
        bool need_ui       = is_departure
            ? (ui_overflow || (ui_dirty != 0u) || (cur_tile_seq != s_fui_tile_seq) ||
               (s_fui_valid == 0u) || (h_ui != s_fui_hash) || (cnt_u != 0u))
            : (ui_overflow || (ui_dirty != 0u) || (cur_tile_seq != s_fui_tile_seq) ||
               (s_fui_valid < 2u) || (h_ui != s_fui_hash) || ui_safety_due);
        if (need_ui) {
            bool hash_changed = fui_reset || (h_ui != s_fui_hash);
            c->x[0] = (uint64_t)x21;
            c->x[1] = x20_saved;
            c->x[3] = (uint64_t)x19;
            t40_call(c, 0x01665d60ull, 0x01665a88ull);
            s_fui_hash      = h_ui;
            s_fui_mtx_hash  = h_ui_mtx;
            s_fui_last_g140 = g140;
            s_fui_last_x21  = x21;
            s_fui_epoch     = cur_heap_epoch;
            s_fui_tile_seq  = cur_tile_seq;
            s_fui_skip      = 0u;
            if (s_fui_valid < 2u) {
                s_fui_valid = hash_changed ? 1u : (s_fui_valid + 1u);
            }
        } else if (!no_ui_safety && s_fui_skip < 180u) {
            s_fui_skip++;
        }
    }
#else
    c->x[0] = (uint64_t)x21;
    c->x[1] = x20_saved;
    c->x[3] = (uint64_t)x19;
    t40_call(c, 0x01665ae0ull, 0x01665a78ull);

    c->x[0] = (uint64_t)x21;
    c->x[1] = x20_saved;
    c->x[3] = (uint64_t)x19;
    t40_call(c, 0x01665d60ull, 0x01665a88ull);
#endif

    c->sp = saved_sp;
}

// 22. 0x0166c2a0 (240 insns, 0.21% SELF): WorldField reflection/minimap matrix update
ACNH_HOT void hle_game_0166c2a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x210ull);
    uint32_t fp32     = (uint32_t)(saved_sp - 0x10ull); // x29 = saved_sp - 0x80 + 0x70
    c->sp = (uint64_t)sp32;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
    c->x[1] = 0ull;
    t40_call(c, 0x01795ae0ull, 0x0166c2e0ull);
    uint32_t x20 = (uint32_t)c->x[0];

    if (x20 != 0u) {
        t40_call(c, 0x01795f20ull, 0x0166c2f0ull);
        uint32_t m_va = (uint32_t)c->x[0];
#ifdef __WIIU__
        T40PsVec4 v_in[3], cm[4], vo[3];
        t40_ps_stage_in4(m, m_va + 0x00u, &v_in[0]);
        t40_ps_stage_in4(m, m_va + 0x10u, &v_in[1]);
        t40_ps_stage_in4(m, m_va + 0x30u, &v_in[2]);
        t40_ps_stage_in4(m, x19 + 0x930u, &cm[0]);
        t40_ps_stage_in4(m, x19 + 0x940u, &cm[1]);
        t40_ps_stage_in4(m, x19 + 0x950u, &cm[2]);
        t40_ps_stage_in4(m, x19 + 0x960u, &cm[3]);
        t40_ps_mul_3x4_m4(vo, v_in, cm);
        t40_ps_stage_out4(m, x20 + 0x4c0u, &vo[0]);
        t40_ps_stage_out4(m, x20 + 0x4d0u, &vo[1]);
        t40_ps_stage_out4(m, x20 + 0x4e0u, &vo[2]);
#else
        float v0[4], v1[4], v7[4], c0[4], c1[4], c2[4], c3[4];
        t40_ld_f4(m, m_va + 0x00u, v0);
        t40_ld_f4(m, m_va + 0x10u, v1);
        t40_ld_f4(m, m_va + 0x30u, v7);
        t40_ld_f4(m, x19 + 0x930u, c0);
        t40_ld_f4(m, x19 + 0x940u, c1);
        t40_ld_f4(m, x19 + 0x950u, c2);
        t40_ld_f4(m, x19 + 0x960u, c3);
        float o0[4], o1[4], o2[4];
        for (int k = 0; k < 4; k++) {
            o0[k] = fmaf(c3[k], v0[3], fmaf(c2[k], v0[2], fmaf(c1[k], v0[1], c0[k] * v0[0])));
            o1[k] = fmaf(c3[k], v1[3], fmaf(c2[k], v1[2], fmaf(c1[k], v1[1], c0[k] * v1[0])));
            o2[k] = fmaf(c3[k], v7[3], fmaf(c2[k], v7[2], fmaf(c1[k], v7[1], c0[k] * v7[0])));
        }
        t40_st_f4(m, x20 + 0x4c0u, o0);
        t40_st_f4(m, x20 + 0x4d0u, o1);
        t40_st_f4(m, x20 + 0x4e0u, o2);
#endif

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
        c->x[1] = 0ull;
        t40_call_hle(c, hle_game_01565070, 0x01565070ull, 0x0166c358ull);
        uint32_t x21_f = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x21_f;
        c->x[1] = (uint64_t)(fp32 - 0x80u);
        t40_call(c, 0x014db0a0ull, 0x0166c364ull);

        c->x[0] = (uint64_t)x21_f;
        c->x[1] = (uint64_t)(fp32 - 0x90u);
        t40_call(c, 0x014db0b0ull, 0x0166c370ull);

        float s12 = (m_ldf32(m, fp32 - 0x90u) - m_ldf32(m, fp32 - 0x80u)) * 0.5f;
        float s13 = (m_ldf32(m, fp32 - 0x88u) - m_ldf32(m, fp32 - 0x78u)) * 0.5f;

        t40_call(c, 0x0152b420ull, 0x0166c398ull);
        float s9 = t40_v_get_f32(c, 0u) * 288.0f;

        t40_call(c, 0x0152b430ull, 0x0166c3a8ull);
        float s10 = t40_v_get_f32(c, 0u) * 256.0f;

        t40_call(c, 0x01567f30ull, 0x0166c3b8ull);
        float pad = t40_v_get_f32(c, 0u) * 16.0f;

        uint32_t cam_va = fp32 - 0xf0u;
        uint32_t id_va  = m_ldp32(m, 0x042d17b0u);
        uint32_t vt_va  = m_ldp32(m, 0x042d5cc8u);
        memcpy(m + cam_va + 0x08u, m + id_va, 0x30u);
        m_st64(m, cam_va + 0x00u, (uint64_t)(vt_va + 0x10u));
        m_stf32(m, fp32 - 0xb8u, s12);
        m_st32(m,  fp32 - 0xb4u, 0x41a00000u); // 20.0f
        m_stf32(m, fp32 - 0xb0u, s13);
        m_stf32(m, fp32 - 0xacu, s12);
        m_st32(m,  fp32 - 0xa8u, 0u);
        m_stf32(m, fp32 - 0xa4u, s13);

        float s11 = (s12 - pad) / ((s9 * 0.5f) - pad);
        float s15 = (s13 - pad) / ((s10 * 0.5f) - pad);

        uint32_t up_va = m_ldp32(m, 0x042d4a50u);
        float ux = m_ldf32(m, up_va + 0u), uy = m_ldf32(m, up_va + 4u), uz = m_ldf32(m, up_va + 8u);
        float nx = t40_fneg_s(ux), ny = t40_fneg_s(uy), nz = t40_fneg_s(uz);
        float sq = (ux * ux + uy * uy) + uz * uz;
        m_stf32(m, fp32 - 0xa0u, nx);
        m_stf32(m, fp32 - 0x9cu, ny);
        m_stf32(m, fp32 - 0x98u, nz);
        float len = t40_sqrtf_exact(c, sq, 0x0166c64cull);
        s9  = s9  * s11;
        s10 = s10 * s15;
        if (len > 0.0f) {
            float inv = 1.0f / len;
            m_stf32(m, fp32 - 0xa0u, inv * nx);
            m_stf32(m, fp32 - 0x9cu, inv * ny);
            m_stf32(m, fp32 - 0x98u, inv * nz);
        }

        c->x[0] = (uint64_t)cam_va;
        c->x[1] = (uint64_t)(cam_va + 8u);
        t40_call(c, m_ld64(m, vt_va + 0x30u), 0x0166c4acull);

        c->x[0] = (uint64_t)(sp32 + 0x60u);
        t40_v_set_f32_zero_hi(c, 0u, 1.0f);
        t40_v_set_f32_zero_hi(c, 1u, 25.0f);
        t40_v_set_f32_zero_hi(c, 2u, s10 * 0.5f);
        t40_v_set_f32_zero_hi(c, 3u, s10 * (-0.5f));
        t40_v_set_f32_zero_hi(c, 4u, s9 * (-0.5f));
        t40_v_set_f32_zero_hi(c, 5u, s9 * 0.5f);
        t40_call(c, 0x029a75a0ull, 0x0166c4d0ull);

#ifdef __WIIU__
        T40PsVec4 vm[3];
        t40_ps_stage_in4(m, cam_va + 0x08u, &vm[0]);
        t40_ps_stage_in4(m, cam_va + 0x18u, &vm[1]);
        t40_ps_stage_in4(m, cam_va + 0x28u, &vm[2]);
        t40_ps_stage_out4(m, sp32 + 0x50u, &vm[0]);
        t40_ps_stage_out4(m, sp32 + 0x40u, &vm[1]);
        t40_ps_stage_out4(m, sp32 + 0x30u, &vm[2]);

        c->x[0] = (uint64_t)(sp32 + 0x60u);
        t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x0166c4f0ull);
        uint32_t pm_va = (uint32_t)c->x[0];
        T40PsVec4 pm_v[4], pv_v[4];
        t40_ps_stage_in4(m, pm_va + 0x00u, &pm_v[0]);
        t40_ps_stage_in4(m, pm_va + 0x10u, &pm_v[1]);
        t40_ps_stage_in4(m, pm_va + 0x20u, &pm_v[2]);
        t40_ps_stage_in4(m, pm_va + 0x30u, &pm_v[3]);
        t40_ps_mul_4x4_m3_addw(pv_v, pm_v, vm);
        t40_ps_stage_out4(m, sp32 + 0x00u, &pv_v[0]);
        t40_ps_stage_out4(m, sp32 + 0x20u, &pv_v[1]);
        t40_ps_stage_out4(m, sp32 + 0x10u, &pv_v[2]);
        t40_ps_stage_out4(m, sp32 + 0x50u, &pv_v[3]);

        t40_call(c, 0x01795f20ull, 0x0166c584ull);
        uint32_t m2_va = (uint32_t)c->x[0];
        T40PsVec4 a_v[3], r_v[3];
        t40_ps_stage_in4(m, m2_va + 0x00u, &a_v[0]);
        t40_ps_stage_in4(m, m2_va + 0x10u, &a_v[1]);
        t40_ps_stage_in4(m, m2_va + 0x30u, &a_v[2]);
        t40_ps_mul_3x4_m4(r_v, a_v, pv_v);
        t40_ps_stage_out4(m, x20 + 0x720u, &r_v[0]);
        t40_ps_stage_out4(m, x20 + 0x730u, &r_v[1]);
        t40_ps_stage_out4(m, x20 + 0x740u, &r_v[2]);
#else
        float v18[4], v19[4], v17[4];
        t40_ld_f4(m, cam_va + 0x08u, v18);
        t40_ld_f4(m, cam_va + 0x18u, v19);
        t40_ld_f4(m, cam_va + 0x28u, v17);
        t40_st_f4(m, sp32 + 0x50u, v18);
        t40_st_f4(m, sp32 + 0x40u, v19);
        t40_st_f4(m, sp32 + 0x30u, v17);

        c->x[0] = (uint64_t)(sp32 + 0x60u);
        t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x0166c4f0ull);
        uint32_t pm_va = (uint32_t)c->x[0];
        float pm[4][4], pv[4][4];
        for (int r = 0; r < 4; r++) {
            t40_ld_f4(m, pm_va + (uint32_t)(r << 4), pm[r]);
            for (int k = 0; k < 4; k++) {
                float acc = fmaf(v17[k], pm[r][2], fmaf(v19[k], pm[r][1], v18[k] * pm[r][0]));
                float b   = (k == 3) ? pm[r][3] : 0.0f;
                pv[r][k]  = b + acc;
            }
        }
        t40_st_f4(m, sp32 + 0x00u, pv[0]);
        t40_st_f4(m, sp32 + 0x20u, pv[1]);
        t40_st_f4(m, sp32 + 0x10u, pv[2]);
        t40_st_f4(m, sp32 + 0x50u, pv[3]);

        t40_call(c, 0x01795f20ull, 0x0166c584ull);
        uint32_t m2_va = (uint32_t)c->x[0];
        float a0[4], a1[4], a3[4], r0[4], r1[4], r2[4];
        t40_ld_f4(m, m2_va + 0x00u, a0);
        t40_ld_f4(m, m2_va + 0x10u, a1);
        t40_ld_f4(m, m2_va + 0x30u, a3);
        for (int k = 0; k < 4; k++) {
            r0[k] = fmaf(pv[3][k], a0[3], fmaf(pv[2][k], a0[2], fmaf(pv[1][k], a0[1], pv[0][k] * a0[0])));
            r1[k] = fmaf(pv[3][k], a1[3], fmaf(pv[2][k], a1[2], fmaf(pv[1][k], a1[1], pv[0][k] * a1[0])));
            r2[k] = fmaf(pv[3][k], a3[3], fmaf(pv[2][k], a3[2], fmaf(pv[1][k], a3[1], pv[0][k] * a3[0])));
        }
        t40_st_f4(m, x20 + 0x720u, r0);
        t40_st_f4(m, x20 + 0x730u, r1);
        t40_st_f4(m, x20 + 0x740u, r2);
#endif

        c->x[0] = (uint64_t)(sp32 + 0x60u);
        t40_call(c, 0x029a6c50ull, 0x0166c5e4ull);
        c->x[0] = (uint64_t)cam_va;
        t40_call(c, 0x029a4dd0ull, 0x0166c5ecull);
    }

    uint32_t p8 = m_ldp32(m, m_ldp32(m, x19 + 8u) + 8u);
    if (p8 != 0u) {
        c->x[0] = (uint64_t)(p8 + 0x158u);
        t40_call(c, m_ld64(m, m_ldp32(m, p8 + 0x158u) + 0xf0u), 0x0166c608ull);
        if (m_ld8(m, (uint32_t)c->x[0]) != 0u) {
            uint64_t p480 = m_ld64(m, x19 + 0x480u);
            if (p480 != 0ull) {
                c->x[0] = p480;
                t40_call_hle(c, hle_game_02ab8640, 0x02ab8640ull, 0x0166c61cull);
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// SECTION C: Priority 3 — Stage-0 (0x02b4f1a0 / 0x02b4e5c0 / 0x02a2a7f0) Callees (7 PCs)
// ============================================================================

// Helper for 0x02a272f0 TextureData::initialize calls (via loader.c hle_texdata_init_wrap!)
static void t40_02a272f0_init_td(Cpu *c, uint32_t sp32, uint32_t td_va,
                                 uint32_t w1, uint32_t w2, uint32_t w3, uint32_t w4,
                                 uint32_t w6, uint32_t sp0_v, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st32(m, sp32 + 0u, sp0_v);
    m_st8(m,  sp32 + 8u, 1u);
    c->x[0] = (uint64_t)td_va;
    c->x[1] = (uint64_t)w1;
    c->x[2] = (uint64_t)w2;
    c->x[3] = (uint64_t)w3;
    c->x[4] = (uint64_t)w4;
    c->x[5] = 1ull;
    c->x[6] = (uint64_t)w6;
    c->x[7] = 0ull;
    t40_call(c, 0x029d7540ull, ret_lr);
}

// 23. 0x02a272f0 (327 insns): agl::lyr::RenderDisplay::allocFrameBuffer_
ACNH_HOT void hle_game_02a272f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w26 = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];
    uint32_t w27 = (uint32_t)c->x[5];
    uint32_t w22 = (uint32_t)c->x[6];
    uint32_t w7  = (uint32_t)c->x[7];

    uint64_t saved_sp = c->sp;
    uint8_t  arg8     = m_ld8(m, (uint32_t)saved_sp);
    uint32_t sp32     = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint32_t w23 = t40_fcvtzu_f32(m_ldf32(m, x19 + 0x6b8u));
    uint32_t w24 = t40_fcvtzu_f32(m_ldf32(m, x19 + 0x6bcu));
    uint32_t x28 = x19 + 0x88u;

    if (w1 == 0) {
        t40_02a272f0_init_td(c, sp32, x28,           1u, w26, w23, w24, 1u, 0u, 0x02a273d0ull);
        t40_02a272f0_init_td(c, sp32, x19 + 0x128u,  1u, w27, w23, w24, 1u, 0u, 0x02a273fcull);
    } else if (w1 >= 1) {
        t40_02a272f0_init_td(c, sp32, x28,           5u, w26, w23, w24, 1u, (uint32_t)w1, 0x02a27384ull);
        t40_02a272f0_init_td(c, sp32, x19 + 0x128u,  5u, w27, w23, w24, 1u, (uint32_t)w1, 0x02a275d8ull);
        t40_02a272f0_init_td(c, sp32, x19 + 0x520u,  1u, w26, w23, w24, (uint32_t)w1, 0u, 0x02a27608ull);
    } else {
        t40_02a272f0_init_td(c, sp32, x28,           1u, w26, w23, w24, 1u, 0u, 0x02a275acull);
        t40_02a272f0_init_td(c, sp32, x19 + 0x128u,  1u, w27, w23, w24, 1u, 0u, 0x02a275d8ull);
        t40_02a272f0_init_td(c, sp32, x19 + 0x520u,  1u, w26, w23, w24, (uint32_t)w1, 0u, 0x02a27608ull);
    }

    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

    if (x21 == 0u) {
        uint64_t alloc = m_ld64(m, m_ldp32(m, 0x042e70c0u));
        if (w4 != 0xffffffffu) {
            m_st64(m, sp32 + 0x38u, 0ull);
            m_st64(m, sp32 + 0x40u, 0ull);
            m_st64(m, sp32 + 0x48u, 0ull);
            m_st64(m, sp32 + 0x28u, str_vt);
            m_st64(m, sp32 + 0x30u, 0x039b2e96ull); // "agl::RenderDisplay(color)"
            m_st32(m, sp32 + 0x00u, 0u);
            m_st8(m,  sp32 + 0x08u, 0u);
            m_st8(m,  sp32 + 0x10u, (uint8_t)(arg8 & 1u));
            c->x[0] = alloc;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)(sp32 + 0x28u);
            c->x[3] = (uint64_t)w26;
            c->x[4] = (uint64_t)w23;
            c->x[5] = (uint64_t)w24;
            c->x[6] = (uint64_t)m_ld8(m, x19 + 0xc0u);
            c->x[7] = (uint64_t)(sp32 + 0x38u);
            t40_call(c, 0x02a08b00ull, 0x02a2746cull);
            m_st64(m, x19 + 0x78u, c->x[0]);
            m_st32(m, x19 + 0x2a8u, m_ld32(m, sp32 + 0x38u));
            m_st32(m, x19 + 0x2acu, m_ld32(m, sp32 + 0x3cu));
            m_st64(m, x19 + 0x2b0u, m_ld64(m, sp32 + 0x40u));
            m_st64(m, x19 + 0x2b8u, m_ld64(m, sp32 + 0x48u));
        }
        if (w22 != 0xffffffffu) {
            m_st64(m, sp32 + 0x38u, 0ull);
            m_st64(m, sp32 + 0x40u, 0ull);
            m_st64(m, sp32 + 0x48u, 0ull);
            m_st64(m, sp32 + 0x28u, str_vt);
            m_st64(m, sp32 + 0x30u, 0x0393ca82ull); // "agl::RenderDisplay(depth)"
            m_st32(m, sp32 + 0x00u, 0u);
            m_st8(m,  sp32 + 0x08u, 0u);
            m_st8(m,  sp32 + 0x10u, (uint8_t)(arg8 & 1u));
            c->x[0] = alloc;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)(sp32 + 0x28u);
            c->x[3] = (uint64_t)w27;
            c->x[4] = (uint64_t)w23;
            c->x[5] = (uint64_t)w24;
            c->x[6] = (uint64_t)m_ld8(m, x19 + 0x160u);
            c->x[7] = ((w7 & 1u) != 0u) ? (uint64_t)(sp32 + 0x38u) : 0ull;
            t40_call(c, 0x02a08b00ull, 0x02a274f0ull);
            m_st64(m, x19 + 0x80u, c->x[0]);

            uint32_t d0 = m_ld32(m, sp32 + 0x38u);
            uint32_t d1 = m_ld32(m, sp32 + 0x3cu);
            uint64_t d2 = m_ld64(m, sp32 + 0x40u);
            uint64_t d3 = m_ld64(m, sp32 + 0x48u);
            if (m_ld64(m, x19 + 0x3a8u) != d2 ||
                m_ld32(m, x19 + 0x3a0u) != d0 ||
                m_ld32(m, x19 + 0x3a4u) != d1) {
                m_st32(m, x19 + 0x3a0u, d0);
                m_st32(m, x19 + 0x3a4u, d1);
                m_st64(m, x19 + 0x3a8u, d2);
                m_st64(m, x19 + 0x3b0u, d3);
                t40_atomic_and_or32(c, x19 + 0x390u, 0xfffffff7u, 8u);
            }
        }
        m_st32(m, x19 + 0x710u, m_ld32(m, x19 + 0x710u) | 4u);
    } else {
        if (w4 != 0xffffffffu) {
            m_st64(m, x19 + 0x78u, (uint64_t)x28);
            m_st64(m, sp32 + 0x38u, str_vt);
            m_st64(m, sp32 + 0x40u, 0x0398b331ull); // "FramebufferColor"
            c->x[0] = (uint64_t)x28;
            c->x[1] = (uint64_t)(sp32 + 0x38u);
            t40_call(c, 0x029d8180ull, 0x02a27640ull);

            uint32_t src_c = m_ldp32(m, x21 + 0x78u);
            m_st32(m, sp32 + 0x38u, m_ld32(m, src_c + 0x00u));
            m_st32(m, sp32 + 0x3cu, m_ld32(m, src_c + 0x04u));
            m_st64(m, sp32 + 0x40u, m_ld64(m, src_c + 0x08u));
            m_st64(m, sp32 + 0x48u, m_ld64(m, src_c + 0x10u));
            c->x[0] = m_ld64(m, x19 + 0x78u);
            c->x[1] = (uint64_t)(sp32 + 0x38u);
            c->x[2] = 0ull;
            t40_call(c, 0x029d8af0ull, 0x02a27664ull);

            m_st32(m, x19 + 0x2a8u, m_ld32(m, x21 + 0x2a8u));
            m_st32(m, x19 + 0x2acu, m_ld32(m, x21 + 0x2acu));
            m_st64(m, x19 + 0x2b0u, m_ld64(m, x21 + 0x2b0u));
            m_st64(m, x19 + 0x2b8u, m_ld64(m, x21 + 0x2b8u));

            if (m_ld64(m, x21 + 0x518u) != 0ull) {
                uint32_t r520 = x19 + 0x520u;
                m_st64(m, x19 + 0x518u, (uint64_t)r520);
                m_st64(m, sp32 + 0x38u, str_vt);
                m_st64(m, sp32 + 0x40u, 0x039c8e63ull); // "FramebufferResolve"
                c->x[0] = (uint64_t)r520;
                c->x[1] = (uint64_t)(sp32 + 0x38u);
                t40_call(c, 0x029d8180ull, 0x02a276a8ull);

                uint32_t src_r = m_ldp32(m, x21 + 0x518u);
                m_st32(m, sp32 + 0x38u, m_ld32(m, src_r + 0x00u));
                m_st32(m, sp32 + 0x3cu, m_ld32(m, src_r + 0x04u));
                m_st64(m, sp32 + 0x40u, m_ld64(m, src_r + 0x08u));
                m_st64(m, sp32 + 0x48u, m_ld64(m, src_r + 0x10u));
                c->x[0] = m_ld64(m, x19 + 0x518u);
                c->x[1] = (uint64_t)(sp32 + 0x38u);
                c->x[2] = 0ull;
                t40_call(c, 0x029d8af0ull, 0x02a276ccull);
            } else {
                m_st64(m, x19 + 0x518u, 0ull);
            }
        }
        if (w22 != 0xffffffffu) {
            uint32_t d128 = x19 + 0x128u;
            m_st64(m, x19 + 0x80u, (uint64_t)d128);
            m_st64(m, sp32 + 0x38u, str_vt);
            m_st64(m, sp32 + 0x40u, 0x039d2f5dull); // "FramebufferDepth"
            c->x[0] = (uint64_t)d128;
            c->x[1] = (uint64_t)(sp32 + 0x38u);
            t40_call(c, 0x029d8180ull, 0x02a276fcull);

            uint32_t src_d = m_ldp32(m, x21 + 0x80u);
            m_st32(m, sp32 + 0x38u, m_ld32(m, src_d + 0x00u));
            m_st32(m, sp32 + 0x3cu, m_ld32(m, src_d + 0x04u));
            m_st64(m, sp32 + 0x40u, m_ld64(m, src_d + 0x08u));
            m_st64(m, sp32 + 0x48u, m_ld64(m, src_d + 0x10u));
            c->x[0] = m_ld64(m, x19 + 0x80u);
            c->x[1] = (uint64_t)(sp32 + 0x38u);
            c->x[2] = 0ull;
            t40_call(c, 0x029d8af0ull, 0x02a27720ull);

            uint32_t d0 = m_ld32(m, x21 + 0x3a0u);
            uint32_t d1 = m_ld32(m, x21 + 0x3a4u);
            uint64_t d2 = m_ld64(m, x21 + 0x3a8u);
            uint64_t d3 = m_ld64(m, x21 + 0x3b0u);
            if (m_ld64(m, x19 + 0x3a8u) != d2 ||
                m_ld32(m, x19 + 0x3a0u) != d0 ||
                m_ld32(m, x19 + 0x3a4u) != d1) {
                m_st32(m, x19 + 0x3a0u, d0);
                m_st32(m, x19 + 0x3a4u, d1);
                m_st64(m, x19 + 0x3a8u, d2);
                m_st64(m, x19 + 0x3b0u, d3);
                t40_atomic_and_or32(c, x19 + 0x390u, 0xfffffff7u, 8u);
            }
        }
        m_st32(m, x19 + 0x710u, m_ld32(m, x19 + 0x710u) & 0xfffffffbu);
    }

    uint64_t t_col = m_ld64(m, x19 + 0x78u);
    if (t_col != 0ull) {
        uint32_t rt_c = x19 + 0x1c8u;
        m_st64(m, x19 + 0x30u, (uint64_t)rt_c);
        c->x[0] = (uint64_t)rt_c;
        c->x[1] = t_col;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0x29eu);
        c->x[3] = (uint64_t)m_ld16(m, x19 + 0x29cu);
        t40_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a277a8ull);
    } else {
        m_st64(m, x19 + 0x30u, 0ull);
    }

    uint64_t t_dep = m_ld64(m, x19 + 0x80u);
    if (t_dep != 0ull) {
        uint32_t rt_d = x19 + 0x2c0u;
        m_st64(m, x19 + 0x70u, (uint64_t)rt_d);
        c->x[0] = (uint64_t)rt_d;
        c->x[1] = t_dep;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0x396u);
        c->x[3] = (uint64_t)m_ld16(m, x19 + 0x394u);
        t40_call(c, 0x016636f0ull, 0x02a277c4ull);
    } else {
        m_st64(m, x19 + 0x70u, 0ull);
    }

    uint64_t t_res = m_ld64(m, x19 + 0x518u);
    if (t_res != 0ull) {
        c->x[0] = (uint64_t)(x19 + 0x5c0u);
        c->x[1] = t_res;
        c->x[2] = (uint64_t)m_ld8(m, x19 + 0x696u);
        c->x[3] = (uint64_t)m_ld16(m, x19 + 0x694u);
        t40_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02a277dcull);
    }

    c->sp = saved_sp;
}

// 24. 0x02a27210 (27 insns): agl::lyr::RenderDisplay::prepare_
ACNH_HOT void hle_game_02a27210(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];

    uint32_t fl = m_ld32(m, x19 + 0x710u);
    if ((fl & 0x200u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0x6b8u);
        c->x[2] = (uint64_t)(x19 + 0x6c0u);
        t40_call(c, 0x02a270b0ull, 0x02a2723cull);
        fl = m_ld32(m, x19 + 0x710u) & 0xfffffdffu;
        m_st32(m, x19 + 0x710u, fl);
    }
    fl = ((w20 & 1u) != 0u) ? (fl | 0x40u) : (fl & 0xffffffbfu);
    m_st32(m, x19 + 0x710u, fl);
    m_st32(m, x19 + 0x718u, 0u);
    t40_atomic_store_zero32(c, x19 + 0xc28u);
}

// 25. 0x02a26ce0 (31 insns): agl::lyr::RenderDisplay::freeFrameBuffer_
ACNH_HOT void hle_game_02a26ce0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    if ((m_ld8(m, x19 + 0x710u) & 4u) != 0u) {
        uint64_t alloc = m_ld64(m, m_ldp32(m, 0x042e70c0u));
        uint64_t t78 = m_ld64(m, x19 + 0x78u);
        if (t78 != 0ull) {
            c->x[0] = alloc;
            c->x[1] = t78;
            t40_call(c, 0x02a08b80ull, 0x02a26d14ull);
            m_st64(m, x19 + 0x78u, 0ull);
        }
        uint64_t t80 = m_ld64(m, x19 + 0x80u);
        if (t80 != 0ull) {
            c->x[0] = alloc;
            c->x[1] = t80;
            t40_call(c, 0x02a08b80ull, 0x02a26d28ull);
            m_st64(m, x19 + 0x80u, 0ull);
        }
        uint64_t t518 = m_ld64(m, x19 + 0x518u);
        if (t518 != 0ull) {
            c->x[0] = alloc;
            c->x[1] = t518;
            t40_call(c, 0x02a08b80ull, 0x02a26d3cull);
            m_st64(m, x19 + 0x518u, 0ull);
        }
        m_st32(m, x19 + 0x710u, m_ld32(m, x19 + 0x710u) & 0xfffffffbu);
    }
    m_st64(m, x19 + 0x78u, 0ull);
    m_st64(m, x19 + 0x80u, 0ull);
}

// 26. 0x02a43d50 (168 insns): agl::utl::DynamicResolution::calc_
ACNH_HOT void hle_game_02a43d50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    if ((m_ld8(m, x19 + 0x48u) & 1u) == 0u) {
        m_st64(m, x19 + 0x08u, 0ull);
        m_st64(m, x19 + 0x28u, 0ull);
        return;
    }

    uint32_t w8_cap = m_ld32(m, x19 + 0x4cu);
    uint32_t w9_idx = m_ld32(m, x19 + 0x50u);
    uint32_t x22    = m_ldp32(m, x19 + 0x58u);
    uint32_t next_i = ((w9_idx + 1u) >= w8_cap) ? 0u : (w9_idx + 1u);
    m_st32(m, x19 + 0x50u, next_i);

    uint32_t x21 = (next_i < 2u) ? (x19 + 8u + (next_i << 5)) : (x19 + 8u);
    if ((m_ld32(m, x22 + 0xb8u) & 3u) == 3u) {
        c->x[0] = m_ld64(m, x22 + 0x40u);
        t40_call(c, 0x02a440e0ull, 0x02a43dc8ull);
        uint64_t t_end = c->x[0];
        c->x[0] = m_ld64(m, x22 + 0x28u);
        t40_call(c, 0x02a440e0ull, 0x02a43dd4ull);
        uint64_t dt = t_end - c->x[0];

        float s0 = (float)dt * t40_u32_to_f32(0x3a83126fu); // 0.001f
        float s1 = (s0 * 100.0f) / t40_u32_to_f32(0x46823555u); // 16666.666f
        m_stf32(m, x21 + 0u, s0);
        m_stf32(m, x21 + 4u, s1);
        m_st32(m, x22 + 0xb8u, 0u);
        m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) | 2u);
    } else {
        m_st32(m, x22 + 0xb8u, 0u);
        m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) & 0xfffffffdu);
    }

    uint64_t q60 = m_ld64(m, x19 + 0x60u);
    uint64_t q68 = m_ld64(m, x19 + 0x68u);
    m_st64(m, x19 + 0x58u, q60);
    m_st64(m, x19 + 0x60u, q68);
    m_st64(m, x19 + 0x68u, (uint64_t)x22);

    int32_t w8_cnt = (int32_t)m_ld32(m, x21 + 0x18u);
    if (w8_cnt <= 2) {
        int32_t  w10_cap = (int32_t)m_ld32(m, x21 + 0x10u);
        uint32_t w9_val  = m_ld32(m, x21 + 4u);
        if (w8_cnt >= w10_cap) {
            if (w8_cnt - 1 >= 0) {
                w8_cnt -= 1;
                m_st32(m, x21 + 0x18u, (uint32_t)w8_cnt);
            }
            if (w8_cnt >= w10_cap) return;
        }
        int32_t  w11 = (int32_t)m_ld32(m, x21 + 0x14u);
        uint32_t x12 = m_ldp32(m, x21 + 8u);
        int32_t  w11a = (w11 < 1) ? w10_cap : w11;
        int      gt   = (w11a > w10_cap);
        int32_t  w11b = w11a - 1;
        w8_cnt += 1;
        m_st32(m, x21 + 0x14u, (uint32_t)w11b);
        m_st32(m, x21 + 0x18u, (uint32_t)w8_cnt);
        int32_t  slot = w11b - (gt ? w10_cap : 0);
        uint32_t ent  = (uint32_t)((int64_t)x12 + (int64_t)slot * 0x18LL);
        m_st32(m, ent + 0x00u, w9_val);
        m_st32(m, ent + 0x04u, w9_val);
        m_st32(m, ent + 0x08u, w9_val);
        m_st64(m, ent + 0x0cu, 0ull);
        m_st32(m, ent + 0x14u, w9_val);
        return;
    }

    float    s0      = m_ldf32(m, x21 + 4u);
    uint32_t arr     = m_ldp32(m, x21 + 8u);
    int32_t  w10_cap = (int32_t)m_ld32(m, x21 + 0x10u);
    int32_t  w11_hd  = (int32_t)m_ld32(m, x21 + 0x14u);
    float    s1      = s0;
    float    s2      = s0;

    if (w8_cnt >= 5) {
        int32_t i0 = w11_hd - ((w11_hd < w10_cap) ? 0 : w10_cap);
        float f0 = m_ldf32(m, (uint32_t)((int64_t)arr + (int64_t)i0 * 0x18LL));
        int32_t i1 = (w11_hd + 1) - (((w11_hd + 1) < w10_cap) ? 0 : w10_cap);
        s1 = s0 + f0;
        float f1 = m_ldf32(m, (uint32_t)((int64_t)arr + (int64_t)i1 * 0x18LL));
        int32_t i2 = (w11_hd + 2) - (((w11_hd + 2) < w10_cap) ? 0 : w10_cap);
        s1 = s1 + f1;
        float f2 = m_ldf32(m, (uint32_t)((int64_t)arr + (int64_t)i2 * 0x18LL));
        int32_t i3 = (w11_hd + 3) - (((w11_hd + 3) < w10_cap) ? 0 : w10_cap);
        s2 = s1 + f2;
        float f3 = m_ldf32(m, (uint32_t)((int64_t)arr + (int64_t)i3 * 0x18LL));
        s2 = s2 + f3;
        s1 = s1 / 3.0f;
        s2 = s2 / 5.0f;
    }

    int32_t  ip  = w11_hd - ((w11_hd < w10_cap) ? 0 : w10_cap);
    uint32_t x13 = (uint32_t)((int64_t)arr + (int64_t)ip * 0x18LL);
    float s3 = s1 - m_ldf32(m, x13 + 4u);
    float s4 = s3 - m_ldf32(m, x13 + 0xcu);
    float s5 = (s3 + s0) + (s3 + s4);

    if (w8_cnt < w10_cap) {
        w8_cnt += 1;
    } else {
        m_st32(m, x21 + 0x18u, (uint32_t)(w8_cnt - 1));
        if (w8_cnt > w10_cap) return;
    }
    int32_t  w11a = (w11_hd < 1) ? w10_cap : w11_hd;
    int      gt   = (w11a > w10_cap);
    int32_t  w11b = w11a - 1;
    m_st32(m, x21 + 0x14u, (uint32_t)w11b);
    m_st32(m, x21 + 0x18u, (uint32_t)w8_cnt);
    int32_t  slot = w11b - (gt ? w10_cap : 0);
    uint32_t dst  = (uint32_t)((int64_t)arr + (int64_t)slot * 0x18LL);
    m_stf32(m, dst + 0x00u, s0);
    m_stf32(m, dst + 0x04u, s1);
    m_stf32(m, dst + 0x08u, s2);
    m_stf32(m, dst + 0x0cu, s3);
    m_stf32(m, dst + 0x10u, s4);
    m_stf32(m, dst + 0x14u, s5);
}

// 27. 0x02b52450 (205 insns): gsys::SystemTask::calcEffect_ (inlines TLS core + tick!)
// Wave Q13: Fused single-pass n_em scan + hoisted fx/n_em/base0 + __builtin_ctzll(mask64)
// + exposed hle_game_02b52450_core0(Cpu *c) writing explicit Core-0/Main slot 0 for Core-2 offload!
void hle_game_02b52450_core0(Cpu *c);

ACNH_ALWAYS_INLINE void t40_02b52450_impl(Cpu *c, int force_core0) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    m_st64(m, x19 + 0x1940u, 0xffffffffffffffffull);
    m_st32(m, x19 + 0x1948u, 0xffffffffu);
    m_st8(m,  x19 + 0x194eu, 0u);

    m_st64(m, x19 + 0x1910u, m_ld64(m, x19 + 0x18f8u));
    m_st64(m, x19 + 0x18f8u, 0ull);
    m_st64(m, x19 + 0x1918u, m_ld64(m, x19 + 0x1900u));
    m_st64(m, x19 + 0x1900u, 0ull);
    m_st64(m, x19 + 0x1920u, m_ld64(m, x19 + 0x1908u));
    m_st64(m, x19 + 0x1908u, 0ull);

    uint32_t mode = m_ld32(m, x19 + 0x398u);
    m_st16(m, x19 + 0x194cu, 0u);
    if (mode == 2u) return;

    int32_t core1 = force_core0 ? 0 : t40_get_sead_core_id(c, 0x02b524c8ull, 0x02b524d8ull);
    if (m_ld8(m, (uint32_t)((int64_t)x19 + (int64_t)core1 + 0x194cLL)) == 0u) {
        m_st32(m, (uint32_t)((int64_t)x19 + ((int64_t)core1 << 2) + 0x1940LL), 0u);
        uint64_t tick0 = t40_get_system_tick(c, 0x02b52518ull);
        m_st64(m, (uint32_t)((int64_t)x19 + ((int64_t)core1 << 3) + 0x1928LL), tick0);
    }

    int32_t core2 = force_core0 ? 0 : t40_get_sead_core_id(c, 0x02b52528ull, 0x02b52530ull);

    uint64_t mask64 = (uint64_t)m_ld32(m, x19 + 0x3e4u) |
                      ((uint64_t)m_ld32(m, x19 + 0x3e8u) << 32);
    if (mask64 != 0ull) {
        uint64_t m3dc = (uint64_t)m_ld32(m, x19 + 0x3dcu) |
                        ((uint64_t)m_ld32(m, x19 + 0x3e0u) << 32);
        uint64_t m3ec = (uint64_t)m_ld32(m, x19 + 0x3ecu) |
                        ((uint64_t)m_ld32(m, x19 + 0x3f0u) << 32);
        uint32_t mode_cur = m_ld32(m, x19 + 0x398u);
        uint32_t fx       = m_ldp32(m, x19 + 0x18u);
        int32_t  n_em     = (int32_t)m_ld32(m, fx + 0x1b0u);
        uint32_t base0    = (n_em >= 1) ? (m_ldp32(m, fx + 0x1b8u) + 0x100u) : 0u;
#ifndef GAME_HOT_HLE_STANDALONE
        uint8_t  fx_1d9   = (fx != 0u) ? m_ld8(m, fx + 0x1d9u) : 0u;
#endif
        while (mask64 != 0ull) {
            uint32_t i   = (uint32_t)__builtin_ctzll(mask64);
            mask64      &= (mask64 - 1ull);
            uint64_t bit = 1ull << i;

            int zero_spd = ((m3dc & bit) == 0ull) ||
                           (mode_cur == 1u && (m3ec & bit) != 0ull);

#ifndef GAME_HOT_HLE_STANDALONE
            // Wave M: Verified 0x028f0430 early-out: returns immediately with 0 side effects when
            // fx == 0 || [fx + 0x1d9] == 0 || [fx + 0x438 + i*8] == 0!
            bool fx_active = (fx != 0u && fx_1d9 != 0u &&
                              m_ld64(m, fx + 0x438u + (i << 3)) != 0ull);
            if (fx_active)
#endif
            {
                if (zero_spd) {
                    if (i == 0x3fu) {
                        if (m_ld64(m, fx + 0x1b30u) != 0ull) {
                            uint32_t w3 = (m_ld8(m, fx + 0x2be8u) != 0u) ? 0u : 1u;
                            c->x[0] = (uint64_t)fx;
                            c->x[1] = 0ull;
                            c->x[2] = 0x3full;
                            c->x[3] = (uint64_t)w3;
                            t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                            t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5263cull);
                        }
                    } else {
                        c->x[0] = (uint64_t)fx;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)i;
                        c->x[3] = 0ull;
                        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                        t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5263cull);
                    }
                } else {
                    float spd = m_ldf32(m, x19 + 0x3f4u + (i << 2));
                    if (i == 0x3fu) {
                        if (m_ld64(m, fx + 0x1b30u) != 0ull) {
                            if (m_ld8(m, fx + 0x2be8u) != 0u) {
                                c->x[0] = (uint64_t)fx;
                                c->x[1] = 0ull;
                                c->x[2] = 0x3full;
                                c->x[3] = 0ull;
                                t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                            } else {
                                c->x[0] = (uint64_t)fx;
                                c->x[1] = 0ull;
                                c->x[2] = 0x3full;
                                c->x[3] = 1ull;
                                t40_v_set_f32_zero_hi(c, 0u, spd);
                            }
                            t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5263cull);
                        }
                    } else {
                        c->x[0] = (uint64_t)fx;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)i;
                        c->x[3] = 1ull;
                        t40_v_set_f32_zero_hi(c, 0u, spd);
                        t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5263cull);
                    }
                }
            }

            uint32_t g_ent = x19 + i * 0x50u;
            m_st16(m, g_ent + 0x540u, 0u);
            m_st32(m, g_ent + 0x53cu, 0u);

#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q16 B#8: BeginFrame (0x028efe90) zeroed [fx+0x1b8] and Stage-0/Stage-2 iterate
            // disjoint mask64 complements, so empty groups (!fx_active) have 0 flag bits across n_em.
            if (!fx_active || n_em < 1) continue;
#else
            if (n_em < 1) continue;
#endif

            uint32_t p    = base0 + (i << 2);
            uint32_t bits = 0u;
            for (int32_t j = 0; j < n_em; j++, p += 0x300u) {
                uint32_t v = m_ld32(m, p);
                if (v == 0u) continue;
                if ((v >> 8) & 0xcu) bits |= 2u;
                if (v & 0xfffff3ffu) bits |= 1u;
                if (bits == 3u) break;
            }
            if (bits != 0u) {
                uint32_t flag_va = (uint32_t)((int64_t)g_ent + ((int64_t)core2 << 1) + 0x53cLL);
                m_st16(m, flag_va, (uint16_t)(m_ld16(m, flag_va) | bits));
            }
        }
    }

    int32_t core3 = force_core0 ? 0 : t40_get_sead_core_id(c, 0x02b52700ull, 0x02b52710ull);
    if (m_ld8(m, (uint32_t)((int64_t)x19 + (int64_t)core3 + 0x194cLL)) == 0u) {
        uint64_t tick1 = t40_get_system_tick(c, 0x02b52730ull);
        uint64_t start = m_ld64(m, (uint32_t)((int64_t)x19 + ((int64_t)core3 << 3) + 0x1928LL));
        int32_t  slot  = (int32_t)m_ld32(m, (uint32_t)((int64_t)x19 + ((int64_t)core3 << 2) + 0x1940LL));
        uint32_t acc_va = (uint32_t)((int64_t)x19 + ((int64_t)slot << 3) + 0x18f8LL);
        m_st64(m, acc_va, m_ld64(m, acc_va) + (tick1 - start));
        m_st32(m, (uint32_t)((int64_t)x19 + ((int64_t)core3 << 2) + 0x1940LL), 0xffffffffu);
    }
}

ACNH_HOT void hle_game_02b52450(Cpu *c) {
    t40_02b52450_impl(c, 0);
}

// Wave Q13: Core-Id-safe entry point writing explicit Main/Core-0 slot 0 for Core-2 Stage-0 offload.
ACNH_HOT void hle_game_02b52450_core0(Cpu *c) {
    t40_02b52450_impl(c, 1);
}

// 28. 0x02b51fe0 (18 insns): gsys::SystemTask::setEffectMode
ACNH_HOT void hle_game_02b51fe0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

    m_st32(m, x19 + 0x398u, w1);
    if (w1 <= 1u) {
        c->x[0] = m_ld64(m, x19 + 0x18u);
        t40_call_hle(c, hle_game_028efe90, 0x028efe90ull, 0x02b52008ull);
    }
    if ((w20 & 1u) != 0u) {
        c->x[0] = m_ld64(m, x19 + 0x18u);
        t40_tailcall(c, 0x028f0c20ull);
    }
}

// 29. 0x029ca8a0 (52 insns): agl::TextureData::flushGPU (4x direct NVN C bridge!)
ACNH_HOT void hle_game_029ca8a0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1f0ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_029c3350, 0x029c3350ull, 0x029ca8bcull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call(c, 0x029c36e0ull, 0x029ca8c4ull);

    uint32_t g_ptr = m_ldp32(m, 0x042e7ad8u);
    uint64_t x19   = m_ld64(m, sp32 + 0xc8u);
    uint32_t x20   = m_ldp32(m, g_ptr) + 0x118u;

    c->x[0] = (uint64_t)x20;
    t40_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x029ca8e0ull);

    c->x[0] = x19;
    T40_CALL_NVN(c, 0x04318730u, nvnCommandBufferEndRecording, 0x029ca8f4ull);
    uint32_t hdl_va = sp32 + 0x1b8u; // x29 - 0x28
    m_st64(m, hdl_va, c->x[0]);

    c->x[0] = m_ld64(m, m_ldp32(m, g_ptr) + 0x38u);
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)hdl_va;
    T40_CALL_NVN(c, 0x04317e78u, nvnQueueSubmitCommands, 0x029ca918ull);

    c->x[0] = m_ld64(m, m_ldp32(m, g_ptr) + 0x38u);
    T40_CALL_NVN(c, 0x04317e88u, nvnQueueFlush, 0x029ca930ull);

    c->x[0] = m_ld64(m, g_ptr);
    t40_call(c, 0x02980120ull, 0x029ca938ull);

    c->x[0] = x19;
    T40_CALL_NVN(c, 0x04318728u, nvnCommandBufferBeginRecording, 0x029ca94cull);

    c->x[0] = (uint64_t)x20;
    t40_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x029ca954ull);

    c->x[0] = (uint64_t)(sp32 + 8u);
    t40_call_hle(c, hle_game_029c33f0, 0x029c33f0ull, 0x029ca95cull);

    c->sp = saved_sp;
}

// ============================================================================
// SECTION D: Priority 3 — Job #2 (0x02af3540) Top COLD Callees (24 PCs)
// ============================================================================

// 30. 0x029e81c0 (84 insns): agl::lght::LightPrePass::updateView
ACNH_HOT void hle_game_029e81c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    int32_t  w19 = (int32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp32;

    uint32_t arr = m_ldp32(m, x20 + 0x280u);
    uint32_t cap = m_ld32(m, x20 + 0x278u);
    uint32_t x23 = (cap > (uint32_t)w19)
                 ? (uint32_t)((int64_t)arr + (int64_t)w19 * 0xc0LL)
                 : arr;

    memcpy(m + x23, m + x22, 0x30u);
    c->x[0] = (uint64_t)(x23 + 0x30u);
    c->x[1] = (uint64_t)x22;
    t40_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x029e8220ull);

    memcpy(m + x23 + 0x60u, m + x21, 0x40u);
    m_st32(m, x23 + 0xa8u, 0u);

    float s1 = m_ldf32(m, x21 + 0x28u);
    float s2 = m_ldf32(m, x21 + 0x2cu);
    float k1 = (1.0f - s1) / (s1 + 1.0f);
    float s2h = s2 * 0.5f;
    float kp1 = k1 + 1.0f;
    float v_a4 = s2h * kp1;
    float v_a0 = t40_fneg_s(s2h * kp1) / k1; // exact fnmul s0, s2, s0; fdiv s0, s0, s1
    m_stf32(m, x23 + 0xa4u, v_a4);
    m_stf32(m, x23 + 0xa0u, v_a0);

    memcpy(m + sp32 + 0x00u, m + x22, 0x30u);
    memcpy(m + sp32 + 0x30u, m + x23 + 0x30u, 0x30u);
    memcpy(m + sp32 + 0x60u, m + x21, 0x40u);

    int32_t n = (int32_t)m_ld32(m, x20 + 0x268u);
    if (n != 0) {
        uint32_t p = m_ldp32(m, x20 + 0x270u);
        uint32_t cnt = (uint32_t)n;
        for (uint32_t i = 0u; i < cnt; i++, p += 8u) {
            uint32_t obj = m_ldp32(m, p);
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)sp32;
            c->x[2] = (uint64_t)(uint32_t)w19;
            t40_call(c, m_ld64(m, m_ldp32(m, obj) + 0x68u), 0x029e82f0ull);
        }
    }

    c->sp = saved_sp;
}

// 31. 0x02b24990 (59 insns): gsys::ModelSceneShadow::calcView
ACNH_HOT void hle_game_02b24990(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)m_ld8(m, x21 + 8u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave R2 Eng 7: Skip dead directional cascade crop (0x02aa2440) + Slot 5..8 frustum
    // rebuild (0x02ade860) when Clean DepthShadow OFF is active for view 0; CloudShadow
    // texture bind (+0x1618) and ShadowMask view-param calc (0x02aaa670) below stay intact!
    if (__builtin_expect(!t40_depth_shadow_view_clean_off(m, x20, w19), 1))
#endif
    {
        t40_call_hle(c, hle_game_02b24a80, 0x02b24a80ull, 0x02b249b0ull);
    }

    if ((m_ld8(m, x21 + 0x3c8u) & 4u) != 0u &&
        (m_ld8(m, x20 + 0x43cu) & 1u) != 0u &&
        m_ld8(m, m_ldp32(m, x20 + 8u) + 0x510u) != 0u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x21;
        t40_call_hle(c, hle_game_02b24c40, 0x02b24c40ull, 0x02b249d8ull);
    }

    uint32_t n = m_ld32(m, x20 + 0x1618u);
    if (n != 0u) {
        uint32_t p = m_ldp32(m, x20 + 0x1620u) + 0x468u;
        for (uint32_t i = 0u; i < n; i++, p += 0x7e8u) {
            if (m_ld64(m, p) != 0ull &&
                m_ld64(m, m_ldp32(m, x20 + 0x440u) + 0x6b8u) != 0ull) {
                m_st64(m, x21 + 0x50u, (uint64_t)(p - 0x298u));
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Skip ShadowMask view-param calc (0x02aaa670) ONLY when DepthShadow itself was skipped
    // this frame! Never gate on acnh_perf_should_skip_zprepass(): on Outdoor Island GBuffer
    // (w26==1) still runs run_post_gbuf -> drawShadowMask (0x02b265b0) every frame, so skipping
    // 0x02aaa670 froze ShadowMask camera/frustum params across moving views!
    if (__builtin_expect(acnh_perf_shadow_frame_skipped_this_frame(), 0)) {
        return;
    }
#endif
    if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x5f0u) == 0u) return;
    uint32_t p430 = m_ldp32(m, x20 + 0x430u);
    if (p430 == 0u || m_ld8(m, p430 + 0x468u) == 0u) return;

    c->x[0] = m_ld64(m, x21 + 0x3d0u);
    t40_call_hle(c, hle_game_02a25050, 0x02a25050ull, 0x02b24a34ull);
    uint64_t cam = c->x[0];

    uint32_t v18 = m_ldp32(m, x21 + 0x18u);
    t40_v_set_f32_zero_hi(c, 0u, m_ldf32(m, v18 + 0x140u));
    t40_v_set_f32_zero_hi(c, 1u, m_ldf32(m, v18 + 0x144u));
    t40_v_set_f32_zero_hi(c, 2u, m_ldf32(m, v18 + 0x154u));
    t40_v_set_f32_zero_hi(c, 3u, m_ldf32(m, v18 + 0x14cu));
    c->x[0] = m_ld64(m, x20 + 0x430u);
    c->x[1] = (uint64_t)w19;
    c->x[2] = cam + 8ull;
    c->x[3] = (uint64_t)(v18 + 0xc0u);
    c->x[4] = (uint64_t)(v18 + 0x60u);
    t40_tailcall_hle(c, hle_game_02aaa670, 0x02aaa670ull);
}

// 32. 0x02afa4a0 (46 insns, pure leaf!): gsys::ModelScene::collectViewBucketMask
ACNH_HOT void hle_game_02afa4a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)c->x[1];
    uint32_t cap = m_ld32(m, x0 + 0x120u);
    uint32_t arr = m_ldp32(m, x0 + 0x128u);
    uint32_t ent = (cap > (uint32_t)w1)
                 ? (uint32_t)((int64_t)arr + (int64_t)w1 * 0x3d8LL)
                 : arr;

    uint32_t mask = 0u;
    if ((int32_t)m_ld32(m, ent + 0x214u) >= 1) mask  = m_ld32(m, ent + 0x1f8u);
    if ((int32_t)m_ld32(m, ent + 0x254u) >  0) mask |= m_ld32(m, ent + 0x238u);
    if ((int32_t)m_ld32(m, ent + 0x294u) >= 1) mask |= m_ld32(m, ent + 0x278u);
    if ((int32_t)m_ld32(m, ent + 0x2d4u) >= 1) mask |= m_ld32(m, ent + 0x2b8u);
    if ((int32_t)m_ld32(m, ent + 0x314u) >= 1) mask |= m_ld32(m, ent + 0x2f8u);
    if ((int32_t)m_ld32(m, ent + 0x35cu) >  0) mask |= m_ld32(m, ent + 0x340u);
    if ((int32_t)m_ld32(m, ent + 0x39cu) >= 1) mask |= m_ld32(m, ent + 0x380u);
    c->x[0] = (uint64_t)mask;
}

// 33. 0x029e7ed0 (45 insns): agl::lght::LightPrePass::calcGlobal
ACNH_HOT void hle_game_029e7ed0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    if ((m_ld32(m, x19 + 0x260u) & 1u) == 0u) {
        int32_t n = (int32_t)m_ld32(m, x19 + 0x268u);
        if (n != 0) {
            uint32_t p = m_ldp32(m, x19 + 0x270u);
            uint32_t cnt = (uint32_t)n;
            for (uint32_t i = 0u; i < cnt; i++, p += 8u) {
                c->x[0] = m_ld64(m, p);
                t40_call_hle(c, hle_game_029e70d0, 0x029e70d0ull, 0x029e7f04ull);
            }
        }
    } else {
        uint32_t n = m_ld32(m, x19 + 0x28u);
        m_st32(m, x19 + 0x268u, 0u);
        if (n != 0u) {
            uint32_t p = m_ldp32(m, x19 + 0x30u);
            for (uint32_t i = 0u; i < n; i++, p += 8u) {
                uint32_t obj = m_ldp32(m, p);
                if (m_ld8(m, obj + 0x58u) != 0u) {
                    c->x[0] = (uint64_t)obj;
                    t40_call_hle(c, hle_game_029e70d0, 0x029e70d0ull, 0x029e7f30ull);
                    int32_t cur = (int32_t)m_ld32(m, x19 + 0x268u);
                    int32_t cap = (int32_t)m_ld32(m, x19 + 0x26cu);
                    if (cur < cap) {
                        uint32_t dst = m_ldp32(m, x19 + 0x270u);
                        m_st64(m, (uint32_t)((int64_t)dst + ((int64_t)cur << 3)), m_ld64(m, p));
                        m_st32(m, x19 + 0x268u, (uint32_t)(cur + 1));
                    }
                }
            }
        }
        m_st32(m, x19 + 0x260u, m_ld32(m, x19 + 0x260u) & 0xfffffffeu);
    }

    c->x[0] = (uint64_t)(x19 + 0x38u);
    t40_tailcall(c, 0x02a0d700ull);
}

// 34. 0x02b21b10 (24 insns): gsys::ModelSceneEnv::calcPostPass2
ACNH_HOT void hle_game_02b21b10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t p2a0 = m_ld64(m, x19 + 0x2a0u);
    if (p2a0 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x930u) != 0u) {
        c->x[0] = p2a0;
        t40_call(c, 0x02a9c1e0ull, 0x02b21b38ull);
    }
    uint64_t p2b0 = m_ld64(m, x19 + 0x2b0u);
    if (p2b0 != 0ull) {
        c->x[0] = p2b0;
        t40_call(c, 0x02a98930ull, 0x02b21b44ull);
    }
    uint64_t p2b8 = m_ld64(m, x19 + 0x2b8u);
    if (p2b8 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x8f0u) != 0u) {
        c->x[0] = p2b8;
        t40_tailcall(c, 0x02a95570ull);
    }
}

// 35. 0x02b1d4e0 (16 insns): gsys::ModelScenePostFx::calcViewLightPrePass
// (Note: p440 / cfg+0x5d0 -> 0x02a2ecd0 is agl::lght::LightPrePass, NOT SSAO — must NOT skip on ssao_cut!)
ACNH_HOT void hle_game_02b1d4e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint64_t p440 = m_ld64(m, x8 + 0x440u);
    if (p440 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x8 + 8u) + 0x5d0u) == 0u) return;

    uint32_t v18 = m_ldp32(m, x1 + 0x18u);
    t40_v_set_f32_zero_hi(c, 0u, m_ldf32(m, v18 + 0x140u));
    t40_v_set_f32_zero_hi(c, 1u, m_ldf32(m, v18 + 0x144u));
    t40_v_set_f32_zero_hi(c, 2u, m_ldf32(m, v18 + 0x148u));
    t40_v_set_f32_zero_hi(c, 3u, m_ldf32(m, v18 + 0x14cu));
    c->x[0] = p440;
    c->x[1] = (uint64_t)m_ld8(m, x1 + 8u);
    c->x[2] = (uint64_t)v18;
    c->x[3] = (uint64_t)(v18 + 0xc0u);
    c->x[4] = (uint64_t)(v18 + 0x15cu);
    t40_tailcall_hle(c, hle_game_02a2ecd0, 0x02a2ecd0ull);
}

// 36. 0x02b190d0 (42 insns): gsys::ModelSceneLight::calcGlobal1
ACNH_HOT void hle_game_02b190d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t p290 = m_ldp32(m, x19 + 0x290u);
    if (p290 != 0u &&
        m_ld8(m, m_ldp32(m, x19 + 8u) + 0x610u) != 0u &&
        m_ld8(m, p290 + 0x468u) != 0u) {
        c->x[0] = m_ld64(m, x19 + 0x298u);
        t40_call(c, 0x02a7b100ull, 0x02b19104ull);
    }

    uint64_t p2a8 = m_ld64(m, x19 + 0x2a8u);
    if (p2a8 != 0ull) {
        uint32_t cfg = m_ldp32(m, x19 + 8u);
        if (m_ld8(m, cfg + 0x14a0u) != 0u && m_ld8(m, cfg + 0x610u) != 0u) {
            c->x[0] = p2a8;
            t40_call(c, 0x02a7a0b0ull, 0x02b19128ull);
        }
    }

    uint64_t p2a0 = m_ld64(m, x19 + 0x2a0u);
    if (p2a0 != 0ull) {
        uint32_t cfg = m_ldp32(m, x19 + 8u);
        if (m_ld8(m, cfg + 0x1580u) != 0u && m_ld8(m, cfg + 0x610u) != 0u) {
            c->x[0] = p2a0;
            t40_call(c, 0x02a85ee0ull, 0x02b1914cull);
        }
    }

    uint64_t p2b8 = m_ld64(m, x19 + 0x2b8u);
    if (p2b8 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x630u) != 0u) {
        c->x[0] = p2b8;
        t40_tailcall(c, 0x02a84e10ull);
    }
}

// 37. 0x02b1e980 (41 insns): gsys::ModelScenePostFx::calcViewLightProbe
// (Note: p430 / cfg+0x490 is LightProbe, and 0x02acd1b0 is literally a 1-insn `ret`.
//  In production, skip the dead 0x02a25050 + stack memcpy + 0x02acd1b0, preserving only
//  0x029a6c70's lazy projection matrix rebuild when proj+8 or proj+9 is dirty.)
ACNH_HOT void hle_game_02b1e980(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x490u) == 0u) return;
    uint32_t p430 = m_ldp32(m, x20 + 0x430u);
    if (p430 == 0u || m_ld8(m, p430 + 0x218u) == 0u) return;

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t proj = (uint32_t)t40_inline_02a25090(m, m_ldp32(m, x19 + 0x3d0u));
    if (__builtin_expect((m_ld8(m, proj + 8u) | m_ld8(m, proj + 9u)) != 0u, 0)) {
        c->x[0] = (uint64_t)proj;
        t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02b1e9c0ull);
    }
#else
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = t40_inline_02a25090(m, m_ldp32(m, x19 + 0x3d0u));
    t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02b1e9c0ull);
    memcpy(m + sp32 + 0x30u, m + (uint32_t)c->x[0], 0x40u);

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t40_call_hle(c, hle_game_02a25050, 0x02a25050ull, 0x02b1e9e8ull);
    memcpy(m + sp32 + 0x00u, m + (uint32_t)c->x[0] + 8u, 0x30u);

    c->x[0] = m_ld64(m, x20 + 0x430u);
    c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    c->x[3] = (uint64_t)sp32;
    t40_call_hle(c, hle_game_02acd1b0, 0x02acd1b0ull, 0x02b1ea14ull);

    c->sp = saved_sp;
#endif
}

// 38. 0x02b1cd80 (39 insns): gsys::ModelScenePostFx::calcGlobal4 (LightProbe + CubeMapMgr)
ACNH_HOT void hle_game_02b1cd80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    int32_t n = (int32_t)m_ld32(m, x19 + 0x650u);
    if (n != 0) {
        uint32_t src = m_ldp32(m, x19 + 0x658u);
        uint32_t cnt = (uint32_t)n;
        for (uint32_t i = 0u; i < cnt; i++, src += 8u) {
            uint64_t val  = m_ld64(m, src);
            int32_t  slot = (int32_t)t40_atomic_fetch_add32(c, x19 + 0x660u, 1u);
            uint32_t dst  = m_ldp32(m, x19 + 0x668u);
            m_st64(m, (uint32_t)((int64_t)dst + ((int64_t)slot << 3)), val);
        }
    }

    if (m_ld8(m, m_ldp32(m, x19 + 8u) + 0x490u) != 0u) {
        uint32_t p430 = m_ldp32(m, x19 + 0x430u);
        if (p430 != 0u && m_ld8(m, p430 + 0x218u) != 0u) {
            c->x[0] = (uint64_t)p430;
            t40_call_hle(c, hle_game_02acd1a0, 0x02acd1a0ull, 0x02b1cdf0ull);
        }
    }

    uint64_t p418 = m_ld64(m, x19 + 0x418u);
    if (p418 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x530u) != 0u) {
        c->x[0] = p418;
        t40_tailcall_hle(c, hle_game_02b20570, 0x02b20570ull);
    }
}

// 39. 0x02b53020 (33 insns, pure leaf!): gsys::EffectMgr::hasGroupMaskB
ACNH_HOT void hle_game_02b53020(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    int32_t  w2 = (int32_t)c->x[2];
    uint32_t w3 = (uint32_t)c->x[3];

    for (int32_t i = 0; i < w2; i++) {
        int32_t  gidx = (int32_t)m_ld32(m, x1 + ((uint32_t)i << 2));
        uint32_t ent  = (uint32_t)((int64_t)x0 + (int64_t)gidx * 0x50LL);
        if (((uint32_t)m_ld16(m, ent + 0x53cu) & w3) != 0u ||
            ((uint32_t)m_ld16(m, ent + 0x53eu) & w3) != 0u ||
            ((uint32_t)m_ld16(m, ent + 0x540u) & w3) != 0u) {
            c->x[0] = 1ull;
            return;
        }
    }
    if (((uint32_t)m_ld16(m, x0 + 0x18ecu) & w3) != 0u ||
        ((uint32_t)m_ld16(m, x0 + 0x18eeu) & w3) != 0u ||
        ((uint32_t)m_ld16(m, x0 + 0x18f0u) & w3) != 0u) {
        c->x[0] = 1ull;
        return;
    }
    c->x[0] = 0ull;
}

// 40. 0x02b21c40 (33 insns): gsys::ModelSceneEnv::calcViewPost2
ACNH_HOT void hle_game_02b21c40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t cfg = m_ldp32(m, x20 + 8u);
    if (m_ld8(m, cfg + 0x8b0u) != 0u) {
        uint32_t p288 = m_ldp32(m, x20 + 0x288u);
        if (p288 != 0u && m_ld8(m, p288 + 0x7d8u) != 0u) {
            uint32_t vid = (uint32_t)m_ld8(m, x19 + 8u);
            if ((m_ld32(m, p288 + 8u) & (1u << (vid & 31u))) != 0u) {
                c->x[0] = (uint64_t)p288;
                c->x[1] = (uint64_t)vid;
                t40_call_hle(c, hle_game_02a69790, 0x02a69790ull, 0x02b21c8cull);
                cfg = m_ldp32(m, x20 + 8u);
            }
        }
    }
    if (m_ld8(m, cfg + 0x950u) != 0u) {
        uint64_t p2c0 = m_ld64(m, x20 + 0x2c0u);
        if (p2c0 != 0ull && (m_ld8(m, x20 + 0x280u) & 1u) == 0u) {
            c->x[0] = p2c0;
            c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
            t40_tailcall(c, 0x02a93a30ull);
        }
    }
}

// 41. 0x02b191c0 (12 insns): gsys::ModelSceneLight::calcView6
ACNH_HOT void hle_game_02b191c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint64_t p288 = m_ld64(m, x8 + 0x288u);
    if (p288 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x8 + 8u) + 0x850u) == 0u) return;

    uint64_t v18 = m_ld64(m, x1 + 0x18u);
    c->x[0] = p288;
    c->x[1] = (uint64_t)m_ld8(m, x1 + 8u);
    c->x[2] = v18;
    c->x[3] = v18 + 0xc0ull;
    t40_tailcall_hle(c, hle_game_02a7cd60, 0x02a7cd60ull);
}

// 42. 0x02b19ce0 (30 insns): gsys::ModelSceneLight::calcPostPass3
ACNH_HOT void hle_game_02b19ce0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t p280 = m_ld64(m, x19 + 0x280u);
    if (p280 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x910u) != 0u) {
        c->x[0] = p280;
        t40_call(c, 0x02a62b40ull, 0x02b19d08ull);
    }
    uint64_t p288 = m_ld64(m, x19 + 0x288u);
    if (p288 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x850u) != 0u) {
        c->x[0] = p288;
        t40_call(c, 0x02a7d250ull, 0x02b19d20ull);
    }
    uint64_t p2a8 = m_ld64(m, x19 + 0x2a8u);
    if (p2a8 != 0ull) {
        uint32_t cfg = m_ldp32(m, x19 + 8u);
        if (m_ld8(m, cfg + 0x14a0u) != 0u && m_ld8(m, cfg + 0x610u) != 0u) {
            c->x[0] = p2a8;
            t40_tailcall(c, 0x02a7a260ull);
        }
    }
}

// 43. 0x02b1ef60 (29 insns): gsys::ModelScenePostFx::calcPostPass0 (3x direct weak HLEs!)
// Note: all 3 callees (0x02a8f6c0, 0x02a88870, 0x02acd1c0) are verified 1-insn `ret` stubs in ACNH v1.0.0.
ACNH_HOT void hle_game_02b1ef60(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)c;
    return;
#else
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t p450 = m_ld64(m, x19 + 0x450u);
    if (p450 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x690u) != 0u) {
        c->x[0] = p450;
        t40_call_hle(c, hle_game_02a8f6c0, 0x02a8f6c0ull, 0x02b1ef88ull);
    }
    uint64_t p428 = m_ld64(m, x19 + 0x428u);
    if (p428 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x670u) != 0u) {
        c->x[0] = p428;
        t40_call_hle(c, hle_game_02a88870, 0x02a88870ull, 0x02b1efa0ull);
    }
    if (m_ld8(m, m_ldp32(m, x19 + 8u) + 0x490u) != 0u) {
        uint32_t p430 = m_ldp32(m, x19 + 0x430u);
        if (p430 != 0u && m_ld8(m, p430 + 0x218u) != 0u) {
            c->x[0] = (uint64_t)p430;
            t40_tailcall_hle(c, hle_game_02acd1c0, 0x02acd1c0ull);
        }
    }
#endif
}

// 44. 0x02b1d520 (27 insns): gsys::ModelScenePostFx::calcView7
ACNH_HOT void hle_game_02b1d520(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    if ((m_ld8(m, x19 + 0x3c8u) & 4u) != 0u) {
        uint64_t p448 = m_ld64(m, x20 + 0x448u);
        if (p448 != 0ull && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x470u) != 0u) {
            c->x[0] = p448;
            t40_call_hle(c, hle_game_02a52940, 0x02a52940ull, 0x02b1d554ull);
        }
    }
    uint64_t p450 = m_ld64(m, x20 + 0x450u);
    if (p450 != 0ull && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x690u) != 0u) {
        uint64_t v18 = m_ld64(m, x19 + 0x18u);
        c->x[0] = p450;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        c->x[2] = v18 + 0x60ull;
        t40_tailcall(c, 0x02a8f680ull);
    }
}

// 45. 0x02b21bd0 (27 insns): gsys::ModelSceneEnv::calcPostPass0 (2x direct weak HLEs!)
ACNH_HOT void hle_game_02b21bd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t cfg = m_ldp32(m, x19 + 8u);
    if (m_ld8(m, cfg + 0x8b0u) != 0u) {
        uint32_t p288 = m_ldp32(m, x19 + 0x288u);
        if (p288 != 0u && m_ld8(m, p288 + 0x7d8u) != 0u && m_ld32(m, p288 + 8u) != 0u) {
            c->x[0] = (uint64_t)p288;
            t40_call_hle(c, hle_game_02a69780, 0x02a69780ull, 0x02b21c08ull);
            cfg = m_ldp32(m, x19 + 8u);
        }
    }
    if (m_ld8(m, cfg + 0x950u) != 0u) {
        uint64_t p2c0 = m_ld64(m, x19 + 0x2c0u);
        if (p2c0 != 0ull && (m_ld8(m, x19 + 0x280u) & 1u) == 0u) {
            c->x[0] = p2c0;
            t40_tailcall_hle(c, hle_game_02a93a20, 0x02a93a20ull);
        }
    }
}

// 46. 0x02b18c90 (21 insns): gsys::ModelSceneLight::calcGlobal0
ACNH_HOT void hle_game_02b18c90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t p280 = m_ld64(m, x19 + 0x280u);
    if (p280 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x19 + 8u) + 0x910u) == 0u) return;

    c->x[0] = p280;
    t40_call(c, 0x02a62320ull, 0x02b18cb8ull);

    uint64_t p2e0 = m_ld64(m, x19 + 0x2e0u);
    if (p2e0 != 0ull) {
        c->x[0] = p2e0;
        t40_call(c, 0x02b18cf0ull, 0x02b18cc4ull);
    }
    uint64_t p2e8 = m_ld64(m, x19 + 0x2e8u);
    if (p2e8 != 0ull) {
        c->x[0] = p2e8;
        t40_tailcall(c, 0x02b18ee0ull);
    }
}

// 47. 0x02b1e920 (12 insns): gsys::ModelScenePostFx::calcView8b
ACNH_HOT void hle_game_02b1e920(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint64_t p428 = m_ld64(m, x8 + 0x428u);
    if (p428 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x8 + 8u) + 0x670u) == 0u) return;

    c->x[0] = p428;
    c->x[1] = (uint64_t)m_ld8(m, x1 + 8u);
    c->x[2] = m_ld64(m, x1 + 0x18u) + 0x60ull;
    t40_tailcall(c, 0x02a887b0ull);
}

// 48. 0x02b1d590 (21 insns): gsys::ModelScenePostFx::calcPostPass1 (LightMap + LightPrePass)
// (Note: p448 is LightMap and p440 is LightPrePass — neither is SSAO!)
ACNH_HOT void hle_game_02b1d590(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t p448 = m_ld64(m, x19 + 0x448u);
    if (p448 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x470u) != 0u) {
        c->x[0] = p448;
        t40_call_hle(c, hle_game_02a53680, 0x02a53680ull, 0x02b1d5b8ull);
    }
    uint64_t p440 = m_ld64(m, x19 + 0x440u);
    if (p440 != 0ull && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x5d0u) != 0u) {
        c->x[0] = p440;
        t40_tailcall_hle(c, hle_game_02a2ed20, 0x02a2ed20ull);
    }
}

// 49. 0x02b191f0 (19 insns): gsys::ModelSceneLight::calcView0
ACNH_HOT void hle_game_02b191f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint64_t p280 = m_ld64(m, x8 + 0x280u);
    if (p280 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x8 + 8u) + 0x910u) == 0u) return;

    uint32_t sub  = (uint32_t)m_ld8(m, x1 + 0x3cbu);
    uint32_t base = m_ldp32(m, x1 + 0x18u) + sub * 0x410u;
    t40_v_set_f32_zero_hi(c, 0u, m_ldf32(m, base + 0x140u));
    t40_v_set_f32_zero_hi(c, 1u, m_ldf32(m, base + 0x144u));
    t40_v_set_f32_zero_hi(c, 2u, m_ldf32(m, base + 0x148u));
    t40_v_set_f32_zero_hi(c, 3u, m_ldf32(m, base + 0x14cu));
    c->x[0] = p280;
    c->x[1] = (uint64_t)m_ld8(m, x1 + 8u);
    c->x[2] = (uint64_t)base;
    c->x[3] = (uint64_t)(base + 0xc0u);
    c->x[4] = (uint64_t)(base + 0x15cu);
    t40_tailcall_hle(c, hle_game_02a62a80, 0x02a62a80ull);
}

// 50. 0x02b18c40 (18 insns): gsys::ModelSceneLight::calcGlobal2
ACNH_HOT void hle_game_02b18c40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];

    uint64_t p288 = m_ld64(m, x19 + 0x288u);
    if (p288 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x19 + 8u) + 0x850u) == 0u) return;

    c->x[0] = m_ld64(m, x1 + 0x350u);
    c->x[2] = p288;
    t40_call(c, 0x02b3fa80ull, 0x02b18c6cull);

    c->x[0] = m_ld64(m, x19 + 0x288u);
    t40_tailcall(c, 0x02a7cd50ull);
}

// 51. 0x02b49c30 (17 insns): gsys::ModelScene::calcPostPass1Sub
ACNH_HOT void hle_game_02b49c30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld8(m, x19 + 0x7b0u) == 0u) return;

    uint32_t x20 = x19 + 0xc40u;
    c->x[0] = (uint64_t)x20;
    t40_call_hle(c, hle_game_02a53680, 0x02a53680ull, 0x02b49c54ull);

    c->x[0] = (uint64_t)x20;
    c->x[1] = 0ull;
    c->x[2] = 1ull;
    c->x[3] = (uint64_t)(x19 + 0x68u);
    t40_tailcall(c, 0x02a536c0ull);
}

// 52. 0x02af9410 (140 insns): gsys::ModelJobQueue::dispatch
// (Note: 0x02a25050 agl::lyr::Layer::getCamera is already registered in t42_main_outside.c
//  and invoked directly via T40_WEAK_FALLBACK / T36_WEAK_FALLBACK.)
ACNH_HOT void hle_game_02af9410(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];
    int32_t  w19 = (int32_t)c->x[4];
    int32_t  w5  = (int32_t)c->x[5];

    uint32_t core_mask = w2 & 7u;
    if (x1 == 0ull) {
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)w21;
        c->x[2] = 0xffffffffull;
        c->x[3] = 0ull;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_tailcall_hle(c, hle_game_02af9640, 0x02af9640ull);
        return;
    }

    int32_t w25 = (int32_t)((uint32_t)w5 + ((uint32_t)w5 << 1));
    int32_t w8  = w19 - 1;
    int32_t w10 = t40_sdiv32(w8 + w25, w25);
    int32_t lim = (int32_t)(uint32_t)m_ld16(m, x22 + 0xecu);
    if (w10 > lim) {
        w25 = t40_sdiv32(w8 + lim, lim);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave L -> E7 upgrade: On Wii U (__WIIU__), balance Stage 1/2 ModelJobQueue granularity at
    // up to 24 jobs (8 batches * 3 strided subs = 8 chunks/core across 3 cores instead of 4),
    // clamped safely to both FixedSizeJQ remaining capacity (jq+0xb0 - jq+0xc0) and job-pool
    // capacity (x22+0xd8 - x22+0xd0) so FixedSizeJQ can NEVER overflow while visiting [0..w19)
    // strictly once! Host tests (!__WIIU__) keep the 4-batch (12-job) target.
    // Guarded #ifndef GAME_HOT_HLE_STANDALONE so Unicorn tests stay bit-exact.
    if (w19 > 9 && w25 > 0) {
#ifdef __WIIU__
        uint32_t max_b = 8u;
#else
        uint32_t max_b = 4u;
#endif
        uint32_t jq_va    = x22 + 8u;
        uint32_t jq_cap   = m_ld32(m, jq_va + 0xb0u);
        uint32_t jq_used  = m_ld32(m, jq_va + 0xc0u);
        uint32_t pool_cap = m_ld32(m, x22 + 0xd8u);
        uint32_t pool_cur = m_ld32(m, x22 + 0xd0u);
        if (jq_cap != 0u) {
            uint32_t jq_free = (jq_cap > jq_used) ? (jq_cap - jq_used) : 0u;
            uint32_t jq_b    = jq_free / 3u;
            if (jq_b < max_b) max_b = jq_b;
        }
        if (pool_cap != 0u) {
            uint32_t pl_free = (pool_cap > pool_cur) ? (pool_cap - pool_cur) : 0u;
            uint32_t pl_b    = pl_free / 3u;
            if (pl_b < max_b) max_b = pl_b;
        }
        if (max_b == 0u) max_b = 1u;
        int32_t coarse_w25 = (int32_t)(((uint32_t)w19 + max_b - 1u) / max_b);
        if (w25 < coarse_w25) w25 = coarse_w25;
    }
#endif

    if (w19 != 0) {
        int32_t w20 = 0;
        uint32_t jq = x22 + 8u;
        for (;;) {
            int32_t w24 = (int32_t)((uint32_t)w20 + (uint32_t)w25);
            int32_t w27 = (w24 > w19) ? w19 : w24;
            for (uint32_t sub = 0u; sub < 3u; sub++) {
                int32_t  cur = (int32_t)m_ld32(m, x22 + 0xd0u);
                uint32_t cap = m_ld32(m, x22 + 0xd8u);
                uint32_t arr = m_ldp32(m, x22 + 0xe0u);
                uint32_t ent = (cap > (uint32_t)cur)
                             ? (uint32_t)((int64_t)arr + (int64_t)cur * 0x30LL)
                             : arr;
                m_st32(m, ent + 0x20u, w21);
                m_st32(m, ent + 0x24u, sub);
                m_st32(m, ent + 0x28u, (uint32_t)w20);
                m_st32(m, ent + 0x2cu, (uint32_t)w27);

                int32_t  cur2 = (int32_t)m_ld32(m, x22 + 0xd0u);
                uint32_t arr2 = m_ldp32(m, x22 + 0xe0u);
                m_st32(m, x22 + 0xd0u, (uint32_t)(cur2 + 1));
                uint32_t cap2 = m_ld32(m, x22 + 0xd8u);
                uint32_t job  = (cap2 > (uint32_t)cur2)
                              ? (uint32_t)((int64_t)arr2 + (int64_t)cur2 * 0x30LL)
                              : arr2;
                c->x[0] = (uint64_t)jq;
                c->x[1] = (uint64_t)job;
                t40_call(c, 0x029b6340ull,
                         (sub == 0u) ? 0x02af9510ull : ((sub == 1u) ? 0x02af955cull : 0x02af95a4ull));
            }
            w20 = w27;
            if (w24 >= w19) break;
        }
    }

    c->x[0] = x1;
    c->x[1] = 0x03927c85ull; // "ModelJobQueue::update"
    c->x[2] = (uint64_t)(x22 + 8u);
    c->x[3] = (uint64_t)core_mask;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    t40_tailcall(c, 0x029b6b90ull);
}

// ============================================================================
// SECTION E: Wave I Eng 3 — Render/JQ Hot Leaf HLE & PlanarRefl Strike (22 PCs)
// ============================================================================

// 53. 0x02ae0880 (75 insns, exported for t26; called 28x/view): ViewEnv screen-size UBO update
ACNH_HOT void hle_game_02ae0880(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x0       = (uint32_t)c->x[0];
    uint32_t w1       = (uint32_t)c->x[1];
    uint32_t x2       = (uint32_t)c->x[2];
    uint32_t x3       = (uint32_t)c->x[3];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    float a0 = m_ldf32(m, x2 + 0u);
    float a1 = m_ldf32(m, x2 + 4u);
    float r0 = (a0 > 0.0f) ? (1.0f / a0) : 0.0f;
    float r1 = (a1 > 0.0f) ? (1.0f / a1) : 0.0f;
    m_stf32(m, sp32 + 0x10u, a0);
    m_stf32(m, sp32 + 0x14u, a1);
    m_stf32(m, sp32 + 0x18u, r0);
    m_stf32(m, sp32 + 0x1cu, r1);

    float b0 = m_ldf32(m, x3 + 0u);
    float b1 = m_ldf32(m, x3 + 4u);
    float q0 = (b0 > 0.0f) ? (1.0f / b0) : 0.0f;
    float q1 = (b1 > 0.0f) ? (1.0f / b1) : 0.0f;
    m_stf32(m, sp32 + 0x00u, b0);
    m_stf32(m, sp32 + 0x04u, b1);
    m_stf32(m, sp32 + 0x08u, q0);
    m_stf32(m, sp32 + 0x0cu, q1);

    uint32_t base = m_ldp32(m, x0 + 0x18u);
    uint32_t cnt  = m_ld32(m, x0 + 0x10u);
    uint32_t x21  = (cnt > w1) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)w1 * 0x410LL) : base;
    uint32_t x19  = x21 + 0x390u;

    uint64_t x20 = m_ld64(m, x21 + 0x3a0u);
    (void)t40_call_ubo_vfn20(c, x19, 0x02ae092cull);
    (void)t40_call_ubo_vfn20(c, x19, 0x02ae093cull);
    c->x[0] = (uint64_t)x19;
    c->x[1] = x20;
    c->x[2] = 8ull;
    c->x[3] = (uint64_t)(sp32 + 0x10u);
    c->x[4] = 0ull;
    c->x[5] = 1ull;
    t40_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x02ae0958ull);

    x20 = m_ld64(m, x21 + 0x3a0u);
    (void)t40_call_ubo_vfn20(c, x19, 0x02ae096cull);
    (void)t40_call_ubo_vfn20(c, x19, 0x02ae097cull);
    c->x[0] = (uint64_t)x19;
    c->x[1] = x20;
    c->x[2] = 9ull;
    c->x[3] = (uint64_t)sp32;
    c->x[4] = 0ull;
    c->x[5] = 1ull;
    t40_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x02ae0998ull);

    c->sp = saved_sp;
}

// 54. 0x028f0120 (193 insns): nn::vfx::System::CalculateEmitterSet
#ifndef GAME_HOT_HLE_STANDALONE
static void t40_calc_emitter_set_impl(Cpu *c, const T40VfxGroupCtx *grp_ctx) {
#else
ACNH_HOT void hle_game_028f0120(Cpu *c) {
#endif
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    int32_t  w21 = (int32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
    float    s0  = t40_v_get_f32(c, 0u);
    int32_t  w22 = (int32_t)m_ld32(m, x19 + 0x24u);

    if (!(s0 == 0.0f)) {
        uint32_t arr  = m_ldp32(m, x20 + 0x230u);
        uint32_t slot = arr + (uint32_t)((int64_t)w21 << 3);
        uint64_t mask = 1ull << ((uint32_t)w22 & 63u);
        m_st64(m, slot, m_ld64(m, slot) | mask);
    }

    int skip_calc = 0;
    if (m_ld8(m, x19 + 0x1au) != 1u) {
        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    else if (s0 > 0.0f && s0 <= 2.0f && (uint32_t)w22 < 64u) {
        // Wave O Cut C4 Part B + Wave Q16 B#8 + Wave U Eng U5 + Wave W Eng W7:
        // Zero-flicker staggered VFX decimation strictly for mature, steady-state, distant
        // (> 35.0u from cam.at), looping, world-space non-following background ambient emitters.
        // GPU ring buffers ([em + 0x30] / [em + 0xc0]) are ONLY swapped when w3 != 0 inside
        // 0x028cfb70, so skipped steady-state frames keep the last valid GPU particle buffer
        // intact while still accumulating st & fl -> ZERO flicker and ZERO blank frames!
        //
        // STRICTLY shielded at 100% native 30 Hz (cadence = 1):
        //   - Any cutscene/dialogue (`t40_in_event_cutscene(m)` unless `acnh_perf_outdoor_dialogue_ev_active()`,
        //     which still strictly requires `dsq > 1225.0f`, `fin838 == 0`, `follow793 == 1`)
        //   - Any `!steady_state` ESET (eliminates kill-timer [x19+0x178] & mRingIndex +0x9a0
        //     corruption on fade-out / delay-kill / manual-emit frames!)
        //   - Any non-3D-world / UI group (`(world_mask & (1ull << w22)) == 0ull`) or missing cam
        //   - Any foreground ESET within 35.0u (`dsq <= 1225.0f`, protects Player & nearby NPC
        //     `Mnp_*` emotions, tools, footsteps, splashes) or zero/non-finite origin
        //   - Any ESET whose `x19+0x160` emitter list (bounded <= 16 nodes) contains an emitter with:
        //       * `fin838 != 0` (`cfg+0x838`, short-lived finite burst like `Mnp_*`), OR
        //       * `follow793 != 1` (`cfg+0x793`, nn::vfx::ParticleFollowType: 0 = Emitter full follow,
        //         2 = Pos follow; only 1 = None is detached world-space ambient!), OR
        //       * `mode792 == 2` (`cfg+0x792`, GPU-SO), OR
        //       * delayed start not yet past `start_frame` (`cfg+0x83c` vs `em+0x44` `mFrame`), OR
        //       * emitter-local fade-out active (`em+0x68c != 0`)
        T40VfxGroupCtx local_ctx;
        const T40VfxGroupCtx *ctx = grp_ctx;
        if (!ctx) {
            t40_vfx_prepare_group_ctx(m, &local_ctx);
            ctx = &local_ctx;
        }
        if (ctx->can_decimate && ((ctx->world_mask & (1ull << (uint32_t)w22)) != 0ull)) {
            uint32_t gov       = ctx->gov;
            float    es_age    = m_ldf32(m, x19 + 0x58u);
            uint64_t head_em64 = m_ld64(m, x19 + 0x160u);
            bool     steady_state = (gov >= 1u) &&
                                    (es_age >= 2.0f) &&
                                    (m_ld64(m, x19 + 0x170u) == 0ull) &&
                                    (m_ld8(m,  x19 + 0x19u) == 0u) &&
                                    (m_ld8(m,  x19 + 0x1cu) != 0u) &&
                                    (m_ld8(m,  x19 + 0x1eu) == 0u) &&
                                    ((int32_t)m_ld32(m, x19 + 0x18cu) >= 1) &&
                                    (m_ld32(m, x19 + 0x240u) != 0u) &&
                                    (head_em64 != 0ull);
            if (steady_state) {
                float ex = m_ldf32(m, x19 + 0xa0u);
                float ey = m_ldf32(m, x19 + 0xa4u);
                float ez = m_ldf32(m, x19 + 0xa8u);
                if (isfinite(ex) && isfinite(ey) && isfinite(ez) &&
                    !(ex == 0.0f && ey == 0.0f && ez == 0.0f)) {
                    float dx  = ex - ctx->ax;
                    float dy  = ey - ctx->ay;
                    float dz  = ez - ctx->az;
                    float dsq = (dx * dx) + (dy * dy) + (dz * dz);
                    if (dsq > 1225.0f) { // strictly > 35.0u from cam.at (distant background only!)
                        bool     shield   = false;
                        uint64_t cur_em64 = head_em64;
                        uint32_t em_steps = 0u;
                        while (cur_em64 != 0ull) {
                            if (em_steps >= 16u || !t40_va_ok(cur_em64, 0x690ull)) {
                                shield = true;
                                break;
                            }
                            uint32_t em    = (uint32_t)cur_em64;
                            uint64_t cfg64 = m_ld64(m, em + 0xa0u);
                            if (!t40_va_ok(cfg64, 0x848ull)) {
                                shield = true;
                                break;
                            }
                            uint32_t cfg       = (uint32_t)cfg64;
                            uint8_t  mode792   = m_ld8(m, cfg + 0x792u);
                            uint8_t  follow793 = m_ld8(m, cfg + 0x793u);
                            uint8_t  fin838    = m_ld8(m, cfg + 0x838u);
                            uint32_t start_f   = m_ld32(m, cfg + 0x83cu);
                            float    em_frame  = m_ldf32(m, em + 0x44u);
                            bool     delayed   = (start_f != 0u) ? !(em_frame > (float)start_f)
                                                                 : !(em_frame >= 0.0f);
                            if (fin838 != 0u ||
                                follow793 != 1u ||
                                mode792 == 2u ||
                                delayed ||
                                m_ld8(m, em + 0x68cu) != 0u) {
                                shield = true;
                                break;
                            }
                            cur_em64 = m_ld64(m, em + 0x80u);
                            em_steps++;
                        }
                        if (!shield && em_steps != 0u) {
                            uint32_t frame   = ctx->frame;
                            uint32_t cadence = 2u;
                            uint32_t phase   = (frame ^ ((x19 >> 6) & 1u)) & 1u;
                            if (gov >= 3u && es_age >= 4.0f && !ctx->cam_cut) {
                                bool off_cam = false;
                                if (ctx->has_view && dsq > 2025.0f) { // strictly off-camera > 45.0u
                                    float vx = ((ctx->r0[0] * ex) + (ctx->r0[1] * ey)) +
                                               ((ctx->r0[2] * ez) + ctx->r0[3]);
                                    float nz = -(((ctx->r2[0] * ex) + (ctx->r2[1] * ey)) +
                                                 ((ctx->r2[2] * ez) + ctx->r2[3]));
                                    if (isfinite(vx) && isfinite(nz)) {
                                        float nz_pos = (nz > 0.0f) ? nz : 0.0f;
                                        off_cam = (nz < -12.0f) || (fabsf(vx) > (0.85f * nz_pos) + 16.0f);
                                    }
                                }
                                if (dsq > 5625.0f || off_cam) { // > 75.0u OR strictly off-camera > 45.0u: 5 Hz
                                    cadence = 6u;
                                    phase   = (frame + ((x19 >> 6) & 0xffu)) % 6u;
                                } else { // 35.0u < dist <= 75.0u on-screen: 10 Hz
                                    cadence = 3u;
                                    phase   = (frame + ((x19 >> 6) & 0xffu)) % 3u;
                                }
                            }
                            if (phase != 0u) {
                                m_st32(m, x19 + 0x54u, 0u);
                                skip_calc = 1;
                            } else {
                                t40_v_set_f32_zero_hi(c, 0u, (float)cadence * s0);
                            }
                        }
                    }
                }
            }
        }
    }
#endif
    if (!skip_calc) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)w3;
        c->x[2] = 0ull;
        c->x[3] = m_ld64(m, x20 + 0x15d0u);
        c->x[4] = (uint64_t)(x20 + 0x16d0u);
        t40_call_hle(c, hle_game_028d34a0, 0x028d34a0ull, 0x028f0194ull);
    }

    int32_t cnt18c = (int32_t)m_ld32(m, x19 + 0x18cu);
    uint8_t b1c    = m_ld8(m, x19 + 0x1cu);
    if (cnt18c >= 1) {
        if (b1c != 0u) {
            uint32_t off_st = (uint32_t)((int64_t)w21 * 0x48LL);
            uint32_t off_fl = (uint32_t)((int64_t)w21 * 0x300LL);
            uint32_t st     = m_ldp32(m, x20 + 0x16c8u) + off_st;

            m_st32(m, st + 0x00u, m_ld32(m, st + 0x00u) + 1u);
            m_st32(m, st + 0x04u, m_ld32(m, st + 0x04u) + m_ld32(m, x19 + 0x18cu));
            m_st32(m, st + 0x08u, m_ld32(m, st + 0x08u) + m_ld32(m, x19 + 0x190u));
            m_st32(m, st + 0x10u, m_ld32(m, st + 0x10u) + m_ld32(m, x19 + 0x198u));
            m_st32(m, st + 0x14u, m_ld32(m, st + 0x14u) + m_ld32(m, x19 + 0x19cu));
            m_st32(m, st + 0x18u, m_ld32(m, st + 0x18u) + m_ld32(m, x19 + 0x1a0u));
            m_st32(m, st + 0x0cu, m_ld32(m, st + 0x0cu) + m_ld32(m, x19 + 0x194u));
            m_st32(m, st + 0x1cu, m_ld32(m, st + 0x1cu) + m_ld32(m, x19 + 0x1a4u));
            m_st32(m, st + 0x20u, m_ld32(m, st + 0x20u) + m_ld32(m, x19 + 0x1a8u));
            m_st32(m, st + 0x24u, m_ld32(m, st + 0x24u) + m_ld32(m, x19 + 0x1acu));
            m_st32(m, st + 0x28u, m_ld32(m, st + 0x28u) + m_ld32(m, x19 + 0x1b0u));
            m_st32(m, st + 0x2cu, m_ld32(m, st + 0x2cu) + m_ld32(m, x19 + 0x1b4u));
            m_st64(m, st + 0x38u, m_ld64(m, st + 0x38u) + m_ld64(m, x19 + 0x1c0u));
            m_st32(m, st + 0x30u, m_ld32(m, st + 0x30u) + m_ld32(m, x19 + 0x1b8u));
            m_st64(m, st + 0x40u, m_ld64(m, st + 0x40u) + m_ld64(m, x19 + 0x1c8u));

            uint32_t fl = m_ldp32(m, x20 + 0x1b8u) + off_fl + (uint32_t)((int64_t)w22 << 2);
            m_st32(m, fl + 0x000u, m_ld32(m, fl + 0x000u) | m_ld32(m, x19 + 0x240u));
            m_st32(m, fl + 0x100u, m_ld32(m, fl + 0x100u) | m_ld32(m, x19 + 0x044u));
            m_st32(m, fl + 0x200u, m_ld32(m, fl + 0x200u) | m_ld32(m, x19 + 0x048u));
            c->x[0] = 1ull;
            return;
        }
    } else if (b1c != 0u) {
        uint32_t mtx = x20 + 0x1918u;
        c->x[0] = (uint64_t)mtx;
        t40_call(c, 0x0320e990ull, 0x028f0398ull);

        uint64_t n_del = m_ld64(m, x20 + 0xc40u);
        uint32_t arr   = m_ldp32(m, x20 + 0xc38u);
        int32_t  n32   = (int32_t)(uint32_t)n_del;
        int      found = 0;
        if (n32 >= 1) {
            for (int64_t i = 0; i < (int64_t)n32; i++) {
                if (m_ld64(m, arr + (uint32_t)(i << 3)) == (uint64_t)x19) {
                    found = 1;
                    break;
                }
            }
        }
        if (!found) {
            m_st64(m, x20 + 0xc40u, n_del + 1ull);
            m_st64(m, arr + (uint32_t)(n_del << 3), (uint64_t)x19);
        }

        c->x[0] = (uint64_t)mtx;
        t40_call(c, 0x0320e9d0ull, 0x028f0410ull);
        c->x[0] = 0ull;
        return;
    }

    c->x[0] = 0x03943c9cull;
    t40_call(c, 0x028dde80ull, 0x028f03d8ull);
    m_st32(m, x19 + 0x34u, 0xffffffffu);
    c->x[0] = 0ull;
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_HOT void hle_game_028f0120(Cpu *c) {
    t40_calc_emitter_set_impl(c, NULL);
}
#endif

// 55. 0x028f0430 (27 insns): nn::vfx::System::CalculateGroup
ACNH_HOT void hle_game_028f0430(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];

    if (m_ld8(m, x20 + 0x1d9u) == 0u) return;
    uint32_t node = m_ldp32(m, (uint32_t)((int64_t)x20 + ((int64_t)w2 << 3)) + 0x438u);
    if (node == 0u) return;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave W Eng W7: Hoist cutscene, camera, world_mask, gov, and frame ONCE per group!
    T40VfxGroupCtx grp_ctx;
    t40_vfx_prepare_group_ctx(m, &grp_ctx);
    uint64_t saved_lr = c->x[30];
#endif
    V128 v8 = c->v[0];
    do {
        uint32_t next = m_ldp32(m, node + 0x1e0u);
        c->v[0] = v8;
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)w21;
        c->x[2] = (uint64_t)node;
        c->x[3] = (uint64_t)w19;
#ifndef GAME_HOT_HLE_STANDALONE
        c->x[30] = 0x028f0480ull;
        t40_calc_emitter_set_impl(c, &grp_ctx);
#else
        t40_call_hle(c, hle_game_028f0120, 0x028f0120ull, 0x028f0480ull);
#endif
        node = next;
    } while (node != 0u);
#ifndef GAME_HOT_HLE_STANDALONE
    c->x[30] = saved_lr;
#endif
}

// 56. 0x02a24400 (4 insns, pure leaf): agl::lyr::DrawMethod::comparePriority
ACNH_HOT void hle_game_02a24400(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t a = m_ld32(m, (uint32_t)c->x[0] + 0x34u);
    uint32_t b = m_ld32(m, (uint32_t)c->x[1] + 0x34u);
    c->x[0] = (uint64_t)(uint32_t)(a - b);
}

// 57. 0x02a27a90 (10 insns, pure leaf): agl::lyr::RenderDisplay::pushLayer
ACNH_HOT void hle_game_02a27a90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    int32_t  cnt = (int32_t)m_ld32(m, x0 + 0x718u);
    int32_t  cap = (int32_t)m_ld32(m, x0 + 0x71cu);
    if (cnt < cap) {
        uint32_t arr = m_ldp32(m, x0 + 0x720u);
        m_st64(m, arr + (uint32_t)((int64_t)cnt << 3), x1);
        m_st32(m, x0 + 0x718u, m_ld32(m, x0 + 0x718u) + 1u);
    }
}

// 58. 0x02a2b8c0 (60 insns): agl::lyr::RenderStep::sortDrawMethods (cocktail shaker sort)
ACNH_HOT void hle_game_02a2b8c0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    int32_t  n  = (int32_t)m_ld32(m, x0 + 8u);
    if (n < 2) return;

    uint32_t x19 = m_ldp32(m, x0 + 0x10u);
    int32_t  w24 = 0;
    int32_t  w23 = n - 1;
    while (w24 < w23) {
        int32_t w25 = w24;
        int32_t w22 = w24;
        int64_t cnt = (int64_t)w23 - (int64_t)w24;
        for (int64_t x26 = 0; x26 < cnt; x26++) {
            uint32_t p = x19 + (uint32_t)(((int64_t)w24 + x26) << 3);
            uint64_t a = m_ld64(m, p);
            uint64_t b = m_ld64(m, p + 8u);
            int32_t  d = (int32_t)(m_ld32(m, (uint32_t)a + 0x34u) - m_ld32(m, (uint32_t)b + 0x34u));
            if (d >= 1) {
                m_st64(m, p,      b);
                m_st64(m, p + 8u, a);
                w22 = w25 + (int32_t)x26;
            }
        }
        if (w22 <= w25) break;

        w23 = w22;
        w24 = w22;
        int64_t x25 = 0;
        do {
            uint32_t p    = x19 + (uint32_t)(((int64_t)w22 + x25) << 3);
            uint64_t prev = m_ld64(m, p - 8u);
            uint64_t cur  = m_ld64(m, p);
            int32_t  d    = (int32_t)(m_ld32(m, (uint32_t)cur + 0x34u) - m_ld32(m, (uint32_t)prev + 0x34u));
            if (d < 0) {
                m_st64(m, p - 8u, cur);
                m_st64(m, p,      prev);
                w24 = w23 + (int32_t)x25;
            }
            x25--;
        } while ((int64_t)w22 + x25 > (int64_t)w25);
        if (w24 == w22) break;
    }
}

// 59. 0x02a27b50 (124 insns): agl::lyr::RenderDisplay::calc (flags + random heapsort)
ACNH_HOT void hle_game_02a27b50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    uint32_t w8 = m_ld32(m, x0 + 0x710u) & 0xfffffe77u;
    if ((w1 & 1u) != 0u) w8 |= 8u;
    if ((w2 & 1u) != 0u) w8 |= 0x20u;
    else                 w8 &= 0xffffffdfu;
    m_st32(m, x0 + 0x710u, w8);
    if ((w8 & 2u) == 0u) return;

    int32_t w21 = (int32_t)m_ld32(m, x0 + 0x718u);
    if (w21 < 2) return;

    uint32_t x19     = m_ldp32(m, x0 + 0x720u);
    uint32_t x20_tls = m_ldp32(m, 0x042d2b68u);

    // Phase 1: Heapify
    uint64_t x22 = (uint64_t)(uint32_t)w21 >> 1;
    do {
        int32_t  w24 = (int32_t)x22;
        x22--;
        int32_t  w26 = w24 << 1;
        uint64_t x23 = m_ld64(m, x19 + (uint32_t)(x22 << 3));
        int32_t  w25;
        if (w26 > w21) {
            w25 = w24;
        } else {
            for (;;) {
                uint32_t r2;
                if (w26 < w21) {
                    uint32_t r1 = t40_rand_u32_tls(c, x20_tls, 0x02a27bf4ull, 0x02a27bf8ull);
                    w25 = (int32_t)((uint32_t)w26 | (((r1 & 2u) == 0u) ? 1u : 0u));
                    r2  = t40_rand_u32_tls(c, x20_tls, 0x02a27c0cull, 0x02a27c10ull);
                } else {
                    w25 = w26;
                    r2  = t40_rand_u32_tls(c, x20_tls, 0x02a27c24ull, 0x02a27c28ull);
                }
                if ((r2 & 2u) != 0u) {
                    w25 = w24;
                    break;
                }
                uint64_t ch = m_ld64(m, x19 + (uint32_t)((int64_t)(w25 - 1) << 3));
                m_st64(m, x19 + (uint32_t)((int64_t)(w24 - 1) << 3), ch);
                w24 = w25;
                w26 = w25 << 1;
                if (w26 > w21) break;
            }
        }
        m_st64(m, x19 + (uint32_t)((int64_t)(w25 - 1) << 3), x23);
    } while (x22 > 0ull);

    // Phase 2: Extract & sift-down
    int64_t x23 = (int64_t)w21;
    do {
        int64_t  n1   = x23 - 1;
        uint64_t root = m_ld64(m, x19);
        uint64_t last = m_ld64(m, x19 + (uint32_t)(n1 << 3));
        m_st64(m, x19 + (uint32_t)(n1 << 3), root);
        int32_t w25;
        if (x23 <= 2) {
            w25 = 1;
        } else {
            int32_t w24 = 1;
            int32_t w26 = 2;
            for (;;) {
                uint32_t r2;
                if (n1 > (int64_t)w26) {
                    uint32_t r1 = t40_rand_u32_tls(c, x20_tls, 0x02a27cacull, 0x02a27cb0ull);
                    w25 = (int32_t)((uint32_t)w26 | (((r1 & 2u) == 0u) ? 1u : 0u));
                    r2  = t40_rand_u32_tls(c, x20_tls, 0x02a27cc4ull, 0x02a27cc8ull);
                } else {
                    w25 = w26;
                    r2  = t40_rand_u32_tls(c, x20_tls, 0x02a27cdcull, 0x02a27ce0ull);
                }
                if ((r2 & 2u) != 0u) {
                    w25 = w24;
                    break;
                }
                uint64_t ch = m_ld64(m, x19 + (uint32_t)((int64_t)(w25 - 1) << 3));
                m_st64(m, x19 + (uint32_t)((int64_t)(w24 - 1) << 3), ch);
                w24 = w25;
                w26 = w25 << 1;
                if (!(x23 > (int64_t)w26)) break;
            }
        }
        m_st64(m, x19 + (uint32_t)((int64_t)(w25 - 1) << 3), last);
        x23 = n1;
    } while (x23 >= 2);
}

// Helper for 0x02a25480: one-time RTTI vtable guard init (`ldarb` + __cxa_guard_acquire/release)
static void t40_init_rtti_guard(Cpu *c, uint32_t got_guard, uint32_t got_dst,
                                uint32_t got_src, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m     = c->mem;
    uint32_t guard = m_ldp32(m, got_guard);
    if ((t40_ldarb(m, guard) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard;
        t40_call(c, 0x0320e3e0ull, acq_lr);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t val = m_ld64(m, got_src) + 0x10ull;
            m_st64(m, m_ldp32(m, got_dst), val);
            c->x[0] = (uint64_t)m_ldp32(m, got_guard);
            t40_call(c, 0x0320e3f0ull, rel_lr);
        }
    }
}

// Helper for 0x02a25480: call RNG via 0x029aa0e0 and convert to float [0, 1)
ACNH_ALWAYS_INLINE float t40_rng_unit_f32(Cpu *c, uint64_t rng_obj, uint64_t ret_lr) {
    c->x[0] = rng_obj;
    t40_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, ret_lr);
    uint32_t bits = 0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu);
    return t40_u32_to_f32(bits) + (-1.0f);
}

// 60. 0x02a25480 (764 insns): agl::lyr::Layer::calc (Stage-0 layer update + RenderStep sort)
ACNH_HOT void hle_game_02a25480(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x22      = c->x[2];
    uint32_t w23      = (uint32_t)c->x[3];
    uint32_t w21      = (uint32_t)c->x[4];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x490ull);
    c->sp = (uint64_t)sp32;

    m_st8(m, x19 + 0x92u, 0u);
    if (x20 != 0ull) {
        c->x[0] = x20;
        c->x[1] = (uint64_t)x19;
        t40_call(c, 0x02a27810ull, 0x02a254ccull);
    }

    uint16_t h88 = m_ld16(m, x19 + 0x88u);
    if ((h88 & 2u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t dbg = m_ldp32(m, x19 + 0x1f8u);
    if (dbg != 0u) {
        int32_t w10 = (int32_t)m_ld32(m, dbg);
        if (w10 != 0) {
            int64_t prod = (int64_t)w10 * 0x66666667LL;
            int32_t q    = (int32_t)(prod >> 35) + (int32_t)((uint64_t)prod >> 63);
            int32_t rem  = w10 - q * 20;
            h88 = (rem > 9) ? (uint16_t)(h88 | 0x10u) : (uint16_t)(h88 & 0xffefu);
            m_st16(m, x19 + 0x88u, h88);
            uint32_t dec = m_ld32(m, dbg) - 1u;
            m_st32(m, dbg, dec);
            if (dec == 0u) {
                h88 = (uint16_t)(m_ld16(m, x19 + 0x88u) & 0xffefu);
                m_st16(m, x19 + 0x88u, h88);
            } else {
                h88 = m_ld16(m, x19 + 0x88u);
            }
        }

        if ((h88 & 0x40u) != 0u) {
            uint32_t d24 = m_ldp32(m, x19 + 0x1f8u);
            c->x[0] = (uint64_t)(d24 + 0x3c8u);
            t40_call(c, m_ld64(m, m_ldp32(m, d24 + 0x3c8u) + 0x18u), 0x02a25544ull);

            uint32_t d_cur = m_ldp32(m, x19 + 0x1f8u);
            uint8_t  ch0   = m_ld8(m, m_ldp32(m, d_cur + 0x3d0u));
            uint8_t  nul   = m_ld8(m, m_ldp32(m, 0x042d0660u));
            c->x[0] = (uint64_t)(sp32 + 8u);
            c->x[1] = 0x039ce6c5ull;
            c->x[2] = m_ld64(m, d24 + 0x3d0u);
            c->x[3] = (ch0 == nul) ? 0x039b9d8full : 0x039b7951ull;
            c->x[4] = (uint64_t)(~m_ld32(m, x19 + 0x94u));
            t40_call(c, 0x01012860ull, 0x02a25590ull);

            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp32 + 8u);
            t40_call(c, 0x02a3d980ull, 0x02a2559cull);
            m_st16(m, x19 + 0x88u, (uint16_t)(m_ld16(m, x19 + 0x88u) & 0xffbfu));
        }

        uint16_t h8a = m_ld16(m, x19 + 0x8au);
        if ((h8a & 1u) != 0u) {
            if ((h8a & 2u) != 0u) {
                if (x22 != 0ull) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)w23;
                    c->x[2] = x22;
                    c->x[3] = (uint64_t)w21;
                    t40_call(c, 0x02a25200ull, 0x02a255d0ull);
                }
                uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                c->x[0] = (uint64_t)(d + 0x68u);
                c->x[1] = (uint64_t)(d + 0x3b4u);
                c->x[2] = (uint64_t)(x19 + 0x28u);
                t40_call(c, 0x02a05b10ull, 0x02a255e4ull);

                h8a = m_ld16(m, x19 + 0x8au);
                if ((h8a & 0x10u) != 0u) {
                    d = m_ldp32(m, x19 + 0x1f8u);
                    float s2 = m_ldf32(m, d + 0xa0u);
                    float s3 = m_ldf32(m, d + 0xa4u);
                    float s0 = m_ldf32(m, d + 0xa8u);
                    float s1 = m_ldf32(m, d + 0xacu);
                    float s2b = m_ldf32(m, d + 0xb0u);
                    float s4 = m_ldf32(m, d + 0xb4u);
                    m_stf32(m, d + 0xa8u, s0 - s4);
                    m_stf32(m, d + 0xa0u, s2 - s1);
                    m_stf32(m, d + 0xa4u, s3 - s2b);
                    d = m_ldp32(m, x19 + 0x1f8u);
                    uint32_t zero_v = m_ldp32(m, 0x042d06b0u);
                    m_st32(m, d + 0xacu, m_ld32(m, zero_v + 0u));
                    m_st32(m, d + 0xb0u, m_ld32(m, zero_v + 4u));
                    m_st32(m, d + 0xb4u, m_ld32(m, zero_v + 8u));
                    h8a = m_ld16(m, x19 + 0x8au);
                }

                if ((h8a & 0x100u) != 0u) {
                    uint32_t slot = m_ld32(m, m_ldp32(m, 0x042d2b68u));
                    uint64_t rng;
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = (uint64_t)slot;
                    t40_call(c, 0x0320e5c0ull, 0x02a25644ull);
                    rng = c->x[0];
#else
                    uint32_t tp = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
                    rng = m_ld64(m, tp + 0x80u + (slot << 3));
#endif
                    uint32_t d22 = m_ldp32(m, x19 + 0x1f8u);
                    float s8 = m_ldf32(m, d22 + 0x3c0u);
                    float r0 = t40_rng_unit_f32(c, rng, 0x02a25654ull);
                    float s9 = m_ldf32(m, m_ldp32(m, x19 + 0x1f8u) + 0x3c0u);
                    s8 = s8 * r0;
                    float r1 = t40_rng_unit_f32(c, rng, 0x02a25680ull);
                    float s11 = m_ldf32(m, m_ldp32(m, x19 + 0x1f8u) + 0x3c0u);
                    s9 = s9 * r1;
                    float r2 = t40_rng_unit_f32(c, rng, 0x02a256a4ull);
                    m_stf32(m, d22 + 0xa0u, s8);
                    m_stf32(m, d22 + 0xa4u, s9);
                    m_stf32(m, d22 + 0xa8u, s11 * r2);

                    float dx = t40_rng_unit_f32(c, rng, 0x02a256ccull) + (-0.5f);
                    float dy = t40_rng_unit_f32(c, rng, 0x02a256ecull) + (-0.5f);
                    float dz = t40_rng_unit_f32(c, rng, 0x02a25708ull) + (-0.5f);
                    float len = t40_sqrtf_exact(c, ((dx * dx) + (dy * dy)) + (dz * dz), 0x02a25740ull);
                    if (len > 0.0f) {
                        float inv = 1.0f / len;
                        dx = inv * dx;
                        dy = inv * dy;
                        dz = inv * dz;
                    }
                    d = m_ldp32(m, x19 + 0x1f8u);
                    float px = m_ldf32(m, d + 0xa0u);
                    float py = m_ldf32(m, d + 0xa4u);
                    float pz = m_ldf32(m, d + 0xa8u);
                    m_stf32(m, d + 0xb0u, dy + py);
                    m_stf32(m, d + 0xacu, dx + px);
                    m_stf32(m, d + 0xb4u, dz + pz);
                }

                d = m_ldp32(m, x19 + 0x1f8u);
                c->x[0] = (uint64_t)(d + 0x68u);
                c->x[1] = (uint64_t)(d + 0x70u);
                t40_call(c, m_ld64(m, m_ldp32(m, d + 0x68u) + 0x20u), 0x02a25794ull);

                d = m_ldp32(m, x19 + 0x1f8u);
                m_stf32(m, d + 0x4cu, m_ldf32(m, d + 0xacu) + m_ldf32(m, d + 0xd0u));
                m_stf32(m, d + 0x50u, m_ldf32(m, d + 0xb0u) + m_ldf32(m, d + 0xd4u));
                m_stf32(m, d + 0x54u, m_ldf32(m, d + 0xb4u) + m_ldf32(m, d + 0xd8u));

                d = m_ldp32(m, x19 + 0x1f8u);
                m_stf32(m, d + 0x40u, m_ldf32(m, d + 0xa0u) + m_ldf32(m, d + 0xd0u));
                m_stf32(m, d + 0x44u, m_ldf32(m, d + 0xa4u) + m_ldf32(m, d + 0xd4u));
                m_stf32(m, d + 0x48u, m_ldf32(m, d + 0xa8u) + m_ldf32(m, d + 0xd8u));

                d = m_ldp32(m, x19 + 0x1f8u);
                uint32_t ux = m_ld32(m, d + 0xb8u);
                uint32_t uy = m_ld32(m, d + 0xbcu);
                uint32_t uz = m_ld32(m, d + 0xc0u);
                m_st32(m, d + 0x58u, ux);
                m_st32(m, d + 0x5cu, uy);
                m_st32(m, d + 0x60u, uz);
                float fx = t40_u32_to_f32(ux);
                float fy = t40_u32_to_f32(uy);
                float fz = t40_u32_to_f32(uz);
                float ulen = t40_sqrtf_exact(c, ((fx * fx) + (fy * fy)) + (fz * fz), 0x02a2582cull);
                if (ulen > 0.0f) {
                    float inv = 1.0f / ulen;
                    m_stf32(m, d + 0x58u, inv * m_ldf32(m, d + 0x58u));
                    m_stf32(m, d + 0x5cu, inv * m_ldf32(m, d + 0x5cu));
                    m_stf32(m, d + 0x60u, inv * m_ldf32(m, d + 0x60u));
                }

                d = m_ldp32(m, x19 + 0x1f8u);
                c->x[0] = (uint64_t)(d + 8u);
                c->x[1] = (uint64_t)(d + 0x10u);
                t40_call(c, m_ld64(m, m_ldp32(m, d + 8u) + 0x20u), 0x02a2586cull);
                h8a = m_ld16(m, x19 + 0x8au);
            }

            if ((h8a & 0x20u) != 0u) {
                uint32_t cam = m_ldp32(m, x19 + 0x78u);
                t40_init_rtti_guard(c, 0x042e8ac0u, 0x042e8ac8u, 0x042e8ad0u,
                                    0x02a25d90ull, 0x02a25db8ull);
                if (cam != 0u) {
                    c->x[0] = (uint64_t)cam;
                    c->x[1] = m_ld64(m, 0x042e8ac8u);
                    t40_call(c, m_ld64(m, m_ldp32(m, cam)), 0x02a258a4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                        float d2r  = m_ldf32(m, 0x039d5eccu);
                        float a8   = m_ldf32(m, d + 0x39cu) * d2r;
                        float a9   = m_ldf32(m, d + 0x398u) * d2r;

                        t40_v_set_f32_zero_hi(c, 0u, a8);
                        t40_call(c, 0x0320e590ull, 0x02a258ccull);
                        float c8 = t40_v_get_f32(c, 0u);

                        t40_v_set_f32_zero_hi(c, 0u, a8);
                        t40_call(c, 0x0320e580ull, 0x02a258d8ull);
                        float s8v = t40_v_get_f32(c, 0u);

                        t40_v_set_f32_zero_hi(c, 0u, a9);
                        t40_call(c, 0x0320e580ull, 0x02a258e4ull);
                        float sx = c8 * t40_v_get_f32(c, 0u);

                        t40_v_set_f32_zero_hi(c, 0u, a9);
                        t40_call(c, 0x0320e590ull, 0x02a258f0ull);
                        float sz = c8 * t40_v_get_f32(c, 0u);

                        uint32_t cam_sub = cam + 8u;
                        d = m_ldp32(m, x19 + 0x1f8u);
                        memcpy(m + d + 0x10u, m + cam_sub, 0x54u);

                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st64(m, d + 0x4cu, m_ld64(m, d + 0x388u));
                        m_st32(m, d + 0x54u, m_ld32(m, d + 0x390u));

                        d = m_ldp32(m, x19 + 0x1f8u);
                        float rad = m_ldf32(m, d + 0x394u);
                        m_stf32(m, d + 0x40u, m_ldf32(m, d + 0x388u) + (sx * rad));
                        m_stf32(m, d + 0x44u, (s8v * rad) + m_ldf32(m, d + 0x38cu));
                        m_stf32(m, d + 0x48u, (sz * rad) + m_ldf32(m, d + 0x390u));

                        d = m_ldp32(m, x19 + 0x1f8u);
                        c->x[0] = (uint64_t)(d + 8u);
                        c->x[1] = (uint64_t)(d + 0x10u);
                        t40_call(c, m_ld64(m, m_ldp32(m, d + 8u) + 0x20u), 0x02a259b8ull);

                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, cam_sub + 0x3cu, m_ld32(m, d + 0x4cu));
                        m_st32(m, cam_sub + 0x40u, m_ld32(m, d + 0x50u));
                        m_st32(m, cam_sub + 0x44u, m_ld32(m, d + 0x54u));

                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, cam_sub + 0x30u, m_ld32(m, d + 0x40u));
                        m_st32(m, cam_sub + 0x34u, m_ld32(m, d + 0x44u));
                        m_st32(m, cam_sub + 0x38u, m_ld32(m, d + 0x48u));

                        d = m_ldp32(m, x19 + 0x1f8u);
                        uint32_t ux = m_ld32(m, d + 0x58u);
                        uint32_t uy = m_ld32(m, d + 0x5cu);
                        uint32_t uz = m_ld32(m, d + 0x60u);
                        m_st32(m, cam_sub + 0x48u, ux);
                        m_st32(m, cam_sub + 0x4cu, uy);
                        m_st32(m, cam_sub + 0x50u, uz);
                        float fx = t40_u32_to_f32(ux);
                        float fy = t40_u32_to_f32(uy);
                        float fz = t40_u32_to_f32(uz);
                        float ulen = t40_sqrtf_exact(c, ((fx * fx) + (fy * fy)) + (fz * fz), 0x02a25a40ull);
                        if (ulen > 0.0f) {
                            float inv = 1.0f / ulen;
                            m_stf32(m, cam + 0x50u, inv * m_ldf32(m, cam + 0x50u));
                            m_stf32(m, cam + 0x54u, inv * m_ldf32(m, cam + 0x54u));
                            m_stf32(m, cam + 0x58u, inv * m_ldf32(m, cam + 0x58u));
                        }
                        c->x[0] = (uint64_t)cam;
                        c->x[1] = (uint64_t)cam_sub;
                        t40_call(c, m_ld64(m, m_ldp32(m, cam) + 0x20u), 0x02a25a80ull);
                    }
                }
            }
        }

        uint16_t h8c = m_ld16(m, x19 + 0x8cu);
        uint16_t h8a2 = m_ld16(m, x19 + 0x8au);
        if ((((uint32_t)h8c & 4u) | ((uint32_t)h8a2 & 1u)) != 0u && (h8c & 2u) != 0u) {
            uint32_t prj = m_ldp32(m, x19 + 0x80u);
            t40_init_rtti_guard(c, 0x043198a0u, 0x043198a8u, 0x042e8ae8u,
                                0x02a25bb0ull, 0x02a25bd8ull);
            int handled = 0;
            if (prj != 0u) {
                c->x[0] = (uint64_t)prj;
                c->x[1] = m_ld64(m, 0x043198a8u);
                t40_call(c, m_ld64(m, m_ldp32(m, prj)), 0x02a25ac8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                    m_st16(m, d + 0x2c8u, m_ld16(m, prj + 8u));
                    memcpy(m + d + 0x2ccu, m + prj + 0x0cu, 0x8cu);
                    memcpy(m + d + 0x358u, m + prj + 0x98u, 0x18u);

                    d = m_ldp32(m, x19 + 0x1f8u);
                    m_st32(m, d + 0x358u, m_ld32(m, d + 0xe8u));
                    m_st8(m,  d + 0x2c8u, 1u);
                    d = m_ldp32(m, x19 + 0x1f8u);
                    m_st32(m, d + 0x35cu, m_ld32(m, d + 0xecu));
                    m_st8(m,  d + 0x2c8u, 1u);
                    d = m_ldp32(m, x19 + 0x1f8u);
                    m_st64(m, d + 0x100u, (uint64_t)(d + 0x2c0u));
                    handled = 1;
                }
            }
            if (!handled) {
                prj = m_ldp32(m, x19 + 0x80u);
                t40_init_rtti_guard(c, 0x042e8ad8u, 0x042e8ae0u, 0x042e8ae8u,
                                    0x02a25dccull, 0x02a25df4ull);
                if (prj != 0u) {
                    c->x[0] = (uint64_t)prj;
                    c->x[1] = m_ld64(m, 0x042e8ae0u);
                    t40_call(c, m_ld64(m, m_ldp32(m, prj)), 0x02a25c0cull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                        m_st16(m, d + 0x110u, m_ld16(m, prj + 8u));
                        memcpy(m + d + 0x114u, m + prj + 0x0cu, 0x8cu);
                        memcpy(m + d + 0x1a0u, m + prj + 0x98u, 0x24u);

                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, d + 0x1a0u, m_ld32(m, d + 0xe8u));
                        m_st8(m,  d + 0x110u, 1u);
                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, d + 0x1a4u, m_ld32(m, d + 0xecu));
                        m_st8(m,  d + 0x110u, 1u);

                        d = m_ldp32(m, x19 + 0x1f8u);
                        c->x[0] = (uint64_t)(d + 0x108u);
                        t40_v_set_f32_zero_hi(c, 0u, m_ldf32(m, d + 0xf0u) * m_ldf32(m, 0x039d5eccu));
                        t40_call(c, 0x029a71c0ull, 0x02a25cf8ull);

                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, d + 0x1bcu, m_ld32(m, d + 0xf4u));
                        m_st32(m, d + 0x1c0u, m_ld32(m, d + 0xf8u));
                        m_st8(m,  d + 0x110u, 1u);
                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st32(m, d + 0x1b8u, m_ld32(m, d + 0xfcu));
                        m_st8(m,  d + 0x110u, 1u);

                        if ((m_ld8(m, x19 + 0x8cu) & 4u) != 0u) {
                            d = m_ldp32(m, x19 + 0x1f8u);
                            c->x[0] = (uint64_t)(d + 0x108u);
                            t40_call(c, 0x029a7370ull, 0x02a25d30ull);
                            m_stf32(m, prj + 0x98u, t40_v_get_f32(c, 0u));
                            m_st8(m,   prj + 8u, 1u);

                            d = m_ldp32(m, x19 + 0x1f8u);
                            c->x[0] = (uint64_t)(d + 0x108u);
                            t40_call(c, 0x029a7380ull, 0x02a25d44ull);
                            m_stf32(m, prj + 0x9cu, t40_v_get_f32(c, 0u));
                            m_st8(m,   prj + 8u, 1u);

                            d = m_ldp32(m, x19 + 0x1f8u);
                            c->x[0] = (uint64_t)(d + 0x108u);
                            t40_call(c, 0x029a7390ull, 0x02a25d58ull);
                            // s0 returned by 0x029a7390 is passed directly to 0x029a71c0
                            c->x[0] = (uint64_t)prj;
                            t40_call(c, 0x029a71c0ull, 0x02a25d60ull);

                            d = m_ldp32(m, x19 + 0x1f8u);
                            m_st32(m, prj + 0xb4u, m_ld32(m, d + 0x1bcu));
                            m_st32(m, prj + 0xb8u, m_ld32(m, d + 0x1c0u));
                            m_st8(m,  prj + 8u, 1u);
                        }
                        d = m_ldp32(m, x19 + 0x1f8u);
                        m_st64(m, d + 0x100u, (uint64_t)(d + 0x108u));
                        handled = 1;
                    }
                }
            }
            if (!handled) {
                uint64_t prj2 = m_ld64(m, x19 + 0x80u);
                if (prj2 != 0ull) {
                    uint32_t dst_p = m_ldp32(m, x19 + 0x1f8u) + 0x1c8u;
                    c->x[0] = prj2;
                    t40_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x02a25e0cull);
                    c->x[1] = c->x[0];
                    c->x[0] = (uint64_t)dst_p;
                    c->x[2] = 0ull;
                    t40_call(c, 0x029a7de0ull, 0x02a25e1cull);
                    uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                    m_st64(m, d + 0x100u, (uint64_t)(d + 0x1c8u));
                }
            }
        }

        uint16_t h8a3 = m_ld16(m, x19 + 0x8au);
        m_st16(m, x19 + 0x8au, (uint16_t)(h8a3 & 0xffefu));
        if ((m_ld8(m, x19 + 0x88u) & 8u) != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 3ull;
            t40_call(c, 0x02a24880ull, 0x02a25e94ull);
            m_st16(m, x19 + 0x88u, (uint16_t)(m_ld16(m, x19 + 0x88u) & 0xfff7u));
        } else {
            if ((h8a3 & 4u) != 0u) {
                uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                if ((m_ld8(m, d + 0x3b0u) & 3u) == 0u) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = 1ull;
                    t40_call(c, 0x02a24880ull, 0x02a25e5cull);
                }
            }
            if ((m_ld8(m, x19 + 0x8cu) & 1u) != 0u) {
                uint32_t d = m_ldp32(m, x19 + 0x1f8u);
                if ((m_ld32(m, d + 0x3b0u) & 3u) == 2u) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = 2ull;
                    t40_call(c, 0x02a24880ull, 0x02a25e84ull);
                }
            }
        }

        uint32_t d = m_ldp32(m, x19 + 0x1f8u);
        m_st32(m, d + 0x3b0u, m_ld32(m, d + 0x3b0u) + 1u);
        if ((m_ld8(m, x19 + 0x89u) & 2u) == 0u) {
            uint32_t v30 = m_ld32(m, x19 + 0x30u);
            m_st32(m, m_ldp32(m, x19 + 0x1f8u) + 0x370u, v30);
            uint32_t v34 = m_ld32(m, x19 + 0x34u);
            m_st32(m, m_ldp32(m, x19 + 0x1f8u) + 0x374u, v34);
            float w = m_ldf32(m, x19 + 0x38u) - m_ldf32(m, x19 + 0x30u);
            m_stf32(m, m_ldp32(m, x19 + 0x1f8u) + 0x378u, w);
            float h = m_ldf32(m, x19 + 0x3cu) - m_ldf32(m, x19 + 0x34u);
            m_stf32(m, m_ldp32(m, x19 + 0x1f8u) + 0x37cu, h);
        } else {
            d = m_ldp32(m, x19 + 0x1f8u);
            float s0 = m_ldf32(m, d + 0x378u);
            float s1 = m_ldf32(m, d + 0x37cu);
            float s2 = m_ldf32(m, d + 0x370u);
            float s3 = m_ldf32(m, d + 0x374u);
            m_stf32(m, x19 + 0x30u, s2);
            m_stf32(m, x19 + 0x34u, s3);
            m_stf32(m, x19 + 0x38u, s0 + s2);
            m_stf32(m, x19 + 0x3cu, s1 + s3);
        }
    }

    // Viewport copy [x19+0x30..0x4b] -> [x19+0x58..0x73] + optional scale table at 0x03a5770c
    uint32_t vw8  = m_ld32(m, x19 + 0x30u);
    uint32_t vw9  = m_ld32(m, x19 + 0x34u);
    uint32_t vw10 = m_ld32(m, x19 + 0x38u);
    uint32_t vw11 = m_ld32(m, x19 + 0x3cu);
    m_st32(m, x19 + 0x70u, m_ld32(m, x19 + 0x48u));
    m_st32(m, x19 + 0x58u, vw8);
    m_st32(m, x19 + 0x5cu, vw9);
    m_st32(m, x19 + 0x60u, vw10);
    m_st32(m, x19 + 0x64u, vw11);
    m_st64(m, x19 + 0x68u, m_ld64(m, x19 + 0x40u));

    int8_t sc_idx = (int8_t)m_ld8(m, x19 + 0x8eu);
    if (sc_idx != 0) {
        float s0 = m_ldf32(m, (uint32_t)(0x03a5770cLL + ((int64_t)sc_idx << 2))) * 0.5f;
        float s2 = t40_u32_to_f32(vw10);
        float s3 = t40_u32_to_f32(vw8);
        float s4 = t40_u32_to_f32(vw11);
        float s5 = t40_u32_to_f32(vw9);
        float s6 = s2 - s3;
        float s3b = s4 - s5;
        float mx = (s2 + s3) * 0.5f;
        float my = (s4 + s5) * 0.5f;
        float hx = s0 * s6;
        float hy = s0 * s3b;
        m_stf32(m, x19 + 0x58u, mx - hx);
        m_stf32(m, x19 + 0x60u, mx + hx);
        m_stf32(m, x19 + 0x5cu, my - hy);
        m_stf32(m, x19 + 0x64u, my + hy);
    }

    uint32_t n_steps = m_ld32(m, x19 + 0xb0u);
    if (n_steps != 0u) {
        uint32_t step = m_ldp32(m, x19 + 0xb8u);
        for (uint32_t i = 0u; i < n_steps; i++, step += 0x820u) {
            c->x[0] = (uint64_t)step;
            t40_call_hle(c, hle_game_02a2b8c0, 0x02a2b8c0ull, 0x02a25fc0ull);
        }
    }

    int push_ok = 0;
    if (x20 != 0ull && (m_ld16(m, x19 + 0x88u) & 3u) == 3u) {
        c->x[0] = (uint64_t)x19;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0x88u), 0x02a25ff0ull);
        if ((c->x[0] & 1ull) == 0u && (m_ld8(m, x19 + 0x88u) & 0x10u) == 0u) {
            push_ok = 1;
        }
    }
    if (push_ok) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = x20 + 0x10ull;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0x38u), 0x02a26010ull);

        c->x[0] = x20;
        c->x[1] = (uint64_t)x19;
        t40_call_hle(c, hle_game_02a27a90, 0x02a27a90ull, 0x02a2601cull);

        uint8_t bit = (uint8_t)(1u << (m_ld8(m, (uint32_t)x20 + 8u) & 31u));
        m_st8(m, x19 + 0x92u, (uint8_t)(m_ld8(m, x19 + 0x92u) | bit));
    } else {
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        t40_call(c, m_ld64(m, m_ldp32(m, x19) + 0x38u), 0x02a2604cull);
    }

    c->sp = saved_sp;
}

// 61. 0x02a62a80 (45 insns): agl::fx::LightShaft::calcView
ACNH_HOT void hle_game_02a62a80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if (m_ld32(m, x0 + 0x20f0u) == 0u) return;
    uint32_t mode = m_ld32(m, x0 + 0x20f4u);
    if (mode <= 3u && mode != 2u) return;

    int32_t n = (int32_t)m_ld32(m, x0 + 0xb98u);
    if (n == 0) return;

    uint32_t arr = m_ldp32(m, x0 + 0xba0u);
    V128 v11 = c->v[0], v10 = c->v[1], v9 = c->v[2], v8 = c->v[3];
    uint32_t w22 = (uint32_t)c->x[1];
    uint64_t x21 = c->x[2];
    uint64_t x20 = c->x[3];
    uint64_t x19 = c->x[4];

    uint64_t rem = (uint64_t)(int64_t)n;
    do {
        c->x[0] = m_ld64(m, arr);
        arr += 8u;
        c->v[0] = v11;
        c->v[1] = v10;
        c->v[2] = v9;
        c->v[3] = v8;
        c->x[1] = (uint64_t)w22;
        c->x[2] = x21;
        c->x[3] = x20;
        c->x[4] = x19;
        t40_call(c, 0x02a5a210ull, 0x02a62b28ull);
        rem--;
    } while (rem != 0ull);
}

// 62. 0x02a7cd90 (303 insns, pure leaf except NaN sqrtf): agl::fx::LensFlare::calcViewImpl
ACNH_HOT void hle_game_02a7cd90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x3  = (uint32_t)c->x[3];

    float s21 = m_ldf32(m, x2 + 0x20u);
    float s14 = m_ldf32(m, x2 + 0x24u);
    float s15 = m_ldf32(m, x2 + 0x28u);
    int32_t w8 = (int32_t)m_ld32(m, x20 + 0x98u);

    if (w8 >= 1) {
        float b[3][4];
        t40_ld_f4(m, x2 + 0x00u, b[0]);
        t40_ld_f4(m, x2 + 0x10u, b[1]);
        t40_ld_f4(m, x2 + 0x20u, b[2]);
        float s24 = b[0][0], s11 = b[0][1], s12 = b[0][2];

        float M[4][4];
        for (uint32_t r = 0u; r < 4u; r++) {
            float a[4];
            t40_ld_f4(m, x3 + (r << 4), a);
            for (uint32_t j = 0u; j < 4u; j++) {
                float acc  = b[0][j] * a[0];
                acc        = fmaf(b[1][j], a[1], acc);
                acc        = fmaf(b[2][j], a[2], acc);
                float bias = (j == 3u) ? a[3] : 0.0f;
                M[r][j]    = bias + acc;
            }
        }

        uint64_t x24 = 0ull;
        uint32_t off_in  = 0u;
        uint32_t off_out = 0u;
        uint32_t off_idx = 0u;
        do {
            uint32_t cap_in = m_ld32(m, x20 + 0x10u);
            uint32_t arr_in = m_ldp32(m, x20 + 0x18u);
            uint32_t x26    = (x24 < (uint64_t)cap_in) ? (arr_in + off_in) : arr_in;

            uint32_t cap_o  = m_ld32(m, x19);
            uint32_t arr_o  = m_ldp32(m, x19 + 8u);
            uint32_t dst    = (x24 < (uint64_t)cap_o) ? (arr_o + off_out) : arr_o;

            float s0 = m_ldf32(m, x26 + 0x58u);
            float p1 = m_ldf32(m, x26 + 0u) + (s21 * s0);
            float p2 = (s14 * s0) + m_ldf32(m, x26 + 4u);
            float p0 = (s15 * s0) + m_ldf32(m, x26 + 8u);

            float w1    = M[3][3] + (((M[3][0] * p1) + (M[3][1] * p2)) + (M[3][2] * p0));
            float inv1  = 1.0f / w1;
            float cx    = (M[0][3] + (((M[0][0] * p1) + (M[0][1] * p2)) + (M[0][2] * p0))) * inv1;
            float cy    = (M[1][3] + (((M[1][0] * p1) + (M[1][1] * p2)) + (M[1][2] * p0))) * inv1;
            float cz    = (M[2][3] + (((M[2][0] * p1) + (M[2][1] * p2)) + (M[2][2] * p0))) * inv1;
            m_stf32(m, dst + 0u, cx);
            m_stf32(m, dst + 4u, cy);
            m_stf32(m, dst + 8u, cz);

            float r  = m_ldf32(m, x26 + 0xcu);
            float q1 = p1 + (s24 * r);
            float q2 = p2 + (s11 * r);
            float q0 = p0 + (s12 * r);

            float w2   = M[3][3] + ((M[3][2] * q0) + ((M[3][0] * q1) + (M[3][1] * q2)));
            float inv2 = 1.0f / w2;
            float ex   = (M[0][3] + ((M[0][2] * q0) + ((M[0][0] * q1) + (M[0][1] * q2)))) * inv2;
            float ey   = (M[1][3] + ((M[1][2] * q0) + ((M[1][0] * q1) + (M[1][1] * q2)))) * inv2;
            float ez   = (M[2][3] + ((M[2][2] * q0) + ((M[2][0] * q1) + (M[2][1] * q2)))) * inv2;

            cap_o = m_ld32(m, x19);
            arr_o = m_ldp32(m, x19 + 8u);
            dst   = (x24 < (uint64_t)cap_o) ? (arr_o + off_out) : arr_o;
            float dx = m_ldf32(m, dst + 0u) - ex;
            float dy = m_ldf32(m, dst + 4u) - ey;
            float dz = m_ldf32(m, dst + 8u) - ez;
            float d2 = (dz * dz) + ((dx * dx) + (dy * dy));
            float dist = t40_sqrtf_exact(c, d2, 0x02a7d078ull);

            cap_o = m_ld32(m, x19);
            arr_o = m_ldp32(m, x19 + 8u);
            dst   = (x24 < (uint64_t)cap_o) ? (arr_o + off_out) : arr_o;
            m_stf32(m, dst + 0xcu, dist);

            uint32_t cap_i = m_ld32(m, x19 + 0x20u);
            uint32_t arr_i = m_ldp32(m, x19 + 0x28u);
            m_st32(m, arr_i + ((x24 < (uint64_t)cap_i) ? off_idx : 0u), (uint32_t)x24);

            if (m_ld8(m, x26 + 0x54u) == 0u) {
                cap_o = m_ld32(m, x19);
                arr_o = m_ldp32(m, x19 + 8u);
                dst   = (x24 < (uint64_t)cap_o) ? (arr_o + off_out) : arr_o;
                m_st32(m, dst + 8u, 0xbf800000u);
            }

            w8 = (int32_t)m_ld32(m, x20 + 0x98u);
            x24++;
            off_out += 0x10u;
            off_idx += 4u;
            off_in  += 0x74u;
        } while ((int64_t)x24 < (int64_t)w8);
    }

    while (w8 >= 2) {
        uint64_t x9  = 0ull;
        uint32_t swp = 0u;
        uint32_t x10 = 4u;
        do {
            uint32_t arr_i = m_ldp32(m, x19 + 0x28u);
            uint32_t cap_i = m_ld32(m, x19 + 0x20u);
            uint32_t p_cur = (x9 < (uint64_t)cap_i) ? (arr_i + x10 - 4u) : arr_i;
            x9++;
            uint32_t o_nxt = (x9 < (uint64_t)cap_i) ? x10 : 0u;
            int32_t  w12   = (int32_t)m_ld32(m, p_cur);
            int32_t  w14   = (int32_t)m_ld32(m, arr_i + o_nxt);
            if (w12 < w14) {
                uint32_t arr_o = m_ldp32(m, x19 + 8u);
                uint32_t cap_o = m_ld32(m, x19);
                uint32_t e0    = (cap_o > (uint32_t)w12)
                               ? (arr_o + (uint32_t)((int64_t)w12 << 4)) : arr_o;
                uint32_t e1    = (cap_o > (uint32_t)w14)
                               ? (arr_o + (uint32_t)((int64_t)w14 << 4)) : arr_o;
                if (m_ldf32(m, e0 + 8u) < m_ldf32(m, e1 + 8u)) {
                    m_st32(m, p_cur, (uint32_t)w14);
                    uint32_t cap2 = m_ld32(m, x19 + 0x20u);
                    uint32_t arr2 = m_ldp32(m, x19 + 0x28u);
                    m_st32(m, arr2 + ((x9 < (uint64_t)cap2) ? x10 : 0u), (uint32_t)w12);
                    w8  = (int32_t)m_ld32(m, x20 + 0x98u);
                    swp = 1u;
                }
            }
            x10 += 4u;
        } while ((int64_t)x9 < (int64_t)(w8 - 1));
        if ((swp & 1u) == 0u) break;
    }

    if (m_ld32(m, x20 + 0x20u) != 0u) {
        float s0 = m_ldf32(m, x20 + 0x7cu);
        m_stf32(m, x19 + 0x10u, m_ldf32(m, x20 + 0x24u) + (s21 * s0));
        m_stf32(m, x19 + 0x14u, (s14 * s0) + m_ldf32(m, x20 + 0x28u));
        m_stf32(m, x19 + 0x18u, (s15 * s0) + m_ldf32(m, x20 + 0x2cu));
        m_st32(m,  x19 + 0x1cu, m_ld32(m, x20 + 0x30u));
        if (m_ld8(m, x20 + 0x78u) == 0u) {
            m_st32(m, x19 + 0x18u, 0xbf800000u);
        }
    }
}

// 63. 0x02a7cd60 (9 insns): agl::fx::LensFlare::calcView
ACNH_HOT void hle_game_02a7cd60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t arr = m_ldp32(m, x0 + 0x528u);
    uint32_t cnt = m_ld32(m, x0 + 0x520u);
    uint32_t dst = (cnt > w1) ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)w1 * 0x350LL) : arr;
    c->x[0] = (uint64_t)dst;
    c->x[1] = (uint64_t)(x0 + 8u);
    t40_tailcall_hle(c, hle_game_02a7cd90, 0x02a7cd90ull);
}

// 64. 0x02a69790 (1 insn, pure leaf): agl::fx::EnvObj noop ret
ACNH_HOT void hle_game_02a69790(Cpu *c) {
    (void)c;
}

// 65. 0x02aaa670 (136 insns): gsys::Shadow::calcViewParam
ACNH_HOT void hle_game_02aaa670(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[4];

    uint32_t cnt = m_ld32(m, x19 + 0x1d0u);
    uint32_t arr = m_ldp32(m, x19 + 0x1d8u);
    uint32_t x22 = (cnt > w1) ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)w1 * 0x13e8LL) : arr;
    if (m_ld8(m, x19 + 0x468u) == 0u) return;

    float s11 = t40_v_get_f32(c, 0u);
    float s8  = t40_v_get_f32(c, 1u);
    float s9  = t40_v_get_f32(c, 2u);
    float s10 = t40_v_get_f32(c, 3u);

    memcpy(m + x22 + 0x10a8u, m + x21, 0x30u);
    c->x[0] = (uint64_t)(x22 + 0x10d8u);
    c->x[1] = (uint64_t)x21;
    t40_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x02aaa6f8ull);

    m_stf32(m, x22 + 0x13b0u, s8 - s11);
    m_stf32(m, x22 + 0x13b4u, 1.0f - (s11 / s8));
    m_stf32(m, x22 + 0x1108u, s9);
    m_stf32(m, x22 + 0x110cu, s10);
    m_stf32(m, x22 + 0x13acu, s11);
    m_stf32(m, x22 + 0x1378u, s9);
    m_stf32(m, x22 + 0x1374u, s9 * s10);
    m_st32(m,  x22 + 0x13b8u, m_ld32(m, x19 + 0x508u));
    m_st32(m,  x22 + 0x1364u, m_ld32(m, x22 + 0x1090u));
    m_st32(m,  x22 + 0x1368u, m_ld32(m, x22 + 0x1094u));

    if (m_ld8(m, x19 + 0x5c8u) != 0u) {
        float d0 = m_ldf32(m, x19 + 0x5e8u);
        float d1 = 1.0f / (m_ldf32(m, x19 + 0x608u) - d0);
        m_stf32(m, x22 + 0x13bcu, d0);
        m_stf32(m, x22 + 0x13c0u, d1);
        float d2 = m_ldf32(m, x19 + 0x628u);
        float d3 = 1.0f / (m_ldf32(m, x19 + 0x648u) - d2);
        m_stf32(m, x22 + 0x13c4u, d2);
        m_stf32(m, x22 + 0x13c8u, d3);
    } else {
        m_stf32(m, x22 + 0x13bcu, s8);
        m_st32(m,  x22 + 0x13c0u, 0x3f800000u);
        m_stf32(m, x22 + 0x13c4u, s8);
        m_stf32(m, x22 + 0x13c8u, 1.0f);
    }

    float l0 = m_ldf32(m, x19 + 0x814u);
    float l1 = m_ldf32(m, x19 + 0x818u);
    float l2 = m_ldf32(m, x19 + 0x81cu);
    float vx = ((m_ldf32(m, x21 + 0x00u) * l0) + (m_ldf32(m, x21 + 0x04u) * l1)) + (m_ldf32(m, x21 + 0x08u) * l2);
    float vy = ((m_ldf32(m, x21 + 0x10u) * l0) + (m_ldf32(m, x21 + 0x14u) * l1)) + (m_ldf32(m, x21 + 0x18u) * l2);
    float vz = ((m_ldf32(m, x21 + 0x20u) * l0) + (m_ldf32(m, x21 + 0x24u) * l1)) + (m_ldf32(m, x21 + 0x28u) * l2);
    m_stf32(m, x22 + 0x1344u, vx);
    m_stf32(m, x22 + 0x1348u, vy);
    m_stf32(m, x22 + 0x134cu, vz);
    m_st32(m,  x22 + 0x1350u, m_ld32(m, x19 + 0x820u));

    m_st32(m, x22 + 0x13d0u, m_ld32(m, x19 + 0x6a8u));
    m_st32(m, x22 + 0x13d4u, m_ld32(m, x19 + 0x6c8u));
    m_st32(m, x22 + 0x13ccu, m_ld32(m, x19 + 0x6e8u));

    float p0 = m_ldf32(m, x20 + 0xfcu);
    float p1 = m_ldf32(m, x20 + 0x100u);
    m_stf32(m, x22 + 0x1358u, (p1 + p1) * s9);
    m_stf32(m, x22 + 0x1354u, ((p0 + p0) * s9) * s10);

    float f7c8 = m_ldf32(m, x19 + 0x7c8u);
    m_stf32(m, x22 + 0x13d8u, (f7c8 == 0.0f) ? s8 : f7c8);

    uint32_t w10 = (m_ld8(m, x19 + 0x588u) == 0u) ? 0x3f800000u : 0x3f000000u;
    uint32_t w8f = (m_ld8(m, x19 + 0x5a8u) == 0u) ? 0x3f800000u : 0x3f000000u;
    m_st32(m, x22 + 0x1334u, w10);
    m_st32(m, x22 + 0x1338u, 0x3f800000u);
    m_st32(m, x22 + 0x133cu, w8f);
    m_st32(m, x22 + 0x1340u, 0x3f800000u);
}

// 66. 0x02a2ecd0 (20 insns): agl::lght::LightPrePass::calcView
ACNH_HOT void hle_game_02a2ecd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];
    uint64_t x3  = c->x[3];
    uint64_t x4  = c->x[4];

    uint32_t arr = m_ldp32(m, x19 + 0x20u);
    uint32_t cnt = m_ld32(m, x19 + 0x18u);
    uint32_t dst = (cnt > w20) ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)w20 * 0x9b8LL) : arr;
    c->x[0] = (uint64_t)dst;
    c->x[1] = x2;
    c->x[2] = x3;
    c->x[3] = x4;
    // v0..v3 pass through unchanged to 0x02a3a360
    t40_call(c, 0x02a3a360ull, 0x02a2ed0cull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)w20;
    t40_tailcall(c, 0x02a2ea40ull);
}

// 67. 0x02a2ed20 (30 insns): agl::lght::LightPrePass::calcPost
ACNH_HOT void hle_game_02a2ed20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t o0 = m_ldp32(m, x19 + 0x28u);
    c->x[0] = (uint64_t)o0;
    t40_call(c, m_ld64(m, m_ldp32(m, o0) + 0x30u), 0x02a2ed40ull);

    uint32_t o1 = m_ldp32(m, x19 + 0x30u);
    c->x[0] = (uint64_t)o1;
    t40_call(c, m_ld64(m, m_ldp32(m, o1) + 0x30u), 0x02a2ed50ull);

    uint32_t o2 = m_ldp32(m, x19 + 0x38u);
    c->x[0] = (uint64_t)o2;
    t40_call(c, m_ld64(m, m_ldp32(m, o2) + 0x30u), 0x02a2ed60ull);

    uint32_t n = m_ld32(m, x19 + 0x40u);
    if (n != 0u) {
        uint32_t arr = m_ldp32(m, x19 + 0x48u);
        for (uint32_t i = 0u; i < n; i++, arr += 8u) {
            uint32_t obj = m_ldp32(m, arr);
            if (obj != 0u) {
                c->x[0] = (uint64_t)obj;
                t40_call(c, m_ld64(m, m_ldp32(m, obj) + 0x30u), 0x02a2ed80ull);
            }
        }
    }
}

// 68. 0x02a52940 (128 insns): agl::lght::LightMapMgr::calc
ACNH_HOT void hle_game_02a52940(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x21 = x19 + 0x2a70u;
    uint16_t h8  = m_ld16(m, x21);
    uint32_t n0  = m_ld32(m, x19 + 0x1d0u);
    uint32_t w20 = ((uint32_t)h8 >> 3) & 1u;
    uint32_t w22 = 0u;

    if (n0 != 0u) {
        uint32_t p = m_ldp32(m, x19 + 0x1d8u) + 0x308u;
        for (uint32_t i = 0u; i < n0; i++, p += 0x910u) {
            uint8_t b = m_ld8(m, p);
            if ((b & 4u) != 0u) {
                w22 = 0u;
                w20 = 1u;
                break;
            }
            if ((b & 8u) != 0u) {
                w22 = 1u;
                break;
            }
        }
    }

    if ((h8 & 0x20u) != 0u) {
        uint32_t p_dev = m_ldp32(m, m_ldp32(m, 0x042d4d60u));
        c->x[0] = (uint64_t)x19;
        c->x[1] = m_ld64(m, p_dev + 8u);
        t40_call(c, 0x02a52d40ull, 0x02a529b0ull);
        h8 = (uint16_t)(m_ld16(m, x21) & 0xffdfu);
        m_st16(m, x21, h8);
    }

    if (w20 != 0u) {
        c->x[0] = (uint64_t)x19;
        t40_call(c, 0x02a53050ull, 0x02a529c8ull);
        c->x[0] = (uint64_t)x19;
        t40_call(c, 0x02a53570ull, 0x02a529d8ull);
        h8 = m_ld16(m, x21);
    } else if (w22 != 0u) {
        c->x[0] = (uint64_t)x19;
        t40_call(c, 0x02a53570ull, 0x02a529d8ull);
        h8 = m_ld16(m, x21);
    }
    m_st16(m, x21, (uint16_t)(h8 & 0xfff7u));

    uint32_t x22_b = x19 + 0x2a72u;
    m_st8(m, x22_b, (uint8_t)(1u - (uint32_t)m_ld8(m, x22_b)));

    uint32_t n1 = m_ld32(m, x19 + 0x1d0u);
    m_st32(m, x19 + 0x1e0u, 0u);
    if (n1 != 0u) {
        uint32_t elem = m_ldp32(m, x19 + 0x1d8u);
        for (uint32_t i = 0u; i < n1; i++, elem += 0x910u) {
            c->x[0] = (uint64_t)elem;
            t40_call(c, 0x02a56140ull, 0x02a52a14ull);
            if ((m_ld8(m, x21) & 0x10u) != 0u) {
                m_st8(m, elem + 0x308u, (uint8_t)(m_ld8(m, elem + 0x308u) | 0x20u));
            }
            if (m_ld8(m, elem + 0x30du) == 0xffu && (m_ld8(m, elem + 0x308u) & 0x20u) != 0u) {
                int32_t cur = (int32_t)m_ld32(m, x19 + 0x1e0u);
                int32_t cap = (int32_t)m_ld32(m, x19 + 0x1e4u);
                if (cur < cap) {
                    uint32_t qa = m_ldp32(m, x19 + 0x1e8u);
                    m_st64(m, qa + (uint32_t)((int64_t)cur << 3), (uint64_t)elem);
                    m_st32(m, x19 + 0x1e0u, m_ld32(m, x19 + 0x1e0u) + 1u);
                }
            }
        }

        uint32_t n2 = m_ld32(m, x19 + 0x1d0u);
        if (n2 != 0u) {
            uint32_t e2 = m_ldp32(m, x19 + 0x1d8u);
            for (uint32_t i = 0u; i < n2; i++, e2 += 0x910u) {
                int32_t pid = (int32_t)(int8_t)m_ld8(m, e2 + 0x30du);
                if (pid == -1) continue;
                int enqueue = ((m_ld8(m, e2 + 0x308u) & 0x20u) != 0u);
                if (!enqueue) {
                    uint32_t base = m_ldp32(m, x19 + 0x1d8u);
                    uint32_t cnt  = m_ld32(m, x19 + 0x1d0u);
                    uint32_t par  = (cnt > (uint32_t)pid)
                                  ? (uint32_t)((int64_t)base + (int64_t)pid * 0x910LL) : base;
                    enqueue = ((m_ld8(m, par + 0x308u) & 0x20u) != 0u);
                }
                if (enqueue) {
                    int32_t cur = (int32_t)m_ld32(m, x19 + 0x1e0u);
                    int32_t cap = (int32_t)m_ld32(m, x19 + 0x1e4u);
                    if (cur < cap) {
                        uint32_t qa = m_ldp32(m, x19 + 0x1e8u);
                        m_st64(m, qa + (uint32_t)((int64_t)cur << 3), (uint64_t)e2);
                        m_st32(m, x19 + 0x1e0u, m_ld32(m, x19 + 0x1e0u) + 1u);
                    }
                }
            }
        }

        int32_t qn = (int32_t)m_ld32(m, x19 + 0x1e0u);
        if (qn != 0) {
            uint32_t qa = m_ldp32(m, x19 + 0x1e8u);
            uint64_t rem = (uint64_t)(int64_t)qn;
            do {
                c->x[0] = m_ld64(m, qa);
                qa += 8u;
                c->x[1] = (uint64_t)m_ld8(m, x22_b);
                t40_call(c, 0x02a56ab0ull, 0x02a52af8ull);
                rem--;
            } while (rem != 0ull);
        }
    }

    uint16_t hf = m_ld16(m, x21);
    if ((hf & 0x40u) != 0u) {
        m_st16(m, x21, (uint16_t)(hf & 0xffbfu));
    }
}

// 69. 0x02a53680 (14 insns): agl::lght::LightMapMgr::calcPost
ACNH_HOT void hle_game_02a53680(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    int32_t  n  = (int32_t)m_ld32(m, x0 + 0x1e0u);
    if (n == 0) return;
    uint32_t arr = m_ldp32(m, x0 + 0x1e8u);
    uint64_t rem = (uint64_t)(int64_t)n;
    do {
        c->x[0] = m_ld64(m, arr);
        arr += 8u;
        t40_call(c, 0x02a56c90ull, 0x02a536a4ull);
        rem--;
    } while (rem != 0ull);
}

// 70. 0x02acd1a0 (2 insns, pure leaf): agl::lght::LightProbe::clearFlag240
ACNH_HOT void hle_game_02acd1a0(Cpu *c) {
    m_st8(c->mem, (uint32_t)c->x[0] + 0x240u, 0u);
}

// 71. 0x02acd1b0 (1 insn, pure leaf): agl::lght::LightProbe::calcView noop ret
ACNH_HOT void hle_game_02acd1b0(Cpu *c) {
    (void)c;
}

// 72. 0x02b20570 (10 insns): gsys::CubeMapMgr::calc (2x direct hle_game_02ae3d90)
ACNH_HOT void hle_game_02b20570(Cpu *c) {
    uint32_t x19 = (uint32_t)c->x[0];
    c->x[0] = (uint64_t)(x19 + 0x48u);
    t40_call_hle(c, hle_game_02ae3d90, 0x02ae3d90ull, 0x02b20588ull);
    c->x[0] = (uint64_t)(x19 + 0x88u);
    t40_tailcall_hle(c, hle_game_02ae3d90, 0x02ae3d90ull);
}

// 73. 0x010322f0 (3 insns): ActorComponent vtable[+0xd0] virtual tail-dispatch
ACNH_HOT void hle_game_010322f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0xd0u);
    c->x[1] = vfn;
    t40_tailcall(c, vfn);
}

// 74. 0x02b1e830 (48 insns): gsys::ModelScenePostFx::calcViewPlanarReflection
// W3: real Planar Reflection CPU prep (p420 / cfg+0x550). Skipped cleanly when
// acnh_perf_is_refl_cut() is true (guarded #ifndef GAME_HOT_HLE_STANDALONE).
ACNH_HOT void hle_game_02b1e830(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(acnh_perf_is_refl_cut(), 0)) return;
#endif
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t p420 = m_ld64(m, x20 + 0x420u);
    if (p420 == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x550u) == 0u) return;

    uint32_t vid = (uint32_t)m_ld8(m, x19 + 8u);
    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t40_call_hle(c, hle_game_02a25050, 0x02a25050ull, 0x02b1e868ull);

    c->x[2] = c->x[0];
    c->x[0] = p420;
    c->x[1] = (uint64_t)vid;
    t40_call(c, 0x02a86f90ull, 0x02b1e878ull);

    uint32_t p420b = m_ldp32(m, x20 + 0x420u);
    uint32_t vid1  = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t cnt1  = m_ld32(m, p420b + 0x1d0u);
    uint32_t arr1  = m_ldp32(m, p420b + 0x1d8u);
    uint32_t e1    = (cnt1 > vid1) ? (arr1 + vid1 * 0x3e0u) : arr1;

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t40_call_hle(c, hle_game_02a25090, 0x02a25090ull, 0x02b1e8a0ull);
    uint64_t proj = c->x[0];

    uint32_t p420c = m_ldp32(m, x20 + 0x420u);
    uint32_t vid2  = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t cnt2  = m_ld32(m, p420c + 0x1d0u);
    uint32_t arr2  = m_ldp32(m, p420c + 0x1d8u);
    uint32_t e2    = (cnt2 > vid2) ? (arr2 + vid2 * 0x3e0u) : arr2;

    c->x[0] = (uint64_t)x19;
    c->x[1] = 3ull;
    c->x[2] = (uint64_t)(e1 + 0x380u);
    c->x[3] = proj;
    c->x[4] = (uint64_t)(e2 + 0x380u);
    t40_tailcall_hle(c, hle_game_02ade860, 0x02ade860ull);
}

// ============================================================================
// SECTION F: Wave J Eng 3 — Stage 0-3 zzz_slow / T2 / Cold RPL HLEs (8 PCs)
// ============================================================================

ACNH_ALWAYS_INLINE void t40_pack_frustum_plane(uint8_t *m, uint32_t dst, uint32_t src) {
    m_st32(m, dst + 0x00u, m_ld32(m, src + 0x00u));
    m_st32(m, dst + 0x04u, m_ld32(m, src + 0x04u));
    m_st32(m, dst + 0x08u, m_ld32(m, src + 0x08u));
    m_st32(m, dst + 0x0cu, 0u);
    m_st32(m, dst + 0x10u, m_ld32(m, src + 0x0cu));
}

// 75. 0x02ade860 (134 insns, was zzz_slow_003.c!): gsys::ModelSceneView::setCameraAndProj_
ACNH_HOT void hle_game_02ade860(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint64_t x20 = c->x[3];
    uint64_t x19 = c->x[4];

    uint32_t base = m_ldp32(m, x0 + 0x18u);
    uint32_t cnt  = m_ld32(m, x0 + 0x10u);
    uint32_t x21  = (cnt > (uint32_t)w1)
                  ? (uint32_t)((int64_t)base + (int64_t)w1 * 0x410LL)
                  : base;

    memcpy(m + x21, m + x2, 0x30u);

    c->x[0] = (uint64_t)(x21 + 0x30u);
    c->x[1] = (uint64_t)x2;
    t40_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x02ade8b4ull);

    c->x[0] = (uint64_t)(x21 + 0x60u);
    c->x[1] = x19;
    c->x[2] = x20;
    t40_call(c, 0x02a3afe0ull, 0x02ade8c4ull);

    t40_pack_frustum_plane(m, x21 + 0x2c0u, x21 + 0x204u);
    m_st64(m, x21 + 0x380u, 1ull);
    t40_pack_frustum_plane(m, x21 + 0x2e0u, x21 + 0x214u);
    uint32_t nplanes = 2u;
    m_st32(m, x21 + 0x380u, nplanes);

    if ((m_ld8(m, x21 + 0x408u) & 1u) == 0u) {
        t40_pack_frustum_plane(m, x21 + 0x2c0u + (nplanes << 5), x21 + 0x224u);
        nplanes += 1u;
        m_st32(m, x21 + 0x380u, nplanes);
    }

    t40_pack_frustum_plane(m, x21 + 0x2c0u + (nplanes << 5), x21 + 0x234u);
    nplanes += 1u;
    m_st32(m, x21 + 0x380u, nplanes);

    t40_pack_frustum_plane(m, x21 + 0x2c0u + (nplanes << 5), x21 + 0x244u);
    nplanes += 1u;
    m_st32(m, x21 + 0x380u, nplanes);

    t40_pack_frustum_plane(m, x21 + 0x2c0u + (nplanes << 5), x21 + 0x254u);
    nplanes += 1u;
    m_st32(m, x21 + 0x380u, nplanes);

    m_st32(m, x21 + 0x2a0u, m_ld32(m, x21 + 0x27cu));
    m_st32(m, x21 + 0x2a4u, m_ld32(m, x21 + 0x280u));
    m_st32(m, x21 + 0x2a8u, m_ld32(m, x21 + 0x284u));
    m_st32(m, x21 + 0x2acu, 0u);

    m_st32(m, x21 + 0x2b0u, m_ld32(m, x21 + 0x288u));
    m_st32(m, x21 + 0x2b4u, m_ld32(m, x21 + 0x28cu));
    m_st32(m, x21 + 0x2b8u, m_ld32(m, x21 + 0x290u));
    m_st32(m, x21 + 0x2bcu, 0u);

    m_st32(m, x21 + 0x384u, 0u);
}

// 76. 0x02ae4680 (1 insn, cold main_p7_004.c): tail-call thunk -> 0x02ae3d90
ACNH_HOT void hle_game_02ae4680(Cpu *c) {
    t40_tailcall_hle(c, hle_game_02ae3d90, 0x02ae3d90ull);
}

// 77. 0x02b42080 (12 insns): gsys::SystemTask::resetEffectSub_ -> tail-call 0x02b41b30
ACNH_HOT void hle_game_02b42080(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t p0 = m_ldp32(m, x0 + 0x340u);
    m_st32(m, p0 + 0x20u, 0u);
    m_st64(m, p0 + 0x18u, 0ull);
    uint32_t p1 = m_ldp32(m, x0 + 0x348u);
    m_st32(m, p1 + 0x20u, 0u);
    m_st64(m, p1 + 0x18u, 0ull);
    uint32_t p2 = m_ldp32(m, x0 + 0x350u);
    m_st32(m, p2 + 0x20u, 0u);
    m_st64(m, p2 + 0x18u, 0ull);
    uint32_t p3 = m_ldp32(m, x0 + 0x358u);
    c->x[0] = m_ld64(m, p3 + 0x3200u);
    t40_tailcall(c, 0x02b41b30ull);
}

// 78. 0x028efe90 (163 insns): nn::vfx::System::BeginFrame
ACNH_HOT void hle_game_028efe90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld8(m, x19 + 0x1d9u) == 0u) return;

    m_st32(m, x19 + 0x22cu, m_ld32(m, x19 + 0x22cu) + 1u);

    uint32_t mtx0 = x19 + 0x16d8u;
    c->x[0] = (uint64_t)mtx0;
    t40_call(c, 0x0320e990ull, 0x028efec8ull);
    m_st64(m, x19 + 0x1700u, 0ull);
    m_st64(m, x19 + 0x16f8u, 0ull);
    c->x[0] = (uint64_t)mtx0;
    t40_call(c, 0x0320e9d0ull, 0x028efed8ull);

    t40_call(c, 0x028ddfc0ull, 0x028efedcull);

    c->x[0] = (uint64_t)(x19 + 0x1710u);
    t40_call(c, 0x028d0540ull, 0x028efee8ull);

    int32_t n = (int32_t)m_ld32(m, x19 + 0x1b0u);
    if (n >= 1) {
        int32_t i = 0;
        do {
            m_st64(m, m_ldp32(m, x19 + 0x230u) + ((uint32_t)i << 3), 0ull);
            uint32_t st = m_ldp32(m, x19 + 0x16c8u) + (uint32_t)i * 0x48u;
            // Exact byte pattern: zeroes [0x00..0x33] and [0x38..0x47], preserving [0x34..0x37]
            memset(m + st, 0, 0x34u);
            m_st64(m, st + 0x38u, 0ull);
            m_st64(m, st + 0x40u, 0ull);
            i++;
            n = (int32_t)m_ld32(m, x19 + 0x1b0u);
        } while (i < n);

        if (n >= 1) {
            int32_t j = 0;
            do {
                uint32_t fl = m_ldp32(m, x19 + 0x1b8u) + (uint32_t)j * 0x300u;
                memset(m + fl, 0, 0x300u);
                j++;
                n = (int32_t)m_ld32(m, x19 + 0x1b0u);
            } while (j < n);
        }
    }

    c->x[0] = (uint64_t)x19;
    t40_call(c, 0x028ef720ull, 0x028f0078ull);

    uint32_t mtx1 = x19 + 0x1940u;
    c->x[0] = (uint64_t)mtx1;
    t40_call(c, 0x0320e990ull, 0x028f0088ull);

    uint32_t moved = 0u;
    for (uint32_t g = 0u; g < 0x40u; g++) {
        uint32_t slot = x19 + (g << 3);
        uint64_t node = m_ld64(m, slot + 0x838u);
        if (node == 0ull) continue;
        uint32_t head_va = slot + 0x438u;
        uint32_t tail_va = slot + 0x638u;
        do {
            uint64_t next = m_ld64(m, (uint32_t)node + 0x1e0u);
            if (m_ld64(m, head_va) != 0ull) {
                uint32_t tail = m_ldp32(m, tail_va);
                m_st64(m, tail + 0x1e0u, node);
                m_st64(m, (uint32_t)node + 0x1e8u, m_ld64(m, tail_va));
            } else {
                m_st64(m, head_va, node);
                m_st64(m, (uint32_t)node + 0x1e8u, 0ull);
            }
            m_st64(m, (uint32_t)node + 0x1e0u, 0ull);
            m_st64(m, tail_va, node);
            m_st8(m,  (uint32_t)node + 0x1fu, 0u);
            node = next;
        } while (node != 0ull);
        moved = 1u;
    }

    c->x[0] = (uint64_t)mtx1;
    t40_call(c, 0x0320e9d0ull, 0x028f00f8ull);

    if (moved != 0u) {
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)(x19 + 0x838u);
        c->x[1] = 0ull;
        c->x[2] = 0x400ull;
        t40_call(c, 0x0320e440ull, 0x028f010cull);
#else
        memset(m + x19 + 0x838u, 0, 0x400u);
#endif
    }
}

// 79. 0x02b520d0 (222 insns): gsys::SystemTask::calcEffectStage2 (direct 0x02b42080 + 0x028f0430!)
ACNH_HOT void hle_game_02b520d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 0x18u);

    int32_t core1 = t40_get_sead_core_id(c, 0x02b52108ull, 0x02b52118ull);
    if (m_ld8(m, (uint32_t)((int64_t)x20 + (int64_t)core1 + 0x194cLL)) == 0u) {
        m_st32(m, (uint32_t)((int64_t)x20 + ((int64_t)core1 << 2) + 0x1940LL), 1u);
        uint64_t tick0 = t40_get_system_tick(c, 0x02b52148ull);
        m_st64(m, (uint32_t)((int64_t)x20 + ((int64_t)core1 << 3) + 0x1928LL), tick0);
    }

    uint32_t x22 = m_ldp32(m, x19 + 0x18u);
    for (uint32_t i = 0u; i < 0x40u; i++) {
        uint32_t ent = x22 + i * 0x50u;
        int32_t  cnt = (int32_t)m_ld32(m, ent + 0x538u);
        if (cnt >= 1) {
            int32_t j = 0;
            do {
                c->x[0] = m_ld64(m, ent + 0x4f8u + ((uint32_t)j << 3));
                t40_call_hle(c, hle_game_02b42080, 0x02b42080ull, 0x02b52180ull);
                j++;
                cnt = (int32_t)m_ld32(m, ent + 0x538u);
            } while (j < cnt);
        }
    }

    int32_t core2 = t40_get_sead_core_id(c, 0x02b521a8ull, 0x02b521b8ull);
    x22 = m_ldp32(m, x19 + 0x18u);

    // Wave Q13: Complement of 0x02b52450 (runs groups where bit in +0x3e4/+0x3e8 is CLEAR),
    // hoisted fx/n_em/base0 + __builtin_ctzll(mask64) + fused single-pass n_em flag scan!
    uint64_t mask64 = ~((uint64_t)m_ld32(m, x22 + 0x3e4u) |
                        ((uint64_t)m_ld32(m, x22 + 0x3e8u) << 32));
    if (mask64 != 0ull) {
        uint64_t m3dc = (uint64_t)m_ld32(m, x22 + 0x3dcu) |
                        ((uint64_t)m_ld32(m, x22 + 0x3e0u) << 32);
        uint64_t m3ec = (uint64_t)m_ld32(m, x22 + 0x3ecu) |
                        ((uint64_t)m_ld32(m, x22 + 0x3f0u) << 32);
        uint32_t mode_cur = m_ld32(m, x22 + 0x398u);
        uint32_t fx       = m_ldp32(m, x22 + 0x18u);
        int32_t  n_em     = (int32_t)m_ld32(m, fx + 0x1b0u);
        uint32_t base0    = (n_em >= 1) ? (m_ldp32(m, fx + 0x1b8u) + 0x100u) : 0u;
#ifndef GAME_HOT_HLE_STANDALONE
        uint8_t  fx_1d9   = (fx != 0u) ? m_ld8(m, fx + 0x1d9u) : 0u;
#endif
        while (mask64 != 0ull) {
            uint32_t i   = (uint32_t)__builtin_ctzll(mask64);
            mask64      &= (mask64 - 1ull);
            uint64_t bit = 1ull << i;

            int zero_spd = ((m3dc & bit) == 0ull) ||
                           (mode_cur == 1u && (m3ec & bit) != 0ull);

#ifndef GAME_HOT_HLE_STANDALONE
            // Wave O Cut C4 Part A: Exact 0x028f0430 early-out (matches 0x02b52450): returns immediately
            // with 0 side effects when fx == 0 || [fx + 0x1d9] == 0 || [fx + 0x438 + i*8] == 0!
            bool fx_active = (fx != 0u && fx_1d9 != 0u &&
                              m_ld64(m, fx + 0x438u + (i << 3)) != 0ull);
            if (fx_active)
#endif
            {
                if (zero_spd) {
                    if (i == 0x3fu) {
                        if (m_ld64(m, fx + 0x1b30u) != 0ull) {
                            uint32_t w3 = (m_ld8(m, fx + 0x2be8u) != 0u) ? 0u : 1u;
                            c->x[0] = (uint64_t)fx;
                            c->x[1] = 0ull;
                            c->x[2] = 0x3full;
                            c->x[3] = (uint64_t)w3;
                            t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                            t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5227cull);
                        }
                    } else {
                        c->x[0] = (uint64_t)fx;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)i;
                        c->x[3] = 0ull;
                        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                        t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5227cull);
                    }
                } else {
                    float spd = m_ldf32(m, x22 + 0x3f4u + (i << 2));
                    if (i == 0x3fu) {
                        if (m_ld64(m, fx + 0x1b30u) != 0ull) {
                            if (m_ld8(m, fx + 0x2be8u) != 0u) {
                                c->x[0] = (uint64_t)fx;
                                c->x[1] = 0ull;
                                c->x[2] = 0x3full;
                                c->x[3] = 0ull;
                                t40_v_set_f32_zero_hi(c, 0u, 0.0f);
                            } else {
                                c->x[0] = (uint64_t)fx;
                                c->x[1] = 0ull;
                                c->x[2] = 0x3full;
                                c->x[3] = 1ull;
                                t40_v_set_f32_zero_hi(c, 0u, spd);
                            }
                            t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5227cull);
                        }
                    } else {
                        c->x[0] = (uint64_t)fx;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)i;
                        c->x[3] = 1ull;
                        t40_v_set_f32_zero_hi(c, 0u, spd);
                        t40_call_hle(c, hle_game_028f0430, 0x028f0430ull, 0x02b5227cull);
                    }
                }
            }

            uint32_t g_ent = x22 + i * 0x50u;
            m_st16(m, g_ent + 0x540u, 0u);
            m_st32(m, g_ent + 0x53cu, 0u);

#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q16 B#8: BeginFrame (0x028efe90) zeroed [fx+0x1b8] and Stage-0/Stage-2 iterate
            // disjoint mask64 complements, so empty groups (!fx_active) have 0 flag bits across n_em.
            if (!fx_active || n_em < 1) continue;
#else
            if (n_em < 1) continue;
#endif

            uint32_t p    = base0 + (i << 2);
            uint32_t bits = 0u;
            for (int32_t j = 0; j < n_em; j++, p += 0x300u) {
                uint32_t v = m_ld32(m, p);
                if (v == 0u) continue;
                if ((v >> 8) & 0xcu) bits |= 2u;
                if (v & 0xfffff3ffu) bits |= 1u;
                if (bits == 3u) break;
            }
            if (bits != 0u) {
                uint32_t flag_va = (uint32_t)((int64_t)g_ent + ((int64_t)core2 << 1) + 0x53cLL);
                m_st16(m, flag_va, (uint16_t)(m_ld16(m, flag_va) | bits));
            }
        }
        x22 = m_ldp32(m, x19 + 0x18u);
    }

    int32_t core3 = t40_get_sead_core_id(c, 0x02b523c0ull, 0x02b523d0ull);
    if (m_ld8(m, (uint32_t)((int64_t)x22 + (int64_t)core3 + 0x194cLL)) == 0u) {
        uint64_t tick1 = t40_get_system_tick(c, 0x02b523f0ull);
        uint64_t start = m_ld64(m, (uint32_t)((int64_t)x22 + ((int64_t)core3 << 3) + 0x1928LL));
        int32_t  slot  = (int32_t)m_ld32(m, (uint32_t)((int64_t)x22 + ((int64_t)core3 << 2) + 0x1940LL));
        uint32_t acc_va = (uint32_t)((int64_t)x22 + ((int64_t)slot << 3) + 0x18f8LL);
        m_st64(m, acc_va, m_ld64(m, acc_va) + (tick1 - start));
        m_st32(m, (uint32_t)((int64_t)x22 + ((int64_t)core3 << 2) + 0x1940LL), 0xffffffffu);
    }
}

// 80. 0x02af9a90 (339 insns): gsys::ModelScene::registerViewContext_
ACNH_HOT void hle_game_02af9a90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    uint32_t w19 = (uint32_t)m_ld16(m, x0 + 0x144u);
    m_st16(m, x0 + 0x144u, (uint16_t)(w19 + 1u));

    uint32_t cap = m_ld32(m, x0 + 0x120u);
    uint32_t arr = m_ldp32(m, x0 + 0x128u);
    uint32_t x23 = (cap > w19) ? (arr + w19 * 0x3d8u) : arr;

    uint64_t v18     = m_ld64(m, x21 + 0x18u);
    uint32_t s8_bits = m_ld32(m, (uint32_t)v18 + 0x144u) ^ 0x80000000u;
    uint32_t vid     = (uint32_t)m_ld8(m, x21 + 8u);
    m_st16(m, x23 + 0u, (uint16_t)vid);
    m_st16(m, x23 + 2u, (uint16_t)(1u << (vid & 31u)));

    // Compact loop replacing 28 unrolled pair stores (+0x18..+0xf0 and +0xf8..+0x1d0)
    for (uint32_t i = 0u; i < 28u; i++) {
        uint64_t p = v18 + (uint64_t)(i * 0x410u);
        m_st64(m, x23 + 0x18u + (i << 3), p + 0x60ull);
        m_st64(m, x23 + 0xf8u + (i << 3), p + 0x2a0ull);
    }

    c->x[0] = (uint64_t)x20;
    t40_call(c, 0x02aeef00ull, 0x02af9e64ull);
    uint32_t v3f0 = m_ld32(m, x21 + 0x3f0u) ^ 0x80000000u;
    m_st32(m, x23 + 4u, ((c->x[0] & 1ull) != 0ull) ? v3f0 : s8_bits);
    m_st32(m, x23 + 8u, m_ld32(m, x21 + 0x3f4u) ^ 0x80000000u);

    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)m_ld8(m, x21 + 8u);
    t40_call(c, 0x02af2f00ull, 0x02af9e90ull);
    uint32_t v3f8 = m_ld32(m, x21 + 0x3f8u) ^ 0x80000000u;
    m_st32(m, x23 + 0xcu, ((c->x[0] & 1ull) != 0ull) ? v3f8 : s8_bits);
    m_st32(m, x23 + 0x10u, m_ld32(m, x21 + 0x3fcu));

    uint64_t p18 = m_ld64(m, x21 + 0x18u);
    m_st64(m, x23 + 0x3c0u, p18);
    m_st64(m, x23 + 0x3c8u, p18 + 0xc0ull);

    uint32_t x22 = x20 + 0x15f8u;
    uint32_t w24 = 0u;
    if ((m_ld8(m, x20 + 0x1a34u) & 1u) != 0u &&
        m_ld8(m, m_ldp32(m, x20 + 0x1600u) + 0x510u) != 0u &&
        (m_ld8(m, x20 + 0x1db8u) != 0u || m_ld8(m, x20 + 0x26d8u) != 0u)) {
        w24 = 0x10u;
    }

    uint32_t w25 = (uint32_t)m_ld8(m, x21 + 8u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave R2 Eng 7: When Clean DepthShadow OFF is active for view 0, clear BOTH directional
    // DepthShadow bit 0x20 in [x23+0x14] AND cascade-cull flag [x23+0x3d0] (preserving static
    // shadow w24=0x10!). Previously t12_mdl.c zeroed f12 while leaving bit 0x20 set, which made
    // tbl1 keep e0c=0x1e0 != 0 for 100% of off-screen shadow casters -> dead instance pushes,
    // dead tbl2 shape loops, and dead 0x02ad9020/0x0295f8a0 bone view transforms!
    if (__builtin_expect(t40_depth_shadow_view_clean_off(m, x22, w25), 0)) {
        m_st32(m, x23 + 0x14u, w24);
        m_st8(m, x23 + 0x3d0u, 0u);
    } else
#endif
    {
        c->x[0] = (uint64_t)x22;
        t40_call(c, 0x02b26e90ull, (w24 != 0u) ? 0x02af9f08ull : 0x02af9f24ull);
        uint32_t w8 = 0u;
        if ((c->x[0] & 1ull) != 0ull &&
            (m_ld32(m, x20 + 0x1b48u) & (1u << (w25 & 31u))) != 0u) {
            w8 = 0x20u;
        }
        m_st32(m, x23 + 0x14u, w8 | w24);

        uint32_t w24b = (uint32_t)m_ld8(m, x21 + 8u);
        c->x[0] = (uint64_t)x22;
        t40_call(c, 0x02b26e90ull, 0x02af9f54ull);
        uint8_t b3d0 = 0u;
        if ((c->x[0] & 1ull) != 0ull &&
            (m_ld32(m, x20 + 0x1b48u) & (1u << (w24b & 31u))) != 0u) {
            uint32_t vid2 = (uint32_t)m_ld8(m, x21 + 8u);
            if ((m_ld32(m, x20 + 0x1b4cu) & (1u << (vid2 & 31u))) != 0u) {
                b3d0 = 1u;
            }
        }
        m_st8(m, x23 + 0x3d0u, b3d0);
    }

    static const uint32_t k_sub_offs[5] = { 0x1d8u, 0x218u, 0x258u, 0x298u, 0x2d8u };
    static const uint64_t k_sub_lrs[5]  = {
        0x02af9f94ull, 0x02af9f9cull, 0x02af9fa4ull, 0x02af9facull, 0x02af9fb4ull
    };
    for (uint32_t i = 0u; i < 5u; i++) {
        c->x[0] = (uint64_t)(x23 + k_sub_offs[i]);
        t40_call(c, 0x02ae3d80ull, k_sub_lrs[i]);
    }
    c->x[0] = (uint64_t)(x23 + 0x318u);
    t40_call(c, 0x02b55bc0ull, 0x02af9fbcull);

    c->x[0] = (uint64_t)w19;
}

// 81. 0x02b09700 (340 insns): gsys::ModelScene::calcOcclusionQueryView_
ACNH_HOT void hle_game_02b09700(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp = (uint64_t)sp32;

    uint32_t mode = m_ld32(m, self + 0x20u);
    m_st8(m, view + 9u, (mode == 2u) ? 1u : ((mode == 3u) ? 2u : 0u));

    const float k_255      = 255.0f;
    const float k_65535    = 65535.0f;
    const float k_neg65535 = -65535.0f;
    const float k_16       = 16.0f;

    m_stf32(m, view + 0x344u, (float)(uint32_t)m_ld8(m, self + 0x2bu) / k_255);
    m_stf32(m, view + 0x348u, (float)(uint32_t)m_ld8(m, self + 0x2au) / k_255);
    m_stf32(m, view + 0x34cu, (float)(uint32_t)m_ld8(m, self + 0x29u) / k_255);
    m_stf32(m, view + 0x350u, (float)(uint32_t)m_ld8(m, self + 0x28u) / k_255);

    uint32_t fl10 = m_ld32(m, self + 0x10u);
    if ((fl10 & 0x10u) != 0u) {
        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
        t40_v_set_f32_zero_hi(c, 1u, 0.0f);
        c->x[0] = (uint64_t)view;
        c->x[1] = 1ull;
        t40_call(c, 0x02ade850ull, 0x02b09bd4ull);
        fl10 = m_ld32(m, self + 0x10u);
    }
    if ((fl10 & 0x20u) != 0u) {
        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
        t40_v_set_f32_zero_hi(c, 1u, 0.0f);
        c->x[0] = (uint64_t)view;
        c->x[1] = 2ull;
        t40_call(c, 0x02ade850ull, 0x02b09bf4ull);
        fl10 = m_ld32(m, self + 0x10u);
    }
    if ((fl10 & 0x40u) != 0u) {
        t40_v_set_f32_zero_hi(c, 0u, 0.0f);
        t40_v_set_f32_zero_hi(c, 1u, 0.0f);
        c->x[0] = (uint64_t)view;
        c->x[1] = 3ull;
        t40_call(c, 0x02ade850ull, 0x02b097dcull);
    }

    uint32_t vid  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t cap  = m_ld32(m, self + 0x68u);
    uint32_t arr  = m_ldp32(m, self + 0x70u);
    uint32_t ent  = (cap > vid) ? (arr + vid * 0x18u) : arr;
    uint32_t cur  = (uint32_t)m_ld8(m, ent);
    uint32_t nbuf = m_ld32(m, ent + 8u);
    uint32_t nxt  = ((int32_t)nbuf <= (int32_t)((cur + 1u) & 0xffu)) ? 0u : (cur + 1u);
    m_st8(m, ent, (uint8_t)nxt);
    uint32_t idx  = nxt & 0xffu;
    uint32_t base = m_ldp32(m, ent + 0x10u);
    uint32_t x21  = (nbuf > idx) ? (base + idx * 0x350u) : base;

    int32_t w2 = (int32_t)m_ld32(m, x21 + 0x244u);
    if (w2 >= 1) {
        uint32_t w8_cnt  = m_ld32(m, x21 + 0x248u);
        uint32_t cnt     = (w8_cnt < (uint32_t)w2) ? w8_cnt : (uint32_t)w2;
        uint32_t x20_ubo = x21 + 0x2d0u;
        uint32_t w1_out;

        if (cnt != 0u) {
            float    s_span   = m_ldf32(m, x21 + 0xe4u) - m_ldf32(m, x21 + 0xe0u);
            uint32_t arr250   = m_ldp32(m, x21 + 0x250u);
            uint64_t str_vt   = m_ld64(m, 0x042d0668u) + 0x10ull;
            int32_t  last_w1  = 0;

            for (uint32_t x24 = 0u; x24 < cnt; x24++) {
                uint32_t w19_idx = (uint32_t)m_ld16(m, x21 + 0x30au) * (uint32_t)m_ld8(m, x21 + 0x309u) + x24;
                uint32_t sz0 = m_ld32(m, x21 + 0x300u);
                uint32_t al0 = t40_call_ubo_vfn20(c, x20_ubo, 0x02b098d0ull);
                uint32_t al1 = t40_call_ubo_vfn20(c, x20_ubo, 0x02b098e8ull);
                uint32_t strd0 = (sz0 + al0 - 1u) & (0u - al1);
                m_st32(m, sp32 + 0x78u, strd0 * w19_idx + m_ld32(m, x21 + 0x2e8u));
                m_st32(m, sp32 + 0x7cu, m_ld32(m, x21 + 0x2ecu));
                m_st64(m, sp32 + 0x80u, m_ld64(m, x21 + 0x2f0u));
                m_st64(m, sp32 + 0x88u, m_ld64(m, x21 + 0x2f8u));
                c->x[0] = (uint64_t)(sp32 + 0x78u);
                c->x[1] = (uint64_t)m_ld32(m, x21 + 0x300u);
                t40_call(c, 0x029c3ad0ull, 0x02b09918ull);

                uint64_t x19_b = m_ld64(m, x21 + 0x2e0u);
                uint32_t sz1   = m_ld32(m, x21 + 0x300u);
                uint32_t al2   = t40_call_ubo_vfn20(c, x20_ubo, 0x02b09930ull);
                uint32_t al3   = t40_call_ubo_vfn20(c, x20_ubo, 0x02b09948ull);
                uint32_t strd1 = (sz1 + al2 - 1u) & (0u - al3);
                c->x[0] = (uint64_t)x20_ubo;
                c->x[1] = x19_b + (uint64_t)x24 * (uint64_t)strd1;
                c->x[2] = 0ull;
                c->x[3] = 0ull;
                t40_call(c, 0x029c48a0ull, 0x02b09964ull);

                uint32_t hdr = (uint32_t)c->x[0];
                float    s4  = (float)m_ld32(m, hdr + 0xcu) / k_65535;
                uint32_t u1  = m_ld32(m, hdr + 4u);
                uint32_t u2  = m_ld32(m, hdr + 8u);
                float    e0  = m_ldf32(m, x21 + 0xe0u);
                int32_t  w19 = (int32_t)m_ld32(m, hdr + 0u);
                float    s3  = (s4 > 0.0f) ? (s4 / (float)w19) : 0.0f;

                last_w1 = (int32_t)m_ld32(m, self + 0x64u);
                if (last_w1 >= 1) {
                    float    v60 = (s_span * ((float)u1 / k_neg65535)) - e0;
                    float    v5c = (s_span * ((float)u2 / k_neg65535)) - e0;
                    float    v58 = t40_fneg_s(s_span * s3) - e0;
                    float    fw19 = (float)w19;
                    uint32_t x25 = arr250 + x24 * 0x130u;

                    int64_t x28 = 0;
                    do {
                        uint32_t x27   = (uint32_t)(x28 + 1);
                        uint64_t x22_b = m_ld64(m, x21 + 0x2e0u);
                        uint32_t sz2   = m_ld32(m, x21 + 0x300u);
                        uint32_t al4   = t40_call_ubo_vfn20(c, x20_ubo, 0x02b09a2cull);
                        uint32_t al5   = t40_call_ubo_vfn20(c, x20_ubo, 0x02b09a44ull);
                        uint32_t strd2 = (sz2 + al4 - 1u) & (0u - al5);
                        c->x[0] = (uint64_t)x20_ubo;
                        c->x[1] = x22_b + (uint64_t)x24 * (uint64_t)strd2;
                        c->x[2] = 0ull;
                        c->x[3] = (uint64_t)x27;
                        t40_call(c, 0x029c48a0ull, 0x02b09a64ull);

                        uint32_t ep = (uint32_t)c->x[0];
                        uint32_t w8 = m_ld32(m, ep + 0u);
                        uint32_t w9 = m_ld32(m, ep + 4u);
                        float s8_v  = ((float)(w8 >> 16) / k_65535) * k_16;
                        float s13_v = ((float)(w9 >> 16) / k_65535) * k_16;
                        float s14_v = 0.0f;
                        if (w19 >= 1) {
                            s14_v = (((float)m_ld32(m, ep + 8u) / k_255) * k_16) / fw19;
                        }
                        float e0_cur = m_ldf32(m, x21 + 0xe0u);
                        float s15_v  = (s_span * ((float)(w8 & 0xffffu) / k_neg65535)) - e0_cur;
                        float s9_v   = (s_span * ((float)(w9 & 0xffffu) / k_neg65535)) - e0_cur;

                        uint64_t empty_s = m_ld64(m, 0x042d0660u);
                        m_st64(m, sp32 + 0x78u, str_vt); m_st64(m, sp32 + 0x80u, empty_s);
                        m_st64(m, sp32 + 0x88u, str_vt); m_st64(m, sp32 + 0x90u, empty_s);
                        m_st64(m, sp32 + 0x98u, str_vt); m_st64(m, sp32 + 0xa0u, empty_s);
                        m_st64(m, sp32 + 0xa8u, str_vt); m_st64(m, sp32 + 0xb0u, empty_s);

                        c->x[0] = (uint64_t)(sp32 + 0x78u);
                        c->x[1] = (uint64_t)x25;
                        t40_call(c, 0x029904f0ull, 0x02b09b04ull);

                        c->x[0] = (uint64_t)(sp32 + 0x88u);
                        c->x[1] = (uint64_t)(x25 + 0x10u);
                        t40_call(c, 0x029904f0ull, 0x02b09b10ull);

                        c->x[0] = (uint64_t)(sp32 + 0x98u);
                        c->x[1] = (uint64_t)(x25 + 0x20u);
                        t40_call(c, 0x029904f0ull, 0x02b09b1cull);

                        c->x[0] = (uint64_t)(sp32 + 0xa8u);
                        c->x[1] = (uint64_t)((x28 < 0x10) ? (x25 + 0x30u + (uint32_t)(x28 << 4)) : (x25 + 0x30u));
                        t40_call(c, 0x029904f0ull, 0x02b09b30ull);

                        m_stf32(m, sp32 + 0xb8u, s8_v);
                        m_stf32(m, sp32 + 0xbcu, s15_v);
                        m_stf32(m, sp32 + 0xc0u, s13_v);
                        m_stf32(m, sp32 + 0xc4u, s9_v);
                        m_stf32(m, sp32 + 0xc8u, v60);
                        m_stf32(m, sp32 + 0xccu, v5c);
                        m_stf32(m, sp32 + 0xd0u, s14_v);
                        m_stf32(m, sp32 + 0xd4u, v58);
                        m_st32(m,  sp32 + 0xd8u, (uint32_t)w19);
                        m_st64(m,  sp32 + 0xe0u, (uint64_t)x21);
                        m_st32(m,  sp32 + 0xe8u, m_ld32(m, x21 + 0x238u));
                        m_st32(m,  sp32 + 0xecu, m_ld32(m, x21 + 0x23cu));
                        m_st32(m,  sp32 + 0xf0u, m_ld32(m, x21 + 0x240u));

                        uint64_t cb = m_ld64(m, m_ldp32(m, self + 0x78u));
                        c->x[0] = (uint64_t)(self + 0x78u);
                        c->x[1] = (uint64_t)(sp32 + 0x78u);
                        t40_call(c, cb, 0x02b09b88ull);

                        last_w1 = (int32_t)m_ld32(m, self + 0x64u);
                        x28 = (int64_t)x27;
                    } while (x28 < (int64_t)last_w1);
                }
            }
            w1_out = (uint32_t)last_w1;
            w2     = (int32_t)m_ld32(m, x21 + 0x244u);
        } else {
            w1_out = m_ld32(m, self + 0x64u);
        }

        c->x[0] = (uint64_t)x20_ubo;
        c->x[1] = (uint64_t)w1_out;
        c->x[2] = (uint64_t)(uint32_t)w2;
        t40_call(c, 0x02b09290ull, 0x02b09c14ull);
    }

    c->x[0] = m_ld64(m, self + 0xb8u);
    t40_call(c, 0x02a77f30ull, 0x02b09c20ull);
    c->sp = saved_sp;
}

// 82. 0x02ad1a50 (623 insns): gsys::ModelMgr::calcAdaptiveQuality_
ACNH_HOT void hle_game_02ad1a50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t g_drs_slot = m_ldp32(m, 0x0431a230u);
    uint32_t n8         = m_ld32(m, x20 + 8u);
    uint32_t g_drs      = m_ldp32(m, g_drs_slot);
    m_st32(m, x20 + 0x18u, m_ld32(m, g_drs + 0x50u));
    if (n8 == 0u) return;

    if (m_ld32(m, g_drs + 0x4cu) != 0u) {
        const float k_001   = t40_u32_to_f32(0x3c23d70au); // 0.01f
        const float k_100   = 100.0f;
        const float k_0999  = t40_u32_to_f32(0x3f7fbe77u); // 0.999f
        const float k_1     = 1.0f;

        uint32_t arr10 = m_ldp32(m, x20 + 0x10u);
        uint32_t idx   = 0u;
        for (;;) {
            uint32_t elem = arr10 + idx * 0x588u;
            uint32_t w24  = m_ld32(m, elem + 0x10u);
            uint32_t x23p = m_ldp32(m, elem + 0x18u);

            if (w24 != 0u) {
                for (uint32_t k = 0u; k < w24; k++) {
                    int32_t n_sc = (int32_t)m_ld32(m, x19);
                    if (n_sc != 0) {
                        uint32_t obj = m_ldp32(m, x23p + (k << 3));
                        uint32_t f1c = m_ld32(m, x20 + 0x1cu) & 1u;
                        uint32_t scs = m_ldp32(m, x19 + 8u);
                        uint32_t rem = (uint32_t)n_sc;
                        for (uint32_t si = 0u; si < rem; si++) {
                            uint64_t fn = m_ld64(m, m_ldp32(m, obj) + 0x10u);
                            c->x[0] = (uint64_t)obj;
                            c->x[1] = (uint64_t)si;
                            c->x[2] = m_ld64(m, scs + (si << 3));
                            c->x[3] = (uint64_t)f1c;
                            t40_call(c, fn, 0x02ad1b34ull);
                        }
                    }
                }
            }

            if ((m_ld8(m, x20 + 0x1cu) & 1u) == 0u) {
                // Early-exit branch (0x02ad2384): calls vt[+0x20] on this elem's items and returns!
                uint32_t w22_e = m_ld32(m, elem + 0x10u);
                if (w22_e != 0u) {
                    uint32_t x24p = m_ldp32(m, elem + 0x18u);
                    for (uint32_t k = 0u; k < w22_e; k++) {
                        int32_t n_sc = (int32_t)m_ld32(m, x19);
                        if (n_sc != 0) {
                            uint32_t obj = m_ldp32(m, x24p + (k << 3));
                            uint32_t scs = m_ldp32(m, x19 + 8u);
                            uint32_t rem = (uint32_t)n_sc;
                            for (uint32_t si = 0u; si < rem; si++) {
                                uint64_t fn = m_ld64(m, m_ldp32(m, obj) + 0x20u);
                                c->x[0] = (uint64_t)obj;
                                c->x[1] = (uint64_t)si;
                                c->x[2] = m_ld64(m, scs + (si << 3));
                                t40_call(c, fn, 0x02ad23ccull);
                            }
                        }
                    }
                }
                return;
            }

            uint32_t w26 = (uint32_t)m_ld8(m, elem + 0x7cu);
            uint32_t w22 = m_ld32(m, x20 + 0x18u);
            uint32_t b7c = ((w26 << 1) | ((idx == w22) ? 1u : 0u)) & 0xffu;
            m_st8(m, elem + 0x7cu, (uint8_t)b7c);

            uint32_t w8_raw;
            float    s0;
            if ((w26 & 2u) != 0u) {
                uint32_t d0 = m_ldp32(m, g_drs_slot) + 8u;
                uint32_t de = (idx < 2u) ? (d0 + (idx << 5)) : d0;
                w8_raw = m_ld32(m, de + 4u);
                m_st32(m, elem + 0u, w8_raw);
                s0 = t40_u32_to_f32(w8_raw);

                uint32_t d1  = m_ldp32(m, g_drs_slot) + 8u;
                uint32_t de1 = (idx < 2u) ? (d1 + (idx << 5)) : d1;
                uint32_t src_v;
                if (m_ld32(m, de1 + 0x18u) != 0u) {
                    uint32_t ring_base = m_ldp32(m, de1 + 8u);
                    int32_t  w11_cap   = (int32_t)m_ld32(m, de1 + 0x10u);
                    int32_t  w9_pos    = (int32_t)m_ld32(m, de1 + 0x14u);
                    int32_t  r_idx     = (w9_pos < w11_cap) ? w9_pos : (w9_pos - w11_cap);
                    src_v = (uint32_t)((int64_t)ring_base + (int64_t)r_idx * 0x18LL) + 0x14u;
                } else {
                    src_v = de1 + 4u;
                }
                m_st32(m, elem + 8u, m_ld32(m, src_v));
            } else {
                w8_raw = m_ld32(m, elem + 0u);
                s0     = t40_u32_to_f32(w8_raw);
            }

            float s3_tgt = m_ldf32(m, x20 + 0x24u);
            float s1_diff = s0 - s3_tgt;
            float s1      = (s1_diff < 0.0f) ? t40_fneg_s(s1_diff) : s1_diff;
            float s4_ref  = s0;
            if ((m_ld8(m, x20 + 0x1du) & 4u) != 0u) {
                s4_ref  = m_ldf32(m, elem + 8u);
                s1_diff = s4_ref - s3_tgt;
                s1      = (s1_diff < 0.0f) ? t40_fneg_s(s1_diff) : s1_diff;
            }
            float s3 = s3_tgt - s4_ref;
            float s4 = s3 * k_001;

            uint32_t p15    = (s4 < 0.0f) ? (elem + 0x34u) : (elem + 0x3cu);
            uint32_t p17    = (s4 < 0.0f) ? (elem + 0x30u) : (elem + 0x38u);
            float    s2     = t40_u32_to_f32(w8_raw);
            float    s5     = s0;
            uint32_t w0_raw = w8_raw;
            uint32_t w1_rst = 0u;
            uint32_t w18    = m_ld32(m, elem + 0x74u);

            for (;;) {
                switch (w18) {
                case 0u:
                    if ((w26 & 2u) != 0u) {
                        if (s3 > 0.0f) {
                            w18 = 1u;
                            m_st32(m, elem + 0x74u, 1u);
                        } else {
                            uint32_t f20 = m_ld32(m, x20 + 0x20u);
                            if ((f20 & 2u) != 0u && m_ldf32(m, elem + 0x48u) > 0.0f) {
                                m_st32(m, elem + 0x48u, 0u);
                                w1_rst = 1u;
                            } else if ((f20 & 4u) != 0u && m_ld8(m, elem + 0x60u) == 0u) {
                                w1_rst = 1u;
                                m_st8(m, elem + 0x60u, 1u);
                            } else {
                                w18 = 4u;
                                m_st32(m, elem + 0x74u, 4u);
                            }
                        }
                    }
                    break;
                case 1u:
                    if ((w26 & 2u) != 0u) {
                        if (s3 < 0.0f) {
                            w18 = 0u;
                            m_st32(m, elem + 0x74u, 0u);
                        } else {
                            uint32_t f20 = m_ld32(m, x20 + 0x20u);
                            if ((f20 & 4u) != 0u && m_ld8(m, elem + 0x60u) != 0u &&
                                m_ldf32(m, elem + 0x68u) < s3) {
                                w18 = 2u;
                                m_st32(m, elem + 0x74u, 2u);
                            } else if ((f20 & 2u) != 0u && m_ldf32(m, elem + 0x48u) == 0.0f &&
                                       m_ldf32(m, elem + 0x50u) < s3) {
                                w18 = 3u;
                                m_st32(m, elem + 0x74u, 3u);
                            }
                        }
                    }
                    break;
                case 2u: {
                    uint32_t sub = m_ld32(m, elem + 0x78u);
                    switch (sub) {
                    case 0u:
                        w1_rst = 1u;
                        if (idx == w22) {
                            m_st8(m, elem + 0x60u, 0u);
                            m_st32(m, elem + 0x04u, w8_raw);
                            s0     = s2;
                            w0_raw = w8_raw;
                            s5     = s2;
                            m_st32(m, elem + 0x78u, 1u);
                        }
                        break;
                    case 1u:
                        w1_rst = 1u;
                        m_st8(m, elem + 0x60u, 1u);
                        m_st32(m, elem + 0x78u, 2u);
                        break;
                    case 2u: {
                        float diff = (s0 - m_ldf32(m, elem + 0x04u)) + m_ldf32(m, x20 + 0x2cu);
                        w0_raw = t40_f32_to_u32(s0);
                        if (m_ldf32(m, elem + 0x64u) < diff) {
                            m_stf32(m, elem + 0x68u, diff);
                        }
                        m_st32(m, elem + 0x78u, 3u);
                        w1_rst = 1u;
                        s5     = s0;
                        break;
                    }
                    case 3u:
                        if ((w26 & 2u) != 0u) {
                            if (m_ld8(m, elem + 0x60u) != 0u && m_ldf32(m, elem + 0x68u) < s3) {
                                m_st8(m, elem + 0x60u, 0u);
                            } else {
                                w18 = 1u;
                                m_st32(m, elem + 0x74u, 1u);
                            }
                            m_st32(m, elem + 0x78u, 4u);
                        }
                        w1_rst = 1u;
                        break;
                    case 4u:
                        w1_rst = 1u;
                        if ((w26 & 2u) != 0u) {
                            w18 = 1u;
                            m_st32(m, elem + 0x74u, 1u);
                        }
                        break;
                    default:
                        w18 = 1u;
                        m_st32(m, elem + 0x74u, 1u);
                        w1_rst = 1u;
                        break;
                    }
                    break;
                }
                case 3u: {
                    uint32_t sub = m_ld32(m, elem + 0x78u);
                    switch (sub) {
                    case 0u:
                        w1_rst = 1u;
                        if (idx == w22) {
                            m_st32(m, elem + 0x48u, 0x3a83126fu);
                            m_st32(m, elem + 0x04u, w0_raw);
                            s5 = t40_u32_to_f32(w0_raw);
                            m_st32(m, elem + 0x78u, 1u);
                        }
                        break;
                    case 1u:
                        m_st32(m, elem + 0x48u, 0u);
                        w1_rst = 1u;
                        m_st32(m, elem + 0x78u, 2u);
                        break;
                    case 2u: {
                        float diff = (s5 - m_ldf32(m, elem + 0x04u)) + m_ldf32(m, x20 + 0x2cu);
                        if (m_ldf32(m, elem + 0x4cu) < diff) {
                            m_stf32(m, elem + 0x50u, diff);
                        }
                        m_st32(m, elem + 0x78u, 3u);
                        w1_rst = 1u;
                        break;
                    }
                    case 3u:
                        if ((w26 & 2u) != 0u) {
                            if (m_ldf32(m, elem + 0x48u) == 0.0f && m_ldf32(m, elem + 0x50u) < s3) {
                                m_st32(m, elem + 0x48u, 0x3a83126fu);
                            } else {
                                w18 = 1u;
                                m_st32(m, elem + 0x74u, 1u);
                            }
                        }
                        w1_rst = 1u;
                        break;
                    case 4u:
                        w1_rst = 1u;
                        if ((w26 & 2u) != 0u) {
                            w18 = 1u;
                            m_st32(m, elem + 0x74u, 1u);
                        }
                        break;
                    default:
                        w18 = 1u;
                        m_st32(m, elem + 0x74u, 1u);
                        w1_rst = 1u;
                        break;
                    }
                    break;
                }
                case 4u:
                    if ((w26 & 2u) != 0u) {
                        if ((m_ld8(m, x20 + 0x1du) & 8u) == 0u || !(s1 < m_ldf32(m, x20 + 0x28u))) {
                            float s17_v = m_ldf32(m, p15) * m_ldf32(m, p17);
                            float s6    = m_ldf32(m, elem + 0x28u) + (s4 * s17_v);
                            m_stf32(m, elem + 0x28u, s6);
                            float s7 = m_ldf32(m, elem + 0x2cu);
                            if (s7 >= k_1) {
                                s7 = k_0999;
                                m_st32(m, elem + 0x2cu, 0x3f7fbe77u);
                            }
                            float s7_new = (s6 < s7) ? s7 : s6;
                            int   do_cl  = (s6 < s7) ? 1 : (s7_new > k_1);
                            if (do_cl) {
                                s6 = (s7_new < k_1) ? s7_new : k_1;
                                m_stf32(m, elem + 0x28u, s6);
                            }
                            if (s6 == k_1) {
                                w18 = 1u;
                                m_st32(m, elem + 0x74u, 1u);
                            }
                        }
                    }
                    break;
                default:
                    break;
                }

                uint32_t old_prev = m_ld32(m, elem + 0x70u);
                m_st32(m, elem + 0x70u, w18);
                if (old_prev == w18) {
                    break;
                }
                m_st32(m, elem + 0x78u, 0u);
            }

            if ((w1_rst & 1u) != 0u) {
                uint32_t d0 = m_ldp32(m, g_drs_slot) + 8u;
                uint32_t de = (idx < 2u) ? (d0 + (idx << 5)) : d0;
                m_st64(m, de + 0x14u, 0ull);
            }

            uint32_t w23_n = m_ld32(m, elem + 0x10u);
            if (w23_n != 0u) {
                uint32_t x27p = m_ldp32(m, elem + 0x18u);
                for (uint32_t k = 0u; k < w23_n; k++) {
                    uint32_t obj = m_ldp32(m, x27p + (k << 3));
                    c->x[0] = (uint64_t)obj;
                    t40_call(c, m_ld64(m, m_ldp32(m, obj) + 8u), 0x02ad20acu);

                    uint32_t f20  = m_ld32(m, x20 + 0x20u);
                    uint32_t scs  = m_ldp32(m, x19 + 8u);
                    uint32_t obj2 = m_ldp32(m, x27p + (k << 3));
                    int32_t  n_sc = (int32_t)m_ld32(m, x19);
                    if (n_sc != 0) {
                        uint32_t rem = (uint32_t)n_sc;
                        uint32_t off = ((f20 & (1u << (k & 31u))) != 0u) ? 0x18u : 0x20u;
                        uint64_t lr  = (off == 0x18u) ? 0x02ad20f0ull : 0x02ad2124ull;
                        for (uint32_t si = 0u; si < rem; si++) {
                            uint64_t fn = m_ld64(m, m_ldp32(m, obj2) + off);
                            c->x[0] = (uint64_t)obj2;
                            c->x[1] = (uint64_t)si;
                            c->x[2] = m_ld64(m, scs + (si << 3));
                            t40_call(c, fn, lr);
                        }
                    }
                }
            }

            uint32_t hbase = elem + 0x7du;
            uint32_t ridx  = m_ld32(m, elem + 0x580u);
            uint32_t hslot = (ridx < 0x100u) ? (hbase + ridx * 5u) : hbase;
            m_st8(m, hslot + 1u, (uint8_t)t40_fcvtzs_f32(m_ldf32(m, elem + 0x00u)));
            m_st8(m, hslot + 2u, (uint8_t)t40_fcvtzs_f32(m_ldf32(m, elem + 0x68u)));
            m_st8(m, hslot + 3u, (uint8_t)t40_fcvtzs_f32(m_ldf32(m, elem + 0x50u)));
            m_st8(m, hslot + 4u, (uint8_t)t40_fcvtzs_f32(m_ldf32(m, elem + 0x28u) * k_100));

            uint8_t flg = m_ld8(m, hslot);
            flg = (idx == w22)                         ? (uint8_t)(flg | 0x01u) : (uint8_t)(flg & 0xfeu);
            flg = ((w26 & 2u) != 0u)                   ? (uint8_t)(flg | 0x02u) : (uint8_t)(flg & 0xfdu);
            flg = (m_ldf32(m, elem + 0x48u) == 0.0f)   ? (uint8_t)(flg | 0x04u) : (uint8_t)(flg & 0xfbu);
            flg = (m_ld8(m, elem + 0x60u) != 0u)       ? (uint8_t)(flg | 0x08u) : (uint8_t)(flg & 0xf7u);
            flg = (m_ldf32(m, elem + 0x28u) != k_1)    ? (uint8_t)(flg | 0x10u) : (uint8_t)(flg & 0xefu);
            m_st8(m, hslot, flg);

            idx++;
            if (idx == n8) break;
            uint32_t cur_4c = m_ld32(m, m_ldp32(m, g_drs_slot) + 0x4cu);
            if (idx >= cur_4c) break;
        }
    }

    uint32_t n_final = m_ld32(m, x20 + 8u);
    if (n_final != 0u) {
        uint32_t base = m_ldp32(m, x20 + 0x10u);
        for (uint32_t i = 0u; i < n_final; i++) {
            uint32_t p580 = base + i * 0x588u + 0x580u;
            uint32_t cur  = m_ld32(m, p580);
            uint32_t nxt  = ((uint32_t)(cur + 1u) > 0xffu) ? 0u : (cur + 1u);
            m_st32(m, p580, nxt);
        }
    }
}

// ============================================================================
// Section G: Wave O Eng 5 (Arch 4 Cut C4 Part C) — 5 Native VFX HLEs (0-ULP)
//   0x028d34a0: nn::vfx::EmitterSet::Calculate
//   0x028d3860: nn::vfx::EmitterSet::CalculateEmitter
//   0x028d75e0: nn::vfx::EmitterCalc::EmitParticle
//   0x028dfc50: nn::vfx::EmitterCalc::CalculateParticleField
//   0x028db9a0: nn::vfx::EmitShapeCircle::Emit
// ============================================================================

// Exact ARM64 `fcvtms w, s` (floor toward -inf, NaN -> 0, saturate to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t t40_fcvtms_f32(float x) {
    float r = floorf(x);
    if (r != r) return 0;
    if (r >= 2147483648.0f) return INT32_MAX;
    if (r <= -2147483648.0f) return INT32_MIN;
    return (int32_t)r;
}

// Exact ARM64 `sdiv + msub` signed remainder (div-by-0 -> a, INT32_MIN % -1 -> 0).
ACNH_ALWAYS_INLINE int32_t t40_smod32(int32_t a, int32_t b) {
    if (b == 0) return a;
    if (a == INT32_MIN && b == -1) return 0;
    return a - (a / b) * b;
}

// Exact AArch64 FRSQRTE / FRSQRTS (float32, RN default) for 0x028db9a0
static const uint8_t t40_rsqrt_tab[384] = {
    255, 253, 251, 249, 247, 245, 243, 242, 240, 238, 236, 234, 233, 231, 229, 228,
    226, 224, 223, 221, 219, 218, 216, 215, 213, 212, 210, 209, 207, 206, 204, 203,
    201, 200, 198, 197, 196, 194, 193, 192, 190, 189, 188, 186, 185, 184, 183, 181,
    180, 179, 178, 176, 175, 174, 173, 172, 170, 169, 168, 167, 166, 165, 164, 163,
    162, 160, 159, 158, 157, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146,
    145, 144, 143, 142, 141, 140, 140, 139, 138, 137, 136, 135, 134, 133, 132, 131,
    131, 130, 129, 128, 127, 126, 126, 125, 124, 123, 122, 121, 121, 120, 119, 118,
    118, 117, 116, 115, 114, 114, 113, 112, 111, 111, 110, 109, 109, 108, 107, 106,
    105, 105, 104, 104, 103, 103, 101, 101, 100, 100,  99,  99,  97,  97,  96,  96,
     95,  95,  93,  93,  92,  92,  91,  91,  90,  90,  88,  88,  87,  87,  86,  86,
     85,  85,  84,  84,  82,  82,  81,  81,  80,  80,  79,  79,  78,  78,  77,  77,
     76,  76,  75,  75,  74,  74,  72,  72,  71,  71,  70,  70,  69,  69,  68,  68,
     67,  67,  66,  66,  65,  65,  64,  64,  63,  63,  62,  62,  61,  61,  60,  60,
     60,  60,  59,  59,  58,  58,  57,  57,  56,  56,  55,  55,  54,  54,  53,  53,
     52,  52,  51,  51,  51,  51,  50,  50,  49,  49,  48,  48,  47,  47,  46,  46,
     46,  46,  45,  45,  44,  44,  43,  43,  42,  42,  42,  42,  41,  41,  40,  40,
     39,  39,  38,  38,  38,  38,  37,  37,  36,  36,  35,  35,  35,  35,  34,  34,
     33,  33,  33,  33,  32,  32,  31,  31,  30,  30,  30,  30,  29,  29,  28,  28,
     28,  28,  27,  27,  26,  26,  26,  26,  25,  25,  24,  24,  24,  24,  23,  23,
     22,  22,  22,  22,  21,  21,  20,  20,  20,  20,  19,  19,  19,  19,  18,  18,
     17,  17,  17,  17,  16,  16,  16,  16,  15,  15,  14,  14,  14,  14,  13,  13,
     13,  13,  12,  12,  11,  11,  11,  11,  10,  10,  10,  10,   9,   9,   9,   9,
      8,   8,   8,   8,   7,   7,   6,   6,   6,   6,   5,   5,   5,   5,   4,   4,
      4,   4,   3,   3,   3,   3,   2,   2,   2,   2,   1,   1,   1,   1,   0,   0,
};

ACNH_ALWAYS_INLINE float t40_arm_frsqrte_f32(float a) {
    uint32_t x   = t40_f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return t40_u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return t40_u32_to_f32(s | 0x7f800000u);
    if (s)                 return t40_u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t40_rsqrt_tab[scaled - 128];
    return t40_u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

ACNH_ALWAYS_INLINE float t40_arm_frsqrts_f32(float a, float b) {
    uint32_t ua = t40_f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = t40_f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(t40_fneg_s(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(t40_fneg_s(a), b * 0.5f, 1.5f);
    return fmaf(t40_fneg_s(a), b, 3.0f) * 0.5f;
}

ACNH_ALWAYS_INLINE float t40_vfx_fmodf(Cpu *c, float a, float b, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t40_v_set_f32_zero_hi(c, 0u, a);
    t40_v_set_f32_zero_hi(c, 1u, b);
    t40_call(c, 0x0320ff10ull, ret_lr);
    return t40_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return fmodf(a, b);
#endif
}

ACNH_ALWAYS_INLINE float t40_vfx_powf(Cpu *c, float a, float b, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t40_v_set_f32_zero_hi(c, 0u, a);
    t40_v_set_f32_zero_hi(c, 1u, b);
    t40_call(c, 0x0320ec70ull, ret_lr);
    return t40_v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return powf(a, b);
#endif
}

// Pure-leaf VFX helpers inlined on Wii U / non-standalone (exact 0-ULP matches)
ACNH_ALWAYS_INLINE uint32_t t40_vfx_cfb70(Cpu *c, uint32_t em, uint32_t w1, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    uint8_t *m = c->mem;
    if (w1 != 1u) {
        if (w1 != 2u) return 0u;
        if (m_ld8(m, em + 9u) == 0u && m_ld8(m, em + 10u) == 0u) return 0u;
    }
    m_st16(m, em + 9u, 0u);
    uint32_t p0  = m_ldp32(m, m_ldp32(m, em + 0x4d0u));
    int32_t  den = (int32_t)m_ld32(m, p0);
    int32_t  nxt = (int32_t)m_ld32(m, em + 0x30u) + 1;
    uint32_t idx = (uint32_t)t40_smod32(nxt, den);
    m_st32(m, em + 0x30u, idx);
    m_st64(m, em + 0xc0u, (uint64_t)(em + idx * 0x58u + 0xc8u));
    return 1u;
#else
    c->x[0] = (uint64_t)em;
    c->x[1] = (uint64_t)w1;
    t40_call(c, 0x028cfb70ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_vfx_cfbe0(Cpu *c, uint32_t em, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t res = m_ldp32(m, em + 0x240u);
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t p = m_ldp32(m, res + 0x350u + (k << 3));
        if (p != 0u && (m_ld8(m, p + 0x50u) != 0xffu || m_ld8(m, p + 0x13u) != 0xffu)) {
            return 1u;
        }
    }
    return 0u;
#else
    c->x[0] = (uint64_t)em;
    t40_call(c, 0x028cfbe0ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_vfx_cfc70(Cpu *c, uint32_t em, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t res = m_ldp32(m, em + 0x240u);
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t p = m_ldp32(m, res + 0x350u + (k << 3));
        if (p != 0u && (m_ld8(m, p + 0x51u) != 0xffu || m_ld8(m, p + 0x14u) != 0xffu)) {
            return 1u;
        }
    }
    return 0u;
#else
    c->x[0] = (uint64_t)em;
    t40_call(c, 0x028cfc70ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_vfx_cfd10(Cpu *c, uint32_t em, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t es = m_ldp32(m, em + 0x78u);
    if (m_ld8(m, es + 0x1eu) == 0u) return 0u;
    int32_t w9 = (int32_t)m_ld32(m, es + 0x270u);
    if (w9 >= 0) {
        float s1  = (float)(int32_t)m_ld32(m, es + 0x278u);
        float s2  = m_ldf32(m, em + 0x64u);
        float s3  = (float)w9;
        float lim = (s2 + s1) + s3;
        if (m_ldf32(m, em + 0x44u) < lim) return 0u;
    }
    uint32_t a0 = m_ldp32(m, em + 0xa0u);
    if (m_ld8(m, a0 + 0x792u) != 0u) return 1u;
    return ((int32_t)m_ld32(m, em + 0x2cu) <= 0) ? 1u : 0u;
#else
    c->x[0] = (uint64_t)em;
    t40_call(c, 0x028cfd10ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint32_t t40_vfx_cff30(Cpu *c, uint32_t em, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint32_t x8 = m_ldp32(m, em + 0xa0u);
    uint32_t b  = m_ld8(m, x8 + 0x880u);
    if (b <= 0xdu && (((1u << b) & 0x2064u) != 0u) && m_ld32(m, x8 + 0x8bcu) == 0u) {
        return 1u;
    }
    return 0u;
#else
    c->x[0] = (uint64_t)em;
    t40_call(c, 0x028cff30ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE void t40_vfx_destroy_emitter(Cpu *c, uint32_t es, uint32_t em,
                                                uint64_t lr0, uint64_t lr1, uint64_t lr2,
                                                uint64_t lr3, uint64_t lr4, uint64_t lr5) {
    uint8_t *m = c->mem;
    c->x[0] = (uint64_t)es;
    c->x[1] = (uint64_t)em;
    t40_call(c, 0x028d3e90ull, lr0);

    uint32_t lock0 = m_ldp32(m, m_ldp32(m, es + 0x280u) + 0x128u);
    uint64_t lfn0  = m_ld64(m, m_ldp32(m, lock0));
    c->x[0] = (uint64_t)lock0;
    t40_call(c, lfn0, lr1);

    c->x[0] = (uint64_t)em;
    c->x[1] = m_ld64(m, es + 0x10u);
    c->x[2] = 1ull;
    t40_call(c, 0x028cf9d0ull, lr2);

    c->x[0] = (uint64_t)em;
    t40_call(c, 0x028cf3c0ull, lr3);

    uint32_t pool = m_ldp32(m, m_ldp32(m, es + 0x280u) + 0x110u);
    uint64_t pfn  = m_ld64(m, m_ldp32(m, pool) + 0x18u);
    c->x[0] = (uint64_t)pool;
    c->x[1] = (uint64_t)em;
    t40_call(c, pfn, lr4);

    uint32_t lock1 = m_ldp32(m, m_ldp32(m, es + 0x280u) + 0x128u);
    uint64_t ufn1  = m_ld64(m, m_ldp32(m, lock1) + 8u);
    c->x[0] = (uint64_t)lock1;
    t40_call(c, ufn1, lr5);
}

// Wave Q16 B#8: Inlined pure-leaf 0x028d43d0 (nn::vfx::EmitterSet::AddCalcStats) +
// 0x028cfee0/ecd20/e9780/d0a30/d0810: eliminates up to 11 lifted ARM64 dispatches/emitter/frame!
ACNH_ALWAYS_INLINE void t40_vfx_add_calc_stats(Cpu *c, uint32_t st, uint32_t em, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    uint8_t *m    = c->mem;
    uint8_t  mode = m_ld8(m, m_ldp32(m, em + 0xa0u) + 0x792u);
    if (mode == 0u) {
        m_st32(m, st + 0x10u, m_ld32(m, st + 0x10u) + m_ld32(m, em + 0x2cu));
        m_st32(m, st + 0x1cu, m_ld32(m, st + 0x1cu) + 1u);
    } else if (mode == 1u) {
        m_st32(m, st + 0x14u, m_ld32(m, st + 0x14u) + m_ld32(m, em + 0x28u));
        m_st32(m, st + 0x20u, m_ld32(m, st + 0x20u) + 1u);
    } else if (mode == 2u) {
        m_st32(m, st + 0x18u, m_ld32(m, st + 0x18u) + m_ld32(m, em + 0x28u));
        m_st32(m, st + 0x24u, m_ld32(m, st + 0x24u) + 1u);
    }
    m_st32(m, st + 0x04u, m_ld32(m, st + 0x04u) + 1u);

    uint32_t kind = m_ld32(m, m_ldp32(m, em + 0x240u) + 0x340u);
    if (kind == 1u) {
        m_st32(m, st + 0x30u, m_ld32(m, st + 0x30u) + 1u);
    } else if (kind == 2u) {
        uint32_t cnt = m_ld32(m, em + 0x2cu);
        uint32_t p   = m_ldp32(m, m_ldp32(m, em + 0x4a8u) + 0x40u);
        while (p != 0u) {
            p = m_ldp32(m, p + 0x68u);
            cnt++;
        }
        m_st32(m, st + 0x28u, m_ld32(m, st + 0x28u) + cnt);
    } else if (kind == 3u) {
        uint32_t cnt = m_ld32(m, em + 0x2cu);
        uint32_t p   = m_ldp32(m, m_ldp32(m, em + 0x4a8u) + 0x38u);
        while (p != 0u) {
            p = m_ldp32(m, p + 0x68u);
            cnt++;
        }
        m_st32(m, st + 0x2cu, m_ld32(m, st + 0x2cu) + cnt);
    }

    m_st32(m, st + 0x0cu, m_ld32(m, st + 0x0cu) + m_ld32(m, em + 0x0cu));
    m_st64(m, st + 0x38u, m_ld64(m, st + 0x38u) + m_ld64(m, em + 0x9b8u));

    uint64_t s40 = m_ld64(m, st + 0x40u) + m_ld64(m, em + 0x788u);
    if (kind == 2u || kind == 3u) {
        s40 += m_ld64(m, m_ldp32(m, em + 0x4a8u) + 0x18u);
    }
    if (m_ld64(m, em + 0x840u) != 0ull && m_ld64(m, em + 0x838u) != 0ull) {
        s40 += m_ld64(m, em + 0x848u);
    }
    if ((m_ld8(m, em + 0x880u + 0x3cu) & 1u) != 0u &&
        m_ld64(m, em + 0x880u + 8u) != 0ull && m_ld64(m, em + 0x880u) != 0ull) {
        s40 += m_ld64(m, em + 0x890u);
    }
    if ((m_ld8(m, em + 0x8c8u + 0x3cu) & 1u) != 0u &&
        m_ld64(m, em + 0x8c8u + 8u) != 0ull && m_ld64(m, em + 0x8c8u) != 0ull) {
        s40 += m_ld64(m, em + 0x8d8u);
    }
    if ((m_ld8(m, em + 0x910u + 0x3cu) & 1u) != 0u &&
        m_ld64(m, em + 0x910u + 8u) != 0ull && m_ld64(m, em + 0x910u) != 0ull) {
        s40 += m_ld64(m, em + 0x920u);
    }
    if ((m_ld8(m, em + 0x958u + 0x3cu) & 1u) != 0u &&
        m_ld64(m, em + 0x958u + 8u) != 0ull && m_ld64(m, em + 0x958u) != 0ull) {
        s40 += m_ld64(m, em + 0x968u);
    }
    s40 += m_ld64(m, em + 0x7b0u) + m_ld64(m, em + 0x7d0u) +
           m_ld64(m, em + 0x7f0u) + m_ld64(m, em + 0x810u) +
           m_ld64(m, em + 0x830u);
    m_st64(m, st + 0x40u, s40);
#else
    c->x[0] = (uint64_t)st;
    c->x[1] = (uint64_t)em;
    t40_call(c, 0x028d43d0ull, ret_lr);
#endif
}

// 83. 0x028d3860 (155 insns): nn::vfx::EmitterSet::CalculateEmitter
ACNH_HOT void hle_game_028d3860(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t x20  = (uint32_t)c->x[1];
    uint32_t w22  = (uint32_t)c->x[2];
    uint32_t w23  = (uint32_t)c->x[3];
    uint64_t x4   = c->x[4];
    uint32_t x21  = (uint32_t)c->x[5];

    float    s0   = m_ldf32(m, x19 + 0x54u);
    uint32_t w21_alive;

    if (!(s0 > 0.0f)) {
        // Nintendo's L_28d3938 zero-speed path: keeps GPU ring buffer valid & pushes draw list!
        uint32_t swapped = t40_vfx_cfb70(c, x20, w22, 0x028d3944ull);
        if ((swapped & 1u) != 0u) {
            c->x[0] = m_ld64(m, x20 + 0x98u);
            c->x[1] = (uint64_t)x20;
            t40_call_hle(c, hle_game_028d7a50, 0x028d7a50ull, 0x028d3954ull);

#ifndef GAME_HOT_HLE_STANDALONE
            if (m_ld8(m, m_ldp32(m, x20 + 0xa0u) + 0x792u) == 0u)
#endif
            {
                c->x[0] = m_ld64(m, x20 + 0x98u);
                c->x[1] = (uint64_t)x20;
                t40_call(c, 0x028d7950ull, 0x028d3960ull);
            }

            float spd = m_ldf32(m, x19 + 0x54u);
            c->x[0] = m_ld64(m, x20 + 0x98u);
            c->x[1] = (uint64_t)x20;
            t40_v_set_f32_zero_hi(c, 0u, spd);
            t40_v_set_f32_zero_hi(c, 1u, spd);
            t40_call_hle(c, hle_game_028d92f0, 0x028d92f0ull, 0x028d3974ull);
        }
        t40_vfx_add_calc_stats(c, x19 + 0x188u, x20, 0x028d3980ull);
        w21_alive = 1u;
    } else {
        uint8_t w24 = m_ld8(m, m_ldp32(m, x19 + 0x280u) + 0x13u);
        if (x4 != 0ull) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_cb    = (uint32_t)(saved_sp - 0x10ull);
            c->sp = (uint64_t)sp_cb;
            m_st64(m, sp_cb + 8u, (uint64_t)x20);
            c->x[0] = (uint64_t)(sp_cb + 8u);
            t40_call(c, x4, 0x028d38b0ull);
            c->sp = saved_sp;
            uint32_t cb_ret = (uint32_t)c->x[0];
            if (cb_ret == 1u) {
                return;
            }
            if (cb_ret == 2u && m_ld8(m, x20 + 0x68cu) == 0u) {
                m_st8(m, x20 + 0x68cu, 1u);
            }
        }

        if (m_ld32(m, x20 + 0x3cu) != 0u) {
            m_st32(m, x20 + 0x48u, m_ld32(m, x19 + 0x54u));
            uint32_t swapped = t40_vfx_cfb70(c, x20, w22, 0x028d38ecull);
            if ((swapped & 1u) != 0u) {
                c->x[0] = m_ld64(m, x20 + 0x98u);
                c->x[1] = (uint64_t)x20;
                t40_call_hle(c, hle_game_028d7a50, 0x028d7a50ull, 0x028d38fcull);

#ifndef GAME_HOT_HLE_STANDALONE
                if (m_ld8(m, m_ldp32(m, x20 + 0xa0u) + 0x792u) == 0u)
#endif
                {
                    c->x[0] = m_ld64(m, x20 + 0x98u);
                    c->x[1] = (uint64_t)x20;
                    t40_call(c, 0x028d7950ull, 0x028d3908ull);
                }

                float spd = m_ldf32(m, x19 + 0x54u);
                c->x[0] = m_ld64(m, x20 + 0x98u);
                c->x[1] = (uint64_t)x20;
                t40_v_set_f32_zero_hi(c, 0u, spd);
                t40_v_set_f32_zero_hi(c, 1u, spd);
                t40_call_hle(c, hle_game_028d92f0, 0x028d92f0ull, 0x028d391cull);
            }
            t40_vfx_add_calc_stats(c, x19 + 0x188u, x20, 0x028d3928ull);
            m_st32(m, x19 + 0x190u, m_ld32(m, x19 + 0x190u) + 1u);
            w21_alive = 1u;
        } else {
            uint32_t b19 = (m_ld8(m, x19 + 0x19u) != 0u) ? 1u : 0u;
            uint32_t b1e = (m_ld8(m, x19 + 0x1eu) == 0u) ? 1u : 0u;
            float    spd = m_ldf32(m, x19 + 0x54u);
            c->x[0] = m_ld64(m, x20 + 0x98u);
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)w22;
            c->x[3] = (uint64_t)b19;
            c->x[4] = (uint64_t)b1e;
            c->x[5] = (uint64_t)(w23 & 1u);
            t40_v_set_f32_zero_hi(c, 0u, spd);
            t40_call_hle(c, hle_game_028d7d70, 0x028d7d70ull, 0x028d39b8ull);

            if ((c->x[0] & 1ull) == 0ull) {
                w21_alive = 0u;
            } else {
                if (w24 != 0u &&
                    m_ld8(m, m_ldp32(m, x20 + 0xa0u) + 0x792u) == 2u &&
                    ((int32_t)m_ld32(m, x20 + 0x28u) > 0 ||
                     m_ld64(m, m_ldp32(m, x20 + 0x240u) + 0x348u) != 0ull)) {
                    uint32_t mtx = x21 + 8u;
                    c->x[0] = (uint64_t)mtx;
                    t40_call(c, 0x0320e990ull, 0x028d39f4ull);

                    uint64_t head = m_ld64(m, x21 + 0x28u);
                    if (head == 0ull) {
                        m_st64(m, x21 + 0x28u, (uint64_t)x20);
                        m_st64(m, x21 + 0x30u, (uint64_t)x20);
                        m_st64(m, x20 + 0x90u, 0ull);
                    } else {
                        uint64_t cur = head;
                        int      found = 0;
                        while (cur != 0ull) {
                            if (cur == (uint64_t)x20) {
                                found = 1;
                                break;
                            }
                            cur = m_ld64(m, (uint32_t)cur + 0x90u);
                        }
                        if (!found) {
                            uint32_t tail = m_ldp32(m, x21 + 0x30u);
                            m_st64(m, tail + 0x90u, (uint64_t)x20);
                            m_st64(m, x21 + 0x30u,  (uint64_t)x20);
                            m_st64(m, x20 + 0x90u,  0ull);
                        }
                    }

                    c->x[0] = (uint64_t)mtx;
                    t40_call(c, 0x0320e9d0ull, 0x028d3a38ull);
                }

                t40_vfx_add_calc_stats(c, x19 + 0x188u, x20, 0x028d3a44ull);
                w21_alive = 1u;
            }
        }
        m_st32(m, x19 + 0x290u, m_ld32(m, x19 + 0x290u) + 1u);
    }

    uint32_t bit0 = 1u << (m_ld32(m, x20 + 0x490u) & 31u);
    m_st32(m, x19 + 0x240u, m_ld32(m, x19 + 0x240u) | bit0);

    if ((t40_vfx_cfbe0(c, x20, 0x028d3a74ull) & 1u) != 0u) {
        uint32_t bit1 = 1u << (m_ld32(m, x20 + 0x490u) & 31u);
        m_st32(m, x19 + 0x44u, m_ld32(m, x19 + 0x44u) | bit1);
    }
    if ((t40_vfx_cfc70(c, x20, 0x028d3a94ull) & 1u) != 0u) {
        uint32_t bit2 = 1u << (m_ld32(m, x20 + 0x490u) & 31u);
        m_st32(m, x19 + 0x48u, m_ld32(m, x19 + 0x48u) | bit2);
    }
    c->x[0] = (uint64_t)(w21_alive ^ 1u);
}

// 84. 0x028d34a0 (237 insns): nn::vfx::EmitterSet::Calculate
ACNH_HOT void hle_game_028d34a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w23 = (uint32_t)c->x[1];
    uint32_t w22 = (uint32_t)c->x[2];
    uint64_t x21 = c->x[3];
    uint64_t x20 = c->x[4];
    float    s8  = t40_v_get_f32(c, 0u);

    if (m_ld64(m, x19 + 0x170u) != 0ull) {
        int32_t cnt = (int32_t)m_ld32(m, x19 + 0x178u);
        if (cnt >= 1) {
            cnt -= 1;
            m_st32(m, x19 + 0x178u, (uint32_t)cnt);
            if (cnt == 0) {
                c->x[0] = (uint64_t)x19;
                t40_call(c, 0x028d3230ull, 0x028d3500ull);
                m_st64(m, x19 + 0x170u, 0ull);
                m_st32(m, x19 + 0x178u, 0u);
            }
        }
    }

    if (m_ld8(m, x19 + 0x1au) == 0u) return;

    float    s0_age = m_ldf32(m, x19 + 0x58u) + s8;
    uint32_t cur_em = m_ldp32(m, x19 + 0x160u);

    // Exact zeroing pattern (0x028d351c..0x028d353c; note [x19+0x1bc..0x1bf] untouched)
    m_st32(m, x19 + 0x1b8u, 0u);
    m_st64(m, x19 + 0x1a8u, 0ull);
    m_st64(m, x19 + 0x1b0u, 0ull);
    m_st64(m, x19 + 0x198u, 0ull);
    m_st64(m, x19 + 0x1a0u, 0ull);
    m_st32(m, x19 + 0x240u, 0u);
    m_st64(m, x19 + 0x188u, 0ull);
    m_st64(m, x19 + 0x190u, 0ull);
    m_st64(m, x19 + 0x44u,  0ull);
    m_stf32(m, x19 + 0x54u, s8);
    m_stf32(m, x19 + 0x58u, s0_age);
    m_st64(m, x19 + 0x1c0u, 0ull);
    m_st64(m, x19 + 0x1c8u, 0ull);

    if (cur_em != 0u) {
        uint32_t w28 = 0u;
        do {
            uint32_t em      = cur_em;
            uint32_t next_em = m_ldp32(m, em + 0x80u);

            if (m_ld8(m, x19 + 0x1eu) != 0u &&
                m_ld32(m, em + 0x28u) == 0u &&
                m_ld32(m, x19 + 0x26cu) == 0u &&
                m_ldf32(m, em + 0x44u) > 0.0f) {
                m_stf32(m, em + 0x44u, m_ldf32(m, em + 0x44u) + s8);
                m_st32(m, x19 + 0x18cu, m_ld32(m, x19 + 0x18cu) + 1u);
                int check_dead = 1;
                if (m_ld8(m, x19 + 0x1eu) != 0u &&
                    (int32_t)m_ld32(m, x19 + 0x270u) < 0) {
                    check_dead = 0;
                }
                if (check_dead && (t40_vfx_cfd10(c, em, 0x028d35a8ull) & 1u) != 0u) {
                    t40_vfx_destroy_emitter(c, x19, em,
                                            0x028d35b8ull, 0x028d35ccull, 0x028d35dcull,
                                            0x028d35e4ull, 0x028d35fcull, 0x028d3610ull);
                }
            } else {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)em;
                c->x[2] = (uint64_t)w23;
                c->x[3] = (uint64_t)(w22 & 1u);
                c->x[4] = x21;
                c->x[5] = x20;
                t40_call_hle(c, hle_game_028d3860, 0x028d3860ull, 0x028d3630ull);
                uint32_t w25 = (uint32_t)c->x[0];
                m_st8(m, em + 5u, (uint8_t)w25);
                m_st8(m, em + 4u, 0u);

                int32_t n_ch = (int32_t)m_ld32(m, m_ldp32(m, em + 0x240u) + 0x88u);
                if (n_ch >= 1) {
                    int64_t x27 = 0;
                    do {
                        uint32_t ch = m_ldp32(m, em + (uint32_t)(x27 << 3) + 0x4d8u);
                        while (ch != 0u) {
                            uint32_t next_ch = m_ldp32(m, ch + 0x80u);
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = (uint64_t)ch;
                            c->x[2] = (uint64_t)w23;
                            c->x[3] = (uint64_t)(w22 & 1u);
                            c->x[4] = x21;
                            c->x[5] = x20;
                            t40_call_hle(c, hle_game_028d3860, 0x028d3860ull, 0x028d3684ull);
                            uint32_t ch_dead = (uint32_t)c->x[0];
                            m_st8(m, ch + 5u, (uint8_t)w25);
                            if (ch_dead == 1u) {
                                t40_vfx_destroy_emitter(c, x19, ch,
                                                        0x028d369cull, 0x028d36b0ull, 0x028d36c0ull,
                                                        0x028d36c8ull, 0x028d36e0ull, 0x028d36f4ull);
                            } else {
                                m_st8(m, em + 4u, 1u);
                            }
                            if (m_ld8(m, ch + 0x68cu) != 0u) w28 |= 1u;
                            ch = next_ch;
                        }
                        n_ch = (int32_t)m_ld32(m, m_ldp32(m, em + 0x240u) + 0x88u);
                        x27++;
                    } while (x27 < (int64_t)n_ch);
                }

                if (w25 == 1u && m_ld8(m, em + 4u) == 0u) {
                    t40_vfx_destroy_emitter(c, x19, em,
                                            0x028d3750ull, 0x028d3764ull, 0x028d3774ull,
                                            0x028d377cull, 0x028d3794ull, 0x028d37a8ull);
                }
            }

            if (m_ld8(m, em + 0x68cu) != 0u) w28 |= 1u;
            cur_em = next_em;
        } while (cur_em != 0u);

        if ((w28 & 1u) != 0u) {
            m_st8(m, x19 + 0x274u, 1u);
        }
    }

    if (m_ld8(m, x19 + 0x1eu) != 0u && s8 > 0.0f && (int32_t)m_ld32(m, x19 + 0x26cu) >= 1) {
        int32_t n268 = (int32_t)m_ld32(m, x19 + 0x268u);
        if (n268 >= 1) {
            int64_t  k   = 0;
            uint32_t off = 0x50u;
            do {
                m_st64(m, m_ldp32(m, x19 + 0x260u) + off, 0ull);
                n268 = (int32_t)m_ld32(m, x19 + 0x268u);
                k++;
                off += 0x60u;
            } while (k < (int64_t)n268);
        }
        m_st32(m, x19 + 0x26cu, 0u);
    }
}

// 85. 0x028d75e0 (218 insns): nn::vfx::EmitterCalc::EmitParticle (exported for t5/t7)
ACNH_HOT void hle_game_028d75e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x24 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t x23 = (uint32_t)c->x[3];
    uint32_t x21 = (uint32_t)c->x[4];
    uint32_t x20 = (uint32_t)c->x[5];
    float    s8  = t40_v_get_f32(c, 0u);

    uint32_t x8  = m_ldp32(m, x20 + 0xa0u);
    uint32_t x25 = m_ldp32(m, x20 + 0x78u);

    if (m_ld8(m, x8 + 0x83au) != 0u) {
        // Distance-based emission
        if (m_ld8(m, x25 + 0x275u) == 0u) return;

        float dv[4];
        t40_ld_f4(m, x20 + 0x460u, dv);
        float len2 = ((dv[2] * dv[2]) + (dv[0] * dv[0])) + ((dv[3] * dv[3]) + (dv[1] * dv[1]));
        float s1   = sqrtf(len2);
        float s2   = m_ldf32(m, x8 + 0x878u) * s8;
        float s9   = m_ldf32(m, x8 + 0x870u) * s8;
        float s0   = m_ldf32(m, x19);

        if (s1 < s2) s1 = 0.0f;
        if (!(s1 < s9)) {
            float s2_max = m_ldf32(m, x8 + 0x874u) * s8;
            s9 = (s2_max < s1) ? s2_max : s1;
        }

        s8 = s0 + s9;
        float step_dist = m_ldf32(m, x8 + 0x86cu);
        if (step_dist == 0.0f) {
            m_stf32(m, x19, s8);
            return;
        }
        int32_t w24 = t40_fcvtzs_f32(s8 / step_dist);
        if (w24 < 1) {
            m_stf32(m, x19, s8);
            return;
        }

        float q1[4], q2[4], q3[4];
        t40_ld_f4(m, x20 + 0x450u, q1);
        t40_ld_f4(m, x20 + 0x440u, q2);
        for (int k = 0; k < 4; k++) q3[k] = q1[k] - q2[k];

        if (s9 != 0.0f) {
            int32_t rem = w24;
            for (;;) {
                s8 = s8 - step_dist;
                float t = s8 / s9;
                float interp[4];
                for (int k = 0; k < 4; k++) interp[k] = fmaf(q3[k], t, q2[k]);
                t40_st_f4(m, x20 + 0x440u, interp);
                t40_st_f4(m, x20 + 0x400u, interp);

                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)x21;
                c->x[2] = (uint64_t)x20;
                c->x[3] = 1ull;
                c->x[4] = 0ull;
                t40_call(c, 0x028db460ull, 0x028d7714ull);

                t40_st_f4(m, x20 + 0x440u, q2);
                t40_st_f4(m, x20 + 0x400u, q2);
                rem--;
                if (rem == 0) break;
                step_dist = m_ldf32(m, m_ldp32(m, x20 + 0xa0u) + 0x86cu);
            }
        } else {
            float q2_fma[4];
            for (int k = 0; k < 4; k++) q2_fma[k] = fmaf(0.0f, q3[k], q2[k]);

            s8 = s8 - step_dist;
            t40_st_f4(m, x20 + 0x440u, q2_fma);
            t40_st_f4(m, x20 + 0x400u, q2_fma);
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x21;
            c->x[2] = (uint64_t)x20;
            c->x[3] = 1ull;
            c->x[4] = 0ull;
            t40_call(c, 0x028db460ull, 0x028d78b8ull);
            t40_st_f4(m, x20 + 0x440u, q2);
            t40_st_f4(m, x20 + 0x400u, q2);

            int32_t rem = w24 - 1;
            while (rem != 0) {
                step_dist = m_ldf32(m, m_ldp32(m, x20 + 0xa0u) + 0x86cu);
                s8 = s8 - step_dist;
                t40_st_f4(m, x20 + 0x440u, q2_fma);
                t40_st_f4(m, x20 + 0x400u, q2_fma);
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)x21;
                c->x[2] = (uint64_t)x20;
                c->x[3] = 1ull;
                c->x[4] = 0ull;
                t40_call(c, 0x028db460ull, 0x028d78fcull);
                t40_st_f4(m, x20 + 0x440u, q2);
                t40_st_f4(m, x20 + 0x400u, q2);
                rem--;
            }
        }

        m_st32(m, x20 + 0x64u, m_ld32(m, x20 + 0x44u));
        m_stf32(m, x19, s8);
        return;
    }

    // Time-based emission
    uint32_t w26 = m_ld32(m, x23);
    float    s11 = t40_u32_to_f32(w26);
    float    s10 = m_ldf32(m, x24);
    float    s12 = m_ldf32(m, x19);
    float    s9;

    if (s10 >= s11) {
        s9 = t40_vfx_fmodf(c, s10, s11, 0x028d7760ull);
        uint32_t cff1 = t40_vfx_cff30(c, x20, 0x028d776cull);
        uint32_t a0   = m_ldp32(m, x20 + 0xa0u);
        float    s13  = ((cff1 & 1u) != 0u) ? m_ldf32(m, a0 + 0x848u) : m_ldf32(m, x20 + 0x6ccu);
        float    s14  = m_ldf32(m, x20 + 0x5cu);
        float    s15  = m_ldf32(m, x25 + 0x5cu);
        int32_t  r84c = (int32_t)m_ld32(m, a0 + 0x84cu);
        uint32_t cff2 = t40_vfx_cff30(c, x20, 0x028d779cull);

        int32_t w8_cnt = t40_fcvtzs_f32(s10 / s11);
        float   s1_sum = 0.0f;
        if (w8_cnt >= 1) {
            float       s3 = ((cff2 & 1u) != 0u) ? 0.0f : (float)r84c;
            float       s2 = (s13 * s14) * s15;
            const float s4 = t40_u32_to_f32(0xaf800000u); // -2^-32 ([0x039d5f94])
            const float s5 = 100.0f;                      // ([0x039d6408])
            uint32_t    w10 = m_ld32(m, x20 + 0xacu);
            for (int32_t i = 0; i < w8_cnt; i++) {
                float s6 = (float)w10;
                w10 = w10 * 0x41c64e6du + 0x3039u;
                s6 = s6 * s4;
                float s7 = s3 * s6;
                s6 = (s7 + s5) / s5;
                s6 = s2 * s6;
                s1_sum = s1_sum + s6;
            }
            m_st32(m, x20 + 0xacu, w10);
        }

        float s0_add = ((s1_sum > 1.0f) || (m_ldf32(m, x20 + 0x44u) > 0.0f)) ? s1_sum : 1.0f;
        s12 = s12 + s0_add;
        int32_t w25_n = t40_fcvtms_f32(s12);
        if (w25_n >= 1) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x21;
            c->x[2] = (uint64_t)x20;
            c->x[3] = (uint64_t)(uint32_t)w25_n;
            c->x[4] = 0ull;
            t40_call(c, 0x028db460ull, 0x028d7854ull);

            uint64_t saved_sp = c->sp;
            uint32_t sp_tmp   = (uint32_t)(saved_sp - 0x10ull);
            c->sp = (uint64_t)sp_tmp;
            m_st32(m, sp_tmp + 0xcu, w26);
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(sp_tmp + 0xcu);
            t40_call(c, 0x028cfaf0ull, 0x028d7860ull);
            w26 = m_ld32(m, sp_tmp + 0xcu);
            c->sp = saved_sp;

            m_st32(m, x20 + 0x64u, m_ld32(m, x20 + 0x44u));
            s12 = s12 - (float)w25_n;
        }
    } else {
        s9 = s10;
    }

    m_stf32(m, x24, s9 + s8);
    m_st32(m,  x23, w26);
    m_stf32(m, x19, s12);
}

// 86. 0x028dfc50 (383 insns): nn::vfx::EmitterCalc::CalculateParticleField (exported for t5)
ACNH_HOT void hle_game_028dfc50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x23 = (uint32_t)c->x[1];
    uint32_t x24 = (uint32_t)c->x[2];
    uint32_t x21 = (uint32_t)c->x[3];
    uint32_t x22 = (uint32_t)c->x[4];
    uint32_t x20 = (uint32_t)c->x[5];
    int32_t  w19 = (int32_t)(uint32_t)c->x[6];
    uint32_t x7  = (uint32_t)c->x[7];
    float    s8  = t40_v_get_f32(c, 0u);

    uint32_t x27_b0 = m_ldp32(m, x20 + 0xb0u);
    uint32_t x25    = m_ldp32(m, (uint32_t)c->sp);
    float    dt     = m_ldf32(m, x20 + 0x48u);
    uint32_t p1e8   = m_ldp32(m, x20 + 0x1e8u) + (uint32_t)((int64_t)w19 << 4);
    float    scale  = dt * m_ldf32(m, p1e8 + 0xcu);

    {
#ifdef __WIIU__
        T40PsVec4 v_in, p_in, p_out;
        t40_ps_stage_in4(m, x25, &v_in);
        t40_ps_stage_in4(m, x7,  &p_in);
        t40_ps_add_muls(&p_out, &p_in, &v_in, scale);
        t40_ps_stage_out4(m, x23, &p_out);
#else
        float v_in[4], p_in[4], p_out[4];
        t40_ld_f4(m, x25, v_in);
        t40_ld_f4(m, x7,  p_in);
        for (int k = 0; k < 4; k++) {
            p_out[k] = p_in[k] + (v_in[k] * scale);
        }
        t40_st_f4(m, x23, p_out);
#endif
    }

    float drag = m_ldf32(m, m_ldp32(m, m_ldp32(m, x20 + 0x240u) + 0x18u) + 0x70u);
    if (drag == 1.0f) {
        uint64_t hi = m_ld64(m, x25 + 8u);
        uint64_t lo = m_ld64(m, x25);
        m_st64(m, x24 + 8u, hi);
        m_st64(m, x24,      lo);
    } else {
        float p;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q16 B#8: Avoid ~120-cycle PPC32 libm powf() per particle on integer dt {0,1,2,3,4}
        if (drag >= 0.0f && isfinite(drag)) {
            if (dt == 1.0f) {
                p = drag;
            } else if (dt == 2.0f) {
                p = drag * drag;
            } else if (dt == 3.0f) {
                p = (drag * drag) * drag;
            } else if (dt == 4.0f) {
                float d2 = drag * drag;
                p = d2 * d2;
            } else if (dt == 0.0f) {
                p = 1.0f;
            } else {
                p = t40_vfx_powf(c, drag, dt, 0x028dfce0ull);
            }
        } else {
            p = t40_vfx_powf(c, drag, dt, 0x028dfce0ull);
        }
#else
        p = t40_vfx_powf(c, drag, dt, 0x028dfce0ull);
#endif
#ifdef __WIIU__
        T40PsVec4 v_in, v_out;
        t40_ps_stage_in4(m, x25, &v_in);
        t40_ps_muls(&v_out, &v_in, p);
        t40_ps_stage_out4(m, x24, &v_out);
#else
        float v_in[4], v_out[4];
        t40_ld_f4(m, x25, v_in);
        for (int k = 0; k < 4; k++) v_out[k] = v_in[k] * p;
        t40_st_f4(m, x24, v_out);
#endif
    }

    float grav_scale = m_ldf32(m, x20 + 0x72cu);
    if (grav_scale > 0.0f) {
        uint32_t cfg = m_ldp32(m, x20 + 0xa0u);
        float    gx  = grav_scale * m_ldf32(m, cfg + 0x860u);
        float    gy  = grav_scale * m_ldf32(m, cfg + 0x864u);
        float    gz  = grav_scale * m_ldf32(m, cfg + 0x868u);
        float    out_v[4];

        if (m_ld8(m, cfg + 0x839u) == 0u) {
            out_v[0] = (dt * gx) + m_ldf32(m, x24 + 0u);
            out_v[1] = (dt * gy) + m_ldf32(m, x24 + 4u);
            out_v[2] = (dt * gz) + m_ldf32(m, x24 + 8u);
            out_v[3] = 0.0f;
        } else {
            float col0[4], col1[4], col2[4];
            if (m_ld8(m, cfg + 0x793u) == 1u) {
                uint32_t off16 = (uint32_t)((int64_t)w19 << 4);
                uint32_t p0    = m_ldp32(m, x20 + 0x210u) + off16;
                uint32_t p1    = m_ldp32(m, x20 + 0x218u) + off16;
                uint32_t p2    = m_ldp32(m, x20 + 0x220u) + off16;

                float v4[3] = { m_ldf32(m, p0 + 0u), m_ldf32(m, p1 + 0u), m_ldf32(m, p2 + 0u) };
                float v3[3] = { m_ldf32(m, p0 + 4u), m_ldf32(m, p1 + 4u), m_ldf32(m, p2 + 4u) };
                float v2[3] = { m_ldf32(m, p0 + 8u), m_ldf32(m, p1 + 8u), m_ldf32(m, p2 + 8u) };

                // Exact NEON ext #8 + fadd.2s + faddp.2s + fsqrt reduction order
                float l0 = sqrtf(((v4[2] * v4[2]) + (v4[0] * v4[0])) + (0.0f + (v4[1] * v4[1])));
                float l1 = sqrtf(((v3[2] * v3[2]) + (v3[0] * v3[0])) + (0.0f + (v3[1] * v3[1])));
                float l2 = sqrtf(((v2[2] * v2[2]) + (v2[0] * v2[0])) + (0.0f + (v2[1] * v2[1])));

                float n0[3] = { 0.0f, 0.0f, 0.0f };
                float n1[3] = { 0.0f, 0.0f, 0.0f };
                float n2[3] = { 0.0f, 0.0f, 0.0f };
                if (l0 > 0.0f) { float inv = 1.0f / l0; n0[0] = v4[0] * inv; n0[1] = v4[1] * inv; n0[2] = v4[2] * inv; }
                if (l1 > 0.0f) { float inv = 1.0f / l1; n1[0] = v3[0] * inv; n1[1] = v3[1] * inv; n1[2] = v3[2] * inv; }
                if (l2 > 0.0f) { float inv = 1.0f / l2; n2[0] = v2[0] * inv; n2[1] = v2[1] * inv; n2[2] = v2[2] * inv; }

                // Exact 3x3 transpose matching zip1/zip2 chain (0x028dfe3c..0x028dfea8)
                col0[0] = n0[0]; col0[1] = n1[0]; col0[2] = n2[0]; col0[3] = 0.0f;
                col1[0] = n0[1]; col1[1] = n1[1]; col1[2] = n2[1]; col1[3] = 0.0f;
                col2[0] = n0[2]; col2[1] = n1[2]; col2[2] = n2[2]; col2[3] = 0.0f;
            } else {
                float r0[4], r1[4], r2[4];
                t40_ld_f4(m, x20 + 0x410u, r0);
                t40_ld_f4(m, x20 + 0x420u, r1);
                t40_ld_f4(m, x20 + 0x430u, r2);
                col0[0] = r0[0]; col0[1] = r1[0]; col0[2] = r2[0]; col0[3] = 0.0f;
                col1[0] = r0[1]; col1[1] = r1[1]; col1[2] = r2[1]; col1[3] = 0.0f;
                col2[0] = r0[2]; col2[1] = r1[2]; col2[2] = r2[2]; col2[3] = 0.0f;
            }

#ifdef __WIIU__
            T40PsVec4 col_v[3], vcur_v, g_v, out_ps;
            memcpy(col_v[0].f, col0, 16u);
            memcpy(col_v[1].f, col1, 16u);
            memcpy(col_v[2].f, col2, 16u);
            t40_ps_stage_in4(m, x24, &vcur_v);
            g_v.f[0] = gx; g_v.f[1] = gy; g_v.f[2] = gz; g_v.f[3] = dt;
            t40_ps_local_grav(&out_ps, &vcur_v, col_v, &g_v);
            out_ps.u[3] = 0u;
            memcpy(out_v, out_ps.f, 16u);
#else
            float vcur[4];
            t40_ld_f4(m, x24, vcur);
            for (int k = 0; k < 3; k++) {
                float g = fmaf(col2[k], gz, fmaf(col1[k], gy, col0[k] * gx));
                out_v[k] = vcur[k] + (g * dt);
            }
            out_v[3] = 0.0f;
#endif
        }
        t40_st_f4(m, x24, out_v);
    }

    uint32_t res = m_ldp32(m, x20 + 0x240u);
    if (m_ld8(m, res + 3u) == 0u) return;

    uint32_t x25_arr = x20 + 0x1d0u;

    if (m_ld64(m, res + 0x268u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x24;
        c->x[3] = (uint64_t)x22;
        c->x[4] = (uint64_t)x20;
        c->x[5] = (uint64_t)x25_arr;
        c->x[6] = (uint64_t)(uint32_t)w19;
        c->x[7] = (uint64_t)(x27_b0 + (uint32_t)((int64_t)w19 << 5));
        t40_call(c, 0x028deee0ull, 0x028dff30ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x248u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x25_arr;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028de440ull, 0x028dff54ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    uint32_t fld_rand = m_ldp32(m, res + 0x250u);
    if (fld_rand != 0u) {
        float amp0 = 0.0f, amp1 = 0.0f, amp2 = 0.0f;
        if (m_ld32(m, fld_rand + 0x10u) == 0u) {
            amp0 = m_ldf32(m, fld_rand + 0u);
            amp1 = m_ldf32(m, fld_rand + 4u);
            amp2 = m_ldf32(m, fld_rand + 8u);
        } else {
            uint32_t w3_cnt = m_ld32(m, fld_rand + 0x1cu);
            if (w3_cnt != 0u) {
                float t_arg;
                if (m_ld32(m, fld_rand + 0x14u) != 0u) {
                    float f18 = (float)m_ld32(m, fld_rand + 0x18u);
                    float f20 = (float)(int32_t)m_ld32(m, fld_rand + 0x20u);
                    float f_r = m_ldf32(m, m_ldp32(m, x20 + 0x1f0u) + (uint32_t)((int64_t)w19 << 4));
                    float num = ((f_r * f18) * f20) + s8;
                    float mod = t40_vfx_fmodf(c, num, f20, 0x028dffa4ull);
                    float f20_b = (float)(int32_t)m_ld32(m, fld_rand + 0x20u);
                    w3_cnt = m_ld32(m, fld_rand + 0x1cu);
                    t_arg = mod / f20_b;
                } else {
                    float life = m_ldf32(m, m_ldp32(m, x20 + 0xb0u) + (uint32_t)((int64_t)w19 << 5) + 0xcu);
                    t_arg = s8 / life;
                }
                uint64_t saved_sp = c->sp;
                uint32_t sp_loc   = (uint32_t)(saved_sp - 0x40ull);
                c->sp = (uint64_t)sp_loc;
                m_st8(m,  sp_loc + 0x3cu, 0u);
                m_st32(m, sp_loc + 0x18u, 0u);
                m_st64(m, sp_loc + 0x10u, 0ull);
                c->x[0] = (uint64_t)(sp_loc + 0x10u);
                c->x[1] = (uint64_t)(sp_loc + 0x3cu);
                c->x[2] = (uint64_t)(fld_rand + 0x28u);
                c->x[3] = (uint64_t)w3_cnt;
                c->x[4] = (uint64_t)m_ld32(m, fld_rand + 0x24u);
                t40_v_set_f32_zero_hi(c, 0u, t_arg);
                t40_call(c, 0x028ddc60ull, 0x028e0034ull);
                amp0 = m_ldf32(m, sp_loc + 0x10u);
                amp1 = m_ldf32(m, sp_loc + 0x14u);
                amp2 = m_ldf32(m, sp_loc + 0x18u);
                c->sp = saved_sp;
            }
        }

        uint32_t u8  = t40_fcvtzu_f32(s8);
        uint32_t u9  = m_ld32(m, fld_rand + 0xcu);
        uint32_t rem = (u9 != 0u) ? (u8 % u9) : u8;
        if (rem == 0u) {
            uint32_t tbl   = m_ldp32(m, m_ldp32(m, 0x04317910u));
            uint16_t idx16 = m_ld16(m, x20 + 0xa8u);
            m_st16(m, x20 + 0xa8u, (uint16_t)(idx16 + 1u));
            uint32_t rvec  = tbl + ((uint32_t)(idx16 & 0x1ffu) << 4);
            float    vcur[4];
            t40_ld_f4(m, x24, vcur);
            float    vnew[4] = {
                vcur[0] + (m_ldf32(m, rvec + 0u) * amp0),
                vcur[1] + (m_ldf32(m, rvec + 4u) * amp1),
                vcur[2] + (m_ldf32(m, rvec + 8u) * amp2),
                0.0f
            };
            t40_st_f4(m, x24, vnew);
        }
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x258u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x24;
        c->x[3] = (uint64_t)x20;
        c->x[5] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028de580ull, 0x028e00e4ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x260u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x25_arr;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028de9d0ull, 0x028e0108ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x270u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x25_arr;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028df250ull, 0x028e012cull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x280u) != 0ull) {
        c->x[0] = (uint64_t)x23;
        c->x[1] = (uint64_t)x24;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x25_arr;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028d21c0ull, 0x028e0150ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x278u) != 0ull) {
        t40_v_set_f32_zero_hi(c, 0u, s8);
        c->x[1] = (uint64_t)x23;
        c->x[2] = (uint64_t)x20;
        c->x[3] = (uint64_t)x25_arr;
        c->x[4] = (uint64_t)(uint32_t)w19;
        t40_call(c, 0x028df680ull, 0x028e0174ull);
        res = m_ldp32(m, x20 + 0x240u);
    }

    uint64_t f288 = m_ld64(m, res + 0x288u);
    if (f288 != 0ull) {
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)x20;
        t40_call(c, 0x028cff20ull, 0x028e0188ull);
        uint32_t sys = (uint32_t)c->x[0];
#else
        uint32_t sys = m_ldp32(m, m_ldp32(m, x20 + 0x78u) + 0x28u);
#endif
        uint64_t cb15e0 = m_ld64(m, sys + 0x15e0u);
        if (cb15e0 != 0ull) {
            t40_v_set_f32_zero_hi(c, 0u, s8);
            c->x[0] = (uint64_t)x23;
            c->x[1] = (uint64_t)x24;
            c->x[2] = (uint64_t)x22;
            c->x[3] = (uint64_t)x21;
            c->x[4] = (uint64_t)x20;
            c->x[5] = (uint64_t)x25_arr;
            c->x[6] = f288;
            c->x[7] = (uint64_t)(uint32_t)w19;
            t40_call(c, cb15e0, 0x028e01b8ull);
        } else {
            t40_v_set_f32_zero_hi(c, 0u, s8);
            c->x[0] = (uint64_t)x23;
            c->x[4] = (uint64_t)x20;
            c->x[5] = (uint64_t)x25_arr;
            c->x[6] = f288;
            c->x[7] = (uint64_t)(uint32_t)w19;
            t40_call(c, 0x028df9b0ull, 0x028e023cull);
        }
        res = m_ldp32(m, x20 + 0x240u);
    }

    if (m_ld64(m, res + 0x290u) != 0ull) {
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = (uint64_t)x20;
        t40_call(c, 0x028cff20ull, 0x028e01ccull);
        uint32_t sys = (uint32_t)c->x[0];
#else
        uint32_t sys = m_ldp32(m, m_ldp32(m, x20 + 0x78u) + 0x28u);
#endif
        uint64_t cb15e8 = m_ld64(m, sys + 0x15e8u);
        if (cb15e8 != 0ull) {
            uint64_t f290 = m_ld64(m, m_ldp32(m, x20 + 0x240u) + 0x290u);
            c->x[0] = (uint64_t)x23;
            c->x[1] = (uint64_t)x24;
            c->x[2] = (uint64_t)x22;
            c->x[3] = (uint64_t)x21;
            c->x[4] = (uint64_t)x20;
            c->x[5] = (uint64_t)x25_arr;
            c->x[6] = f290;
            c->x[7] = (uint64_t)(uint32_t)w19;
            t40_call(c, cb15e8, 0x028e01fcull);
        }
    }
}

// 87. 0x028db9a0 (184 insns): nn::vfx::EmitShapeCircle::Emit
ACNH_HOT void hle_game_028db9a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[5];
    float    s0  = t40_v_get_f32(c, 0u);

    uint32_t x22 = m_ldp32(m, x2 + 0xa0u);
    float    s1  = m_ldf32(m, x22 + 0x888u);
    float    s2;
    if (m_ld8(m, x22 + 0x881u) != 0u) {
        float pi  = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float tmp = pi * s0;
        s2 = tmp + tmp;
    } else {
        s2 = m_ldf32(m, x22 + 0x890u);
    }

    uint32_t w11 = m_ld32(m, x2 + 0xacu);
    uint32_t w10 = w11 * 0x41c64e6du + 0x3039u;
    const float k_inv2_32 = t40_u32_to_f32(0x2f800000u); // 2^-32 ([0x039d63a0])

    float s3 = (float)w11 * k_inv2_32;
    float s4 = s1 * s3;
    float s1_half = s1 * 0.5f;
    s2 = s2 + s4;
    s1 = s2 - s1_half;
    s2 = (s1 >= 0.0f) ? 0.5f : -0.5f;
    m_st32(m, x2 + 0xacu, w10);

    float inv2pi  = m_ldf32(m, m_ldp32(m, 0x04317868u));
    float two_pi  = m_ldf32(m, m_ldp32(m, 0x04317870u));
    float half_pi = m_ldf32(m, m_ldp32(m, 0x04317878u));

    int32_t q_i = t40_fcvtzs_f32((inv2pi * s1) + s2);
    s1 = s1 - (two_pi * (float)q_i);

    float cos_sign;
    if (s1 > half_pi) {
        float pi_d = m_ldf32(m, m_ldp32(m, 0x04317890u));
        s1 = pi_d - s1;
        cos_sign = -1.0f;
    } else {
        float neg_half_pi = t40_fneg_s(half_pi);
        if (s1 < neg_half_pi) {
            float neg_pi_d = t40_fneg_s(m_ldf32(m, m_ldp32(m, 0x04317890u)));
            s1 = neg_pi_d - s1;
            cos_sign = -1.0f;
        } else {
            cos_sign = 1.0f;
        }
    }

    uint32_t sin_p = m_ldp32(m, 0x04317880u);
    uint32_t cos_p = m_ldp32(m, 0x04317888u);
    float    sq    = s1 * s1;
    uint32_t w8    = w10 * 0x41c64e6du + 0x3039u;
    m_st32(m, x2 + 0xacu, w8);

    float sc0 = m_ldf32(m, sin_p + 0x00u), sc1 = m_ldf32(m, sin_p + 0x04u);
    float sc2 = m_ldf32(m, sin_p + 0x08u), sc3 = m_ldf32(m, sin_p + 0x0cu);
    float sc4 = m_ldf32(m, sin_p + 0x10u);
    float ps  = sc1 - (sc0 * sq);
    ps = (sq * ps) - sc2;
    ps = sc3 + (sq * ps);
    ps = (sq * ps) - sc4;
    ps = (sq * ps) + 1.0f;
    float s8_sin = s1 * ps;

    float cc0 = m_ldf32(m, cos_p + 0x00u), cc1 = m_ldf32(m, cos_p + 0x04u);
    float cc2 = m_ldf32(m, cos_p + 0x08u), cc3 = m_ldf32(m, cos_p + 0x0cu);
    float cc4 = m_ldf32(m, cos_p + 0x10u);
    float pc  = cc1 - (sq * cc0);
    pc = (sq * pc) - cc2;
    pc = cc3 + (sq * pc);
    pc = (sq * pc) - cc4;
    pc = (sq * pc) + 1.0f;
    float s9_cos = cos_sign * pc;

    float r_u   = (float)w10 * k_inv2_32;
    float inner = 1.0f - m_ldf32(m, x22 + 0x898u);
    inner       = inner * inner;
    float rad2  = r_u + ((1.0f - r_u) * inner);
    float rad   = (rad2 <= 0.0f) ? 0.0f : t40_sqrtf_exact(c, rad2, 0x028dbb80ull);

    float sx = s8_sin * rad;
    float cz = s9_cos * rad;
    float rx = m_ldf32(m, x22 + 0x8a4u) * m_ldf32(m, x20 + 0x90u);
    float rz = m_ldf32(m, x22 + 0x8acu) * m_ldf32(m, x20 + 0x98u);

    float out_pos[4] = { sx * rx, 0.0f, cz * rz, 0.0f };
    t40_st_f4(m, x21, out_pos);

    float v1[4] = { rad * sx, 0.0f, rad * cz, 0.0f };
    if (rx > rz) {
        v1[2] = v1[2] * (rz / rx);
        v1[3] = 0.0f;
    } else {
        v1[0] = v1[0] * (rx / rz);
    }

    // Exact NEON ext #8 + fadd.2s + faddp.2s reduction
    float len2 = ((v1[2] * v1[2]) + (v1[0] * v1[0])) + 0.0f;
    float v0[4];
    if (len2 > 0.0f) {
        // Exact 2-step ARM64 frsqrte + frsqrts(r, len2 * r)
        float r = t40_arm_frsqrte_f32(len2);
        r = r * t40_arm_frsqrts_f32(r, len2 * r);
        r = r * t40_arm_frsqrts_f32(r, len2 * r);
        v0[0] = v1[0] * r;
        v0[1] = v1[1] * r;
        v0[2] = v1[2] * r;
        v0[3] = v1[3] * r;
    } else {
        v0[0] = 0.0f;
        v0[1] = 0.0f;
        v0[2] = 1.0f;
        v0[3] = 0.0f;
    }

    float spd_vel = m_ldf32(m, x20 + 0x6cu);
    float out_vel[4] = { v0[0] * spd_vel, v0[1] * spd_vel, v0[2] * spd_vel, v0[3] * spd_vel };
    t40_st_f4(m, x19, out_vel);
    c->x[0] = 1ull;
}

// ============================================================================
// Registration table & exports (82 newly registered PCs, ZERO duplicates)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t40_render_jq_table[] = {
    // Section A: Priority 1 — Bone Matrix NEON Transpose + nvnBufferMap Strike (8 PCs)
    { 0x02ad7820u, hle_game_02ad7820, "game_02ad7820_Model_copyBoneMtx4x3" },
    { 0x028fa070u, hle_game_028fa070, "game_028fa070_nngfx_Buffer_Map" },
    { 0x02965b80u, hle_game_02965b80, "game_02965b80_g3d_ShapeObj_CalcShape" },
    { 0x0295f8a0u, hle_game_0295f8a0, "game_0295f8a0_g3d_ModelObj_CalcView" },
    { 0x0295fa40u, hle_game_0295fa40, "game_0295fa40_g3d_ModelObj_CalcShape" },
    { 0x02ad9020u, hle_game_02ad9020, "game_02ad9020_gsys_ModelUnit_calcView" },
    { 0x02adaa40u, hle_game_02adaa40, "game_02adaa40_gsys_ModelUnit_getFlagF0" },
    { 0x02957cd0u, hle_game_02957cd0, "game_02957cd0_g3d_SkeletalAnimObj_Calc" },

    // Section B: Priority 2 — Layer3D Draw Monsters + PostFX + WorldField (14 PCs)
    { 0x02af2580u, hle_game_02af2580, "game_02af2580_ModelScene_drawReducedXlu" },
    { 0x02b004d0u, hle_game_02b004d0, "game_02b004d0_ModelRenderBuf_beginThunk" },
    { 0x02b08c70u, hle_game_02b08c70, "game_02b08c70_ModelSceneView_drawList" },
    { 0x02b00500u, hle_game_02b00500, "game_02b00500_ModelRenderBuf_endThunk" },
    { 0x02b52f80u, hle_game_02b52f80, "game_02b52f80_EffectMgr_hasGroupMaskA" },
    { 0x02b47990u, hle_game_02b47990, "game_02b47990_ModelRenderBuf_beginRed" },
    { 0x02b481f0u, hle_game_02b481f0, "game_02b481f0_ModelRenderBuf_endRed" },
    { 0x02b00000u, hle_game_02b00000, "game_02b00000_ModelScene_drawOutline" },
    { 0x02b08c20u, hle_game_02b08c20, "game_02b08c20_ModelSceneView_hasMask" },
    { 0x029f9720u, hle_game_029f9720, "game_029f9720_agl_Bloom_draw" },
    { 0x029f98b0u, hle_game_029f98b0, "game_029f98b0_agl_Bloom_drawImpl" },
    { 0x02a09740u, hle_game_02a09740, "game_02a09740_agl_DevTools_drawTexCoord" },
    { 0x016654f0u, hle_game_016654f0, "game_016654f0_WorldField_shadowWater" },
    { 0x0166c2a0u, hle_game_0166c2a0, "game_0166c2a0_WorldField_reflectMtx" },

    // Section C: Priority 3 — Stage-0 Callees (7 PCs)
    { 0x02a272f0u, hle_game_02a272f0, "game_02a272f0_RenderDisplay_allocFB" },
    { 0x02a27210u, hle_game_02a27210, "game_02a27210_RenderDisplay_prepare" },
    { 0x02a26ce0u, hle_game_02a26ce0, "game_02a26ce0_RenderDisplay_freeFB" },
    { 0x02a43d50u, hle_game_02a43d50, "game_02a43d50_DynamicRes_calc" },
    { 0x02b52450u, hle_game_02b52450, "game_02b52450_SystemTask_calcEffect" },
    { 0x02b51fe0u, hle_game_02b51fe0, "game_02b51fe0_SystemTask_setEffectMode" },
    { 0x029ca8a0u, hle_game_029ca8a0, "game_029ca8a0_agl_TexData_flushGPU" },

    // Section D: Priority 3 — Job #2 Top COLD Callees (23 PCs; 0x02a25050 is in t42_main_outside.c)
    { 0x029e81c0u, hle_game_029e81c0, "game_029e81c0_LightPrePass_updateView" },
    { 0x02b24990u, hle_game_02b24990, "game_02b24990_ModelSceneShadow_calcView" },
    { 0x02afa4a0u, hle_game_02afa4a0, "game_02afa4a0_ModelScene_viewBucketMask" },
    { 0x029e7ed0u, hle_game_029e7ed0, "game_029e7ed0_LightPrePass_calcGlobal" },
    { 0x02b21b10u, hle_game_02b21b10, "game_02b21b10_ModelSceneEnv_calcPost2" },
    { 0x02b1d4e0u, hle_game_02b1d4e0, "game_02b1d4e0_ModelScenePostFx_viewAO" },
    { 0x02b190d0u, hle_game_02b190d0, "game_02b190d0_ModelSceneLight_global1" },
    { 0x02b1e980u, hle_game_02b1e980, "game_02b1e980_ModelScenePostFx_view8a" },
    { 0x02b1cd80u, hle_game_02b1cd80, "game_02b1cd80_ModelScenePostFx_global4" },
    { 0x02b53020u, hle_game_02b53020, "game_02b53020_EffectMgr_hasGroupMaskB" },
    { 0x02b21c40u, hle_game_02b21c40, "game_02b21c40_ModelSceneEnv_viewPost2" },
    { 0x02b191c0u, hle_game_02b191c0, "game_02b191c0_ModelSceneLight_view6" },
    { 0x02b19ce0u, hle_game_02b19ce0, "game_02b19ce0_ModelSceneLight_post3" },
    { 0x02b1ef60u, hle_game_02b1ef60, "game_02b1ef60_ModelScenePostFx_post0" },
    { 0x02b1d520u, hle_game_02b1d520, "game_02b1d520_ModelScenePostFx_view7" },
    { 0x02b21bd0u, hle_game_02b21bd0, "game_02b21bd0_ModelSceneEnv_post0" },
    { 0x02b18c90u, hle_game_02b18c90, "game_02b18c90_ModelSceneLight_global0" },
    { 0x02b1e920u, hle_game_02b1e920, "game_02b1e920_ModelScenePostFx_view8b" },
    { 0x02b1d590u, hle_game_02b1d590, "game_02b1d590_ModelScenePostFx_post1" },
    { 0x02b191f0u, hle_game_02b191f0, "game_02b191f0_ModelSceneLight_view0" },
    { 0x02b18c40u, hle_game_02b18c40, "game_02b18c40_ModelSceneLight_global2" },
    { 0x02b49c30u, hle_game_02b49c30, "game_02b49c30_ModelScene_post1Sub" },
    { 0x02af9410u, hle_game_02af9410, "game_02af9410_ModelJobQueue_dispatch" },

    // Section E: Wave I Eng 3 — Render/JQ Hot Leaf HLE & PlanarRefl Strike (22 PCs)
    { 0x02ae0880u, hle_game_02ae0880, "game_02ae0880_ViewEnv_updateScreenSizeUBO" },
    { 0x028f0120u, hle_game_028f0120, "game_028f0120_Ptcl_calcEmitterSet" },
    { 0x028f0430u, hle_game_028f0430, "game_028f0430_Ptcl_calcGroup" },
    { 0x02a24400u, hle_game_02a24400, "game_02a24400_agl_DrawMethod_cmpPriority" },
    { 0x02a27a90u, hle_game_02a27a90, "game_02a27a90_agl_RenderDisplay_pushLayer" },
    { 0x02a2b8c0u, hle_game_02a2b8c0, "game_02a2b8c0_agl_RenderStep_sortDrawMethods" },
    { 0x02a27b50u, hle_game_02a27b50, "game_02a27b50_agl_RenderDisplay_calc" },
    { 0x02a25480u, hle_game_02a25480, "game_02a25480_agl_Layer_calc" },
    { 0x02a62a80u, hle_game_02a62a80, "game_02a62a80_agl_LightShaft_calcView" },
    { 0x02a7cd90u, hle_game_02a7cd90, "game_02a7cd90_agl_LensFlare_calcViewImpl" },
    { 0x02a7cd60u, hle_game_02a7cd60, "game_02a7cd60_agl_LensFlare_calcView" },
    { 0x02a69790u, hle_game_02a69790, "game_02a69790_agl_EnvObj_noopRet" },
    { 0x02aaa670u, hle_game_02aaa670, "game_02aaa670_gsys_Shadow_calcViewParam" },
    { 0x02a2ecd0u, hle_game_02a2ecd0, "game_02a2ecd0_agl_LightPrePass_calcView" },
    { 0x02a2ed20u, hle_game_02a2ed20, "game_02a2ed20_agl_LightPrePass_calcPost" },
    { 0x02a52940u, hle_game_02a52940, "game_02a52940_agl_LightMapMgr_calc" },
    { 0x02a53680u, hle_game_02a53680, "game_02a53680_agl_LightMapMgr_calcPost" },
    { 0x02acd1a0u, hle_game_02acd1a0, "game_02acd1a0_agl_LightProbe_clearFlag240" },
    { 0x02acd1b0u, hle_game_02acd1b0, "game_02acd1b0_agl_LightProbe_noopRet" },
    { 0x02b20570u, hle_game_02b20570, "game_02b20570_gsys_CubeMapMgr_calc" },
    { 0x010322f0u, hle_game_010322f0, "game_010322f0_ActorComp_callVfnD0" },
    { 0x02b1e830u, hle_game_02b1e830, "game_02b1e830_ModelScenePostFx_calcPlanarRefl" },

    // Section F: Wave J Eng 3 — Stage 0-3 zzz_slow / T2 / Cold RPL HLEs (8 PCs)
    { 0x02ade860u, hle_game_02ade860, "game_02ade860_ModelSceneView_setCamProj" },
    { 0x02ad1a50u, hle_game_02ad1a50, "game_02ad1a50_ModelMgr_calcAdaptiveQuality" },
    { 0x02b09700u, hle_game_02b09700, "game_02b09700_ModelScene_calcOccQueryView" },
    { 0x02af9a90u, hle_game_02af9a90, "game_02af9a90_ModelScene_regViewContext" },
    { 0x028efe90u, hle_game_028efe90, "game_028efe90_vfx_System_BeginFrame" },
    { 0x02b520d0u, hle_game_02b520d0, "game_02b520d0_SystemTask_calcEffectStage2" },
    { 0x02b42080u, hle_game_02b42080, "game_02b42080_SystemTask_resetEffectSub" },
    { 0x02ae4680u, hle_game_02ae4680, "game_02ae4680_gsys_DrawList_sortThunk" },
};

const uint32_t g_game_hot_hle_t40_render_jq_count =
    (uint32_t)(sizeof(g_game_hot_hle_t40_render_jq_table) /
               sizeof(g_game_hot_hle_t40_render_jq_table[0]));

const GameHotHleEntry *game_hot_hle_t40_render_jq_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t40_render_jq_count;
    return g_game_hot_hle_t40_render_jq_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t40_render_jq_register(void) {
#define T40_CACHE_NVN(name) \
    s_t40_fn_##name   = nvn_lookup_proc(#name); \
    s_t40_va_##name   = (s_t40_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_t40_fn_##name) : 0u; \
    s_t40_slot_##name = 0u;
    T40_NVN_PROCS(T40_CACHE_NVN)
#undef T40_CACHE_NVN

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t40_render_jq_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }

    // Wave O Eng 5 (Arch 4 Cut C4 Part C): 5 native VFX HLEs registered directly
    hle_override(0x028d34a0ull, hle_game_028d34a0, "game_028d34a0_vfx_EmitterSet_Calculate");
    hle_override(0x028d3860ull, hle_game_028d3860, "game_028d3860_vfx_EmitterSet_CalculateEmitter");
    hle_override(0x028d75e0ull, hle_game_028d75e0, "game_028d75e0_vfx_EmitterCalc_EmitParticle");
    hle_override(0x028dfc50ull, hle_game_028dfc50, "game_028dfc50_vfx_EmitterCalc_CalcParticleField");
    hle_override(0x028db9a0ull, hle_game_028db9a0, "game_028db9a0_vfx_EmitShapeCircle_Emit");
}
#endif
