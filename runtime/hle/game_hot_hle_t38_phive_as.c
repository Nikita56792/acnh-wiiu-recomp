// Native C HLE implementations of Tier-38 (Wave G Eng 5) ACNH v1.0.0:
//   Priority 1 — PhiveSpringBone Solver & Math Leaves (0x02f4e4f0 callees + 0x02f4a1a0):
//     0x02f46bc0, 0x02f46ec0, 0x02f539c0, 0x02f59530, 0x02f537b0, 0x02f53bf0,
//     0x02f59d10, 0x02f59710, 0x02f59d40, 0x02f56640, 0x02f56a30, 0x02f4fa60,
//     0x02f533e0, 0x02f51f80, 0x02f51df0, 0x02f53060, 0x02f4f840, 0x02f4e690,
//     0x02f4f400, 0x02f4eaa0, 0x02f4fbe0, 0x02f4a1a0
//   Priority 2 — LookAt COLD Callees (0x02f485e0 callees):
//     0x02f565d0, 0x02f56fa0, 0x02f48a10, 0x02f48b50, 0x02f48d30, 0x02f48ed0,
//     0x02f58110
//   Priority 3 — ASModelCalcCallback (VT=0x0415a4a0 / 0x040225f0):
//     0x02668b60, 0x02668d20, 0x02668ee0, 0x02669020, 0x02669200, 0x02669240,
//     0x026692a0, 0x026693b0, 0x02664e40, 0x02664f90, 0x02661520, 0x02661530,
//     0x02f27c80, 0x02f255c0, 0x02f27d20, 0x02f2ada0, 0x02f44270
//   Priority 4 — ModelComponent::calcPhase2 (0x01043e50) Callees:
//     0x02660ff0, 0x02f24270 (plus 0x02668d20 above)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used ONLY
// in 0x02f56a30 matching ARM64 fused fmla/fmls for 0-ULP IEEE single-precision parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// ZERO undefined weak relocations (every weak external import carries a fallback body).
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t38_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t38_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Forward declarations for exported T38 HLE functions & registration
// ============================================================================
// Group A: Core Phive Math & Stereographic Helpers (9 PCs)
void hle_game_02f46bc0(Cpu *c);
void hle_game_02f46ec0(Cpu *c);
void hle_game_02f539c0(Cpu *c);
void hle_game_02f59530(Cpu *c);
void hle_game_02f537b0(Cpu *c);
void hle_game_02f53bf0(Cpu *c);
void hle_game_02f59d10(Cpu *c);
void hle_game_02f59710(Cpu *c);
void hle_game_02f59d40(Cpu *c);
// Group B: Phive SpringBone Solver & Model Helpers (13 PCs)
void hle_game_02f56640(Cpu *c);
void hle_game_02f56a30(Cpu *c);
void hle_game_02f4fa60(Cpu *c);
void hle_game_02f533e0(Cpu *c);
void hle_game_02f51f80(Cpu *c);
void hle_game_02f51df0(Cpu *c);
void hle_game_02f53060(Cpu *c);
void hle_game_02f4f840(Cpu *c);
void hle_game_02f4e690(Cpu *c);
void hle_game_02f4f400(Cpu *c);
void hle_game_02f4eaa0(Cpu *c);
void hle_game_02f4fbe0(Cpu *c);
void hle_game_02f4a1a0(Cpu *c);
// Group C: LookAt COLD Callees & Helpers (7 PCs)
void hle_game_02f565d0(Cpu *c);
void hle_game_02f56fa0(Cpu *c);
void hle_game_02f48a10(Cpu *c);
void hle_game_02f48b50(Cpu *c);
void hle_game_02f48d30(Cpu *c);
void hle_game_02f48ed0(Cpu *c);
void hle_game_02f58110(Cpu *c);
// Group D: ASModelCalcCallback & ASSkelBlender (17 PCs)
void hle_game_02668b60(Cpu *c);
void hle_game_02668d20(Cpu *c);
void hle_game_02668ee0(Cpu *c);
void hle_game_02669020(Cpu *c);
void hle_game_02669200(Cpu *c);
void hle_game_02669240(Cpu *c);
void hle_game_026692a0(Cpu *c);
void hle_game_026693b0(Cpu *c);
void hle_game_02664e40(Cpu *c);
void hle_game_02664f90(Cpu *c);
void hle_game_02661520(Cpu *c);
void hle_game_02661530(Cpu *c);
void hle_game_02f27c80(Cpu *c);
void hle_game_02f255c0(Cpu *c);
void hle_game_02f27d20(Cpu *c);
void hle_game_02f2ada0(Cpu *c);
void hle_game_02f44270(Cpu *c);
// Group E: ModelComponent::calcPhase2 Callees (2 PCs; 0x02668d20 in Group D)
void hle_game_02f24270(Cpu *c);
void hle_game_02660ff0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t38_phive_as_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t38_phive_as_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}
ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}
ACNH_ALWAYS_INLINE float arm_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float arm_fmin_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) | f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 FMAX Sd, Sn, Sm (propagates quieted NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float arm_fmax_f32(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) & f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZS (64-bit signed int, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int64_t arm_fcvtzs_i64(float f) {
    if (f != f) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_setf32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t38_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) ACNH_HOT void t38_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Weak fallback definitions for cross-TU HLEs (0 undefined weak relocations on Wii U!)
#ifndef GAME_HOT_HLE_STANDALONE
#define T38_WEAK_EXT(hex, addr)                                         \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) {                 \
        t38_call(c, (addr), c->x[30]);                                  \
    }
T38_WEAK_EXT(02f57ac0, 0x02f57ac0ull)
T38_WEAK_EXT(02f56d70, 0x02f56d70ull)
T38_WEAK_EXT(02f46fa0, 0x02f46fa0ull)
T38_WEAK_EXT(02f51670, 0x02f51670ull)
T38_WEAK_EXT(02f518b0, 0x02f518b0ull)
T38_WEAK_EXT(02f59220, 0x02f59220ull)
T38_WEAK_EXT(02a10870, 0x02a10870ull)
T38_WEAK_EXT(02ab6b50, 0x02ab6b50ull)
T38_WEAK_EXT(02f27c00, 0x02f27c00ull)
#undef T38_WEAK_EXT

ACNH_ALWAYS_INLINE void t38_call_ext(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t38_call_ext(c, fn, addr, ret_lr) t38_call((c), (addr), (ret_lr))
#endif

static __attribute__((noinline)) float arm_fsqrt_nan_slow(Cpu *c, float x) {
    v_setf32_zero_hi(c, 0u, x);
    t38_call(c, 0x0320e570ull, c->x[30]);
    return v_get_f32(c, 0u);
}

// Exact AArch64 FSQRT with cold NaN fallback to PLT sqrtf (0x0320e570).
ACNH_ALWAYS_INLINE float arm_fsqrt_f32(Cpu *c, float x) {
    float r = t38_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    return arm_fsqrt_nan_slow(c, x);
}

// ============================================================================
// Pure Inlined Math Helpers (0x02f46990, 0x02f46b30, 0x02f469c0, 0x02a3bbb0)
// ============================================================================

typedef struct __attribute__((aligned(16))) T38Xf {
    union {
        struct { float qx, qy, qz, qw; };
        float q[4];
    };
    union {
        struct { float tx, ty, tz, _pad; };
        float t[4];
    };
} T38Xf;

typedef uint32_t __attribute__((may_alias)) t38_u32a;

ACNH_ALWAYS_INLINE void t38_xf_load(const uint8_t *m, uint32_t va, T38Xf *out) {
    const uint8_t *s = m + va;
    t38_u32a *du = (t38_u32a *)out;
    for (uint32_t i = 0u; i < 7u; i++) {
        du[i] = le_ld32(s + (i << 2));
    }
    du[7] = 0u;
}

ACNH_ALWAYS_INLINE void t38_xf_store(uint8_t *m, uint32_t va, const T38Xf *in) {
    uint8_t *d = m + va;
    const t38_u32a *su = (const t38_u32a *)in;
    for (uint32_t i = 0u; i < 7u; i++) {
        le_st32(d + (i << 2), su[i]);
    }
}

// Exact 0x02f46990 (11 insns): init PhiveXf from GOT [0x04326b10] & [0x042d06b0]
ACNH_ALWAYS_INLINE void t38_xf_identity_mem(uint8_t *m, uint32_t dst_va) {
    uint32_t qptr = m_ldp32(m, 0x04326b10u);
    uint32_t vptr = m_ldp32(m, 0x042d06b0u);
    m_st32(m, dst_va + 0x00u, m_ld32(m, qptr + 0x00u));
    m_st32(m, dst_va + 0x04u, m_ld32(m, qptr + 0x04u));
    m_st32(m, dst_va + 0x08u, m_ld32(m, qptr + 0x08u));
    m_st32(m, dst_va + 0x0cu, m_ld32(m, qptr + 0x0cu));
    m_st32(m, dst_va + 0x10u, m_ld32(m, vptr + 0x00u));
    m_st32(m, dst_va + 0x14u, m_ld32(m, vptr + 0x04u));
    m_st32(m, dst_va + 0x18u, m_ld32(m, vptr + 0x08u));
}

ACNH_ALWAYS_INLINE void t38_xf_identity_val(const uint8_t *m, T38Xf *out) {
    uint32_t qptr = m_ldp32(m, 0x04326b10u);
    uint32_t vptr = m_ldp32(m, 0x042d06b0u);
    out->qx = m_ldf32(m, qptr + 0x00u);
    out->qy = m_ldf32(m, qptr + 0x04u);
    out->qz = m_ldf32(m, qptr + 0x08u);
    out->qw = m_ldf32(m, qptr + 0x0cu);
    out->tx = m_ldf32(m, vptr + 0x00u);
    out->ty = m_ldf32(m, vptr + 0x04u);
    out->tz = m_ldf32(m, vptr + 0x08u);
    out->_pad = 0.0f;
}

// Exact 0x02f46b30 (35 insns): Quaternion multiply out = a * b (exact ARM64 op order;
// strictly unfused Paired-Singles on Wii U for 0-ULP bit-exact parity, <= 10 FPRs, aliasing safe)
static ACNH_HOT void t38_quat_mul_02f46b30(float out[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double a01, a23, b01, b23, na01, nb01, t0, t1, t2, oxw;
    __asm__ volatile(
        "psq_l      %[a01],  0(%[a]), 0, 0\n\t"
        "psq_l      %[a23],  8(%[a]), 0, 0\n\t"
        "psq_l      %[b01],  0(%[b]), 0, 0\n\t"
        "psq_l      %[b23],  8(%[b]), 0, 0\n\t"
        "ps_neg     %[na01], %[a01]\n\t"
        "ps_neg     %[nb01], %[b01]\n\t"
        // Pair 1: oxw = (ox, ow)
        "ps_merge01 %[t0],   %[a01],  %[a23]\n\t"
        "ps_muls1   %[oxw],  %[t0],   %[b23]\n\t"
        "ps_merge10 %[t1],   %[a23],  %[na01]\n\t"
        "ps_muls0   %[t1],   %[t1],   %[b01]\n\t"
        "ps_add     %[oxw],  %[oxw],  %[t1]\n\t"
        "ps_merge01 %[t2],   %[b23],  %[nb01]\n\t"
        "ps_muls1   %[t2],   %[t2],   %[a01]\n\t"
        "ps_add     %[oxw],  %[oxw],  %[t2]\n\t"
        "ps_merge10 %[t1],   %[b01],  %[b23]\n\t"
        "ps_muls0   %[t1],   %[t1],   %[a23]\n\t"
        "ps_sub     %[oxw],  %[oxw],  %[t1]\n\t"
        // Pair 2: t0 = (oy, oz)
        "ps_merge10 %[t0],   %[a23],  %[a01]\n\t"
        "ps_muls1   %[t0],   %[t0],   %[b01]\n\t"
        "ps_merge01 %[t1],   %[na01], %[a23]\n\t"
        "ps_muls0   %[t1],   %[t1],   %[b23]\n\t"
        "ps_add     %[t0],   %[t0],   %[t1]\n\t"
        "ps_merge10 %[t2],   %[b23],  %[nb01]\n\t"
        "ps_muls1   %[t2],   %[t2],   %[a01]\n\t"
        "ps_add     %[t0],   %[t2],   %[t0]\n\t"
        "ps_merge01 %[t1],   %[b01],  %[b23]\n\t"
        "ps_muls0   %[t1],   %[t1],   %[a23]\n\t"
        "ps_add     %[t0],   %[t1],   %[t0]\n\t"
        // Pack (ox, oy) and (oz, ow)
        "ps_merge00 %[t1],   %[oxw],  %[t0]\n\t"
        "ps_merge11 %[t2],   %[t0],   %[oxw]\n\t"
        "psq_st     %[t1],   0(%[o]), 0, 0\n\t"
        "psq_st     %[t2],   8(%[o]), 0, 0"
        : [a01] "=&f"(a01), [a23] "=&f"(a23), [b01] "=&f"(b01), [b23] "=&f"(b23),
          [na01] "=&f"(na01), [nb01] "=&f"(nb01),
          [t0] "=&f"(t0), [t1] "=&f"(t1), [t2] "=&f"(t2), [oxw] "=&f"(oxw),
          "=m"(*(float (*)[4])out)
        : [a] "b"(a), [b] "b"(b), [o] "b"(out),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    float s6 = a[0], s7 = a[1], s0 = a[2], s1 = a[3];
    float s4 = b[0], s5 = b[1], s2 = b[2], s3 = b[3];

    float s16 = s1 * s3;
    float s24 = s1 * s5;
    float s18 = s7 * s5;
    float s17 = s6 * s4;
    float s20 = s1 * s4;
    float s23 = s5 * s0;
    float t1  = s1 * s2;
    float t5  = s6 * s5;
    float s19 = s0 * s2;
    float s21 = s3 * s6;
    float s22 = s7 * s2;
    float t2  = s6 * s2;
    float t6  = s3 * s7;
    float t7  = s4 * s7;
    float s25 = s3 * s0;

    float ow = ((s16 - s17) - s18) - s19;
    float tz = (t5 + t1) - t7;
    float ox = ((s21 + s20) + s22) - s23;
    float oy = (s4 * s0) + (t6 + (s24 - t2));
    float oz = s25 + tz;

    out[0] = ox;
    out[1] = oy;
    out[2] = oz;
    out[3] = ow;
#endif
}

// Exact 0x02f469c0: Compose transform out = p * c (exact ARM64 op order, aliasing safe;
// strictly unfused Paired-Singles on Wii U for 0-ULP bit-exact parity, <= 10 FPRs)
static ACNH_HOT void t38_xf_compose_02f469c0(T38Xf *out, const T38Xf *p, const T38Xf *c) {
    T38Xf pa = *p;
    T38Xf cb = *c;
#ifdef __WIIU__
    double q01, q23, v01, v23, u01, u23, t0, t1, t2, t3;
    __asm__ volatile(
        "psq_l      %[q01],  0(%[pa]), 0, 0\n\t"
        "psq_l      %[q23],  8(%[pa]), 0, 0\n\t"
        "psq_l      %[v01], 16(%[cb]), 0, 0\n\t"
        "psq_l      %[v23], 24(%[cb]), 0, 0\n\t"
        // u01 = (s16, s17)
        "ps_merge10 %[t0],  %[q01], %[q23]\n\t"
        "ps_merge00 %[t1],  %[v23], %[v01]\n\t"
        "ps_mul     %[t0],  %[t0],  %[t1]\n\t"
        "ps_merge00 %[t2],  %[q23], %[q01]\n\t"
        "ps_merge10 %[t3],  %[v01], %[v23]\n\t"
        "ps_mul     %[t2],  %[t2],  %[t3]\n\t"
        "ps_sub     %[u01], %[t0],  %[t2]\n\t"
        "ps_muls1   %[t3],  %[v01], %[q23]\n\t"
        "ps_add     %[u01], %[u01], %[t3]\n\t"
        // u23 = (t4, t2)
        "ps_merge10 %[t0],  %[v01], %[v01]\n\t"
        "ps_muls0   %[t0],  %[t0],  %[q01]\n\t"
        "ps_neg     %[t1],  %[t0]\n\t"
        "ps_merge01 %[t0],  %[t0],  %[t1]\n\t"
        "ps_muls1   %[t2],  %[v01], %[q01]\n\t"
        "ps_sub     %[u23], %[t0],  %[t2]\n\t"
        "ps_neg     %[t1],  %[q23]\n\t"
        "ps_merge10 %[t3],  %[q23], %[t1]\n\t"
        "ps_muls0   %[t3],  %[t3],  %[v23]\n\t"
        "ps_add     %[u23], %[u23], %[t3]\n\t"
        // Load pa.t into v01, v23
        "psq_l      %[v01], 16(%[pa]), 0, 0\n\t"
        "psq_l      %[v23], 24(%[pa]), 0, 0\n\t"
        // out.tx, out.ty
        "ps_merge10 %[t0],  %[q23], %[q23]\n\t"
        "ps_muls0   %[t0],  %[t0],  %[u01]\n\t"
        "ps_neg     %[t1],  %[q23]\n\t"
        "ps_merge01 %[t1],  %[t1],  %[q23]\n\t"
        "ps_muls1   %[t1],  %[t1],  %[u01]\n\t"
        "ps_add     %[t0],  %[t0],  %[t1]\n\t"
        "ps_neg     %[t2],  %[q01]\n\t"
        "ps_merge10 %[t2],  %[q01], %[t2]\n\t"
        "ps_muls0   %[t2],  %[t2],  %[u23]\n\t"
        "ps_add     %[t0],  %[t0],  %[t2]\n\t"
        "ps_muls1   %[t3],  %[q01], %[u23]\n\t"
        "ps_sub     %[t0],  %[t0],  %[t3]\n\t"
        "ps_add     %[t0],  %[v01], %[t0]\n\t"
        "psq_st     %[t0],  16(%[o]), 0, 0\n\t"
        // out.tz
        "ps_muls1   %[t0],  %[q01], %[u01]\n\t"
        "ps_merge10 %[t1],  %[q01], %[q01]\n\t"
        "ps_muls0   %[t1],  %[t1],  %[u01]\n\t"
        "ps_sub     %[t0],  %[t0],  %[t1]\n\t"
        "ps_muls0   %[t2],  %[q23], %[u23]\n\t"
        "ps_merge11 %[t2],  %[t2],  %[t2]\n\t"
        "ps_add     %[t0],  %[t2],  %[t0]\n\t"
        "ps_muls1   %[t3],  %[q23], %[u23]\n\t"
        "ps_sub     %[t0],  %[t0],  %[t3]\n\t"
        "ps_add     %[t0],  %[v23], %[t0]\n\t"
        "psq_st     %[t0],  24(%[o]), 0, 0"
        : [q01] "=&f"(q01), [q23] "=&f"(q23), [v01] "=&f"(v01), [v23] "=&f"(v23),
          [u01] "=&f"(u01), [u23] "=&f"(u23),
          [t0] "=&f"(t0), [t1] "=&f"(t1), [t2] "=&f"(t2), [t3] "=&f"(t3),
          "=m"(*out)
        : [pa] "b"(&pa), [cb] "b"(&cb), [o] "b"(out),
          "m"(pa), "m"(cb));
    out->_pad = 0.0f;
    t38_quat_mul_02f46b30(out->q, pa.q, cb.q);
#else
    float s0 = pa.qx, s1 = pa.qy, s5 = pa.qz, s6 = pa.qw;
    float s3 = cb.tx, s4 = cb.ty, s2 = cb.tz;

    float s16 = ((s1 * s2) - (s5 * s4)) + (s6 * s3);
    float s17 = (s4 * s6) + ((s5 * s3) - (s2 * s0));
    float t4  = (s2 * s6) + ((s4 * s0) - (s1 * s3));
    float t2  = (arm_fneg_f32(s3 * s0) - (s1 * s4)) - (s2 * s5);

    float rx = ((s1 * t4) + ((s6 * s16) - (s5 * s17))) - (s0 * t2);
    float ry = (((s5 * s16) + (s6 * s17)) - (s0 * t4)) - (s1 * t2);
    float rz = ((s6 * t4) + ((s0 * s17) - (s1 * s16))) - (s5 * t2);

    out->tx = pa.tx + rx;
    out->ty = pa.ty + ry;
    out->tz = pa.tz + rz;
    out->_pad = 0.0f;

    float qa[4] = { pa.qx, pa.qy, pa.qz, pa.qw };
    float qb[4] = { cb.qx, cb.qy, cb.qz, cb.qw };
    float qo[4];
    t38_quat_mul_02f46b30(qo, qa, qb);
    out->qx = qo[0];
    out->qy = qo[1];
    out->qz = qo[2];
    out->qw = qo[3];
#endif
}

// Exact 0x02a3bbb0 (135 insns): 3x4 row-major matrix -> Quat (qx, qy, qz, qw)
static ACNH_HOT void t38_mat34_to_quat_02a3bbb0(Cpu *c, const float m34[12], float q[4]) {
    float m00 = m34[0], m01 = m34[1], m02 = m34[2];
    float m10 = m34[4], m11 = m34[5], m12 = m34[6];
    float m20 = m34[8], m21 = m34[9], m22 = m34[10];

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s3 = s2 - ((m11 + m22) * 0.5f);
    float s1 = s2 - ((m00 + m22) * 0.5f);
    float s0 = s2 - (s4 * 0.5f);

    if (s2 > s3) {
        if (s2 > s1) {
            if (s2 > s0) {
                float r = arm_fsqrt_f32(c, s2);
                float k = 0.25f / r;
                q[3] = r;
                q[0] = k * (m21 - m12);
                q[1] = k * (m02 - m20);
                q[2] = k * (m10 - m01);
                return;
            }
            goto case_z;
        }
        goto case_y;
    }
    if (s3 > s1) {
        if (s3 > s0) {
            float r = arm_fsqrt_f32(c, s3);
            float k = 0.25f / r;
            q[0] = r;
            q[3] = k * (m21 - m12);
            q[1] = k * (m01 + m10);
            q[2] = k * (m02 + m20);
            return;
        }
        goto case_z;
    }
case_y:
    if (s1 > s0) {
        float r = arm_fsqrt_f32(c, s1);
        float k = 0.25f / r;
        q[1] = r;
        q[3] = k * (m02 - m20);
        q[2] = k * (m12 + m21);
        q[0] = k * (m10 + m01);
        return;
    }
case_z: {
        float r = arm_fsqrt_f32(c, s0);
        float k = 0.25f / r;
        q[2] = r;
        q[3] = k * (m10 - m01);
        q[0] = k * (m20 + m02);
        q[1] = k * (m21 + m12);
    }
}

// ============================================================================
// Group A: Core Phive Math & Stereographic Helpers (9 PCs)
// ============================================================================

// 1. 0x02f46bc0 (85 insns): PhiveXf::inverse(out, in)
//    Strictly unfused Paired-Singles on Wii U (<= 11 FPRs, exact IEEE 1.0f/len2, 0-ULP parity)
static ACNH_HOT void t38_xf_inverse_impl(uint8_t *m, uint32_t out_va, uint32_t in_va) {
#ifdef __WIIU__
    T38Xf in_xf, out_xf;
    t38_xf_load(m, in_va, &in_xf);
    float len2 = (((in_xf.qw * in_xf.qw) + (in_xf.qx * in_xf.qx))
                + (in_xf.qy * in_xf.qy)) + (in_xf.qz * in_xf.qz);
    float eps  = m_ldf32(m, 0x039d6484u); // 1.1920929e-7f
    if (len2 > eps) {
        float inv = 1.0f / len2;
        double s01, s23;
        __asm__ volatile(
            "psq_l    %[s01], 0(%[xf]), 0, 0\n\t"
            "psq_l    %[s23], 8(%[xf]), 0, 0\n\t"
            "ps_muls0 %[s01], %[s01], %[inv]\n\t"
            "ps_muls0 %[s23], %[s23], %[inv]\n\t"
            "psq_st   %[s01], 0(%[xf]), 0, 0\n\t"
            "psq_st   %[s23], 8(%[xf]), 0, 0"
            : [s01] "=&f"(s01), [s23] "=&f"(s23), "+m"(in_xf)
            : [xf] "b"(&in_xf), [inv] "f"(inv));
    }
    {
        double q01, q23, nq23, t01, t23, u01, u23, w0, w1, w2, w3;
        __asm__ volatile(
            "psq_l      %[q01],   0(%[in]), 0, 0\n\t"
            "psq_l      %[q23],   8(%[in]), 0, 0\n\t"
            "ps_neg     %[q01],  %[q01]\n\t"        // (qx, qy)
            "ps_neg     %[nq23], %[q23]\n\t"        // (qz_neg, -qw)
            "ps_merge01 %[w0],   %[nq23], %[q23]\n\t" // (qz_neg, qw)
            "psq_st     %[q01],   0(%[o]), 0, 0\n\t"
            "psq_st     %[w0],    8(%[o]), 0, 0\n\t"
            "psq_l      %[t01],  16(%[in]), 0, 0\n\t"
            "psq_l      %[t23],  24(%[in]), 0, 0\n\t"
            // u01 = (s16, s4_)
            "ps_merge10 %[w0],   %[q01],  %[nq23]\n\t"
            "ps_merge00 %[w1],   %[t23],  %[t01]\n\t"
            "ps_mul     %[w0],   %[w0],   %[w1]\n\t"
            "ps_neg     %[w2],   %[q01]\n\t"
            "ps_merge00 %[w2],   %[q23],  %[w2]\n\t"
            "ps_merge10 %[w3],   %[t01],  %[t23]\n\t"
            "ps_mul     %[w2],   %[w2],   %[w3]\n\t"
            "ps_add     %[u01],  %[w0],   %[w2]\n\t"
            "ps_muls1   %[w3],   %[t01],  %[q23]\n\t"
            "ps_add     %[u01],  %[u01],  %[w3]\n\t"
            // u23 = (s7_, s5_)
            "ps_merge10 %[w0],   %[t01],  %[t01]\n\t"
            "ps_muls0   %[w0],   %[w0],   %[q01]\n\t"
            "ps_neg     %[w1],   %[w0]\n\t"
            "ps_merge01 %[w0],   %[w0],   %[w1]\n\t"
            "ps_muls1   %[w2],   %[t01],  %[q01]\n\t"
            "ps_sub     %[u23],  %[w0],   %[w2]\n\t"
            "ps_merge10 %[w3],   %[q23],  %[q23]\n\t"
            "ps_muls0   %[w3],   %[w3],   %[t23]\n\t"
            "ps_add     %[u23],  %[u23],  %[w3]\n\t"
            // (-rx, -ry)
            "ps_merge10 %[w0],   %[q23],  %[nq23]\n\t"
            "ps_muls0   %[w0],   %[w0],   %[u01]\n\t"
            "ps_muls1   %[w1],   %[q23],  %[u01]\n\t"
            "ps_add     %[w0],   %[w1],   %[w0]\n\t"
            "ps_neg     %[w2],   %[q01]\n\t"
            "ps_merge10 %[w2],   %[q01],  %[w2]\n\t"
            "ps_muls0   %[w2],   %[w2],   %[u23]\n\t"
            "ps_add     %[w0],   %[w0],   %[w2]\n\t"
            "ps_muls1   %[w3],   %[q01],  %[u23]\n\t"
            "ps_sub     %[w0],   %[w0],   %[w3]\n\t"
            "ps_neg     %[w0],   %[w0]\n\t"
            "psq_st     %[w0],   16(%[o]), 0, 0\n\t"
            // (-rz, _)
            "ps_muls1   %[w0],   %[q01],  %[u01]\n\t"
            "ps_merge10 %[w1],   %[q01],  %[q01]\n\t"
            "ps_muls0   %[w1],   %[w1],   %[u01]\n\t"
            "ps_sub     %[w0],   %[w0],   %[w1]\n\t"
            "ps_muls0   %[w2],   %[q23],  %[u23]\n\t"
            "ps_merge11 %[w2],   %[w2],   %[w2]\n\t"
            "ps_add     %[w0],   %[w2],   %[w0]\n\t"
            "ps_muls1   %[w3],   %[q23],  %[u23]\n\t"
            "ps_add     %[w0],   %[w0],   %[w3]\n\t"
            "ps_neg     %[w0],   %[w0]\n\t"
            "psq_st     %[w0],   24(%[o]), 0, 0"
            : [q01] "=&f"(q01), [q23] "=&f"(q23), [nq23] "=&f"(nq23),
              [t01] "=&f"(t01), [t23] "=&f"(t23),
              [u01] "=&f"(u01), [u23] "=&f"(u23),
              [w0] "=&f"(w0), [w1] "=&f"(w1), [w2] "=&f"(w2), [w3] "=&f"(w3),
              "=m"(out_xf)
            : [in] "b"(&in_xf), [o] "b"(&out_xf), "m"(in_xf));
    }
    t38_xf_store(m, out_va, &out_xf);
#else
    float s3  = m_ldf32(m, in_va + 0x00u);
    float s4  = m_ldf32(m, in_va + 0x04u);
    float s1  = m_ldf32(m, in_va + 0x08u);
    float s0  = m_ldf32(m, in_va + 0x0cu);
    float len2 = (((s0 * s0) + (s3 * s3)) + (s4 * s4)) + (s1 * s1);
    float eps  = m_ldf32(m, 0x039d6484u); // 1.1920929e-7f

    float qx, qy, qz_pos, qz_neg, qw;
    if (len2 > eps) {
        float inv = 1.0f / len2;
        qw = s0 * inv;
        m_stf32(m, out_va + 0x0cu, qw);
        qx = arm_fneg_f32(inv * m_ldf32(m, in_va + 0x00u));
        m_stf32(m, out_va + 0x00u, qx);
        qy = arm_fneg_f32(inv * m_ldf32(m, in_va + 0x04u));
        m_stf32(m, out_va + 0x04u, qy);
        qz_pos = inv * m_ldf32(m, in_va + 0x08u);
    } else {
        qw = s0;
        m_stf32(m, out_va + 0x0cu, qw);
        qx = arm_fneg_f32(m_ldf32(m, in_va + 0x00u));
        m_stf32(m, out_va + 0x00u, qx);
        qy = arm_fneg_f32(m_ldf32(m, in_va + 0x04u));
        m_stf32(m, out_va + 0x04u, qy);
        qz_pos = m_ldf32(m, in_va + 0x08u);
    }
    qz_neg = arm_fneg_f32(qz_pos);
    m_stf32(m, out_va + 0x08u, qz_neg);

    float tx = m_ldf32(m, in_va + 0x10u);
    float ty = m_ldf32(m, in_va + 0x14u);
    float tz = m_ldf32(m, in_va + 0x18u);

    float s16 = (qy * tz) + (ty * qz_pos);
    float s4_ = (tx * qz_neg) - (tz * qx);
    float s17 = (ty * qx) - (qy * tx);
    float s6_ = arm_fneg_f32(tx * qx) - (qy * ty);
    s4_ = (ty * qw) + s4_;
    s16 = s16 + (qw * tx);
    float s7_ = (tz * qw) + s17;
    float s5_ = s6_ + (tz * qz_pos);

    float rx = ((qy * s7_) + ((qw * s16) + (s4_ * qz_pos))) - (qx * s5_);
    float ry = (((qw * s4_) - (s16 * qz_pos)) - (qx * s7_)) - (qy * s5_);
    float rz = ((qw * s7_) + ((qx * s4_) - (qy * s16))) + (s5_ * qz_pos);

    m_stf32(m, out_va + 0x10u, arm_fneg_f32(rx));
    m_stf32(m, out_va + 0x14u, arm_fneg_f32(ry));
    m_stf32(m, out_va + 0x18u, arm_fneg_f32(rz));
#endif
}

ACNH_HOT void hle_game_02f46bc0(Cpu *c) {
    t38_xf_inverse_impl(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// 2. 0x02f46ec0 (55 insns): PhiveXf::transformPoint(xf, out, in)
static ACNH_HOT void t38_xf_transform_pt_impl(uint8_t *m, uint32_t xf_va, uint32_t out_va, uint32_t in_va) {
    float s5 = m_ldf32(m, in_va + 0x04u);
    float s2 = m_ldf32(m, in_va + 0x08u);
    float s4 = m_ldf32(m, in_va + 0x00u);
    float s6 = m_ldf32(m, xf_va + 0x08u);
    float s7 = m_ldf32(m, xf_va + 0x0cu);
    float s0 = m_ldf32(m, xf_va + 0x00u);
    float s1 = m_ldf32(m, xf_va + 0x04u);

    float s3  = ((s1 * s2) - (s6 * s5)) + (s7 * s4);
    float s16 = (s5 * s7) + ((s6 * s4) - (s2 * s0));
    float s17 = (s2 * s7) + ((s5 * s0) - (s1 * s4));
    float t2  = (arm_fneg_f32(s4 * s0) - (s1 * s5)) - (s2 * s6);

    float rx = ((s1 * s17) + ((s7 * s3) - (s6 * s16))) - (s0 * t2);
    float ry = (((s6 * s3) + (s7 * s16)) - (s0 * s17)) - (s1 * t2);
    float rz = ((s7 * s17) + ((s0 * s16) - (s1 * s3))) - (s6 * t2);

    m_stf32(m, out_va + 0x00u, m_ldf32(m, xf_va + 0x10u) + rx);
    m_stf32(m, out_va + 0x04u, m_ldf32(m, xf_va + 0x14u) + ry);
    m_stf32(m, out_va + 0x08u, m_ldf32(m, xf_va + 0x18u) + rz);
}

ACNH_HOT void hle_game_02f46ec0(Cpu *c) {
    t38_xf_transform_pt_impl(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

// 3. 0x02f539c0 (137 insns): stereographic swing-direction builder
static ACNH_HOT uint32_t t38_aim_vec_02f539c0(Cpu *c, float out_v[3], const float ang[2],
                                     uint32_t ax0_va, uint32_t ax1_va, uint32_t ax2_va) {
    const uint8_t *m = c->mem;
    float t0 = tanf(ang[0] * 0.5f);
    float t1 = tanf(ang[1] * 0.5f);

    float lim    = m_ldf32(m, 0x039d5e58u); // 1e7f
    float abs_t0 = (t0 < 0.0f) ? arm_fneg_f32(t0) : t0;
    float abs_t1 = (t1 < 0.0f) ? arm_fneg_f32(t1) : t1;

    float a0x = m_ldf32(m, ax0_va + 0u);
    float a0y = m_ldf32(m, ax0_va + 4u);
    float a0z = m_ldf32(m, ax0_va + 8u);

    float vx, vy, vz;
    if (abs_t0 > lim || abs_t1 > lim) {
        vx = arm_fneg_f32(a0x);
        vy = arm_fneg_f32(a0y);
        vz = arm_fneg_f32(a0z);
    } else {
        float denom = ((t0 * t0) + (t1 * t1)) + 1.0f;
        float k     = 2.0f / denom;
        float km1   = k + -1.0f;
        float kt1   = t1 * k;
        float kt0   = t0 * k;
        float b0x   = m_ldf32(m, ax1_va + 0u);
        float b0y   = m_ldf32(m, ax1_va + 4u);
        float b0z   = m_ldf32(m, ax1_va + 8u);
        float c0x   = m_ldf32(m, ax2_va + 0u);
        float c0y   = m_ldf32(m, ax2_va + 4u);
        float c0z   = m_ldf32(m, ax2_va + 8u);

        vx = ((km1 * a0x) + (kt1 * b0x)) - (c0x * kt0);
        vy = ((km1 * a0y) + (kt1 * b0y)) - (c0y * kt0);
        vz = ((km1 * a0z) + (kt1 * b0z)) - (c0z * kt0);
    }

    uint32_t ux = f32_to_u32(vx);
    uint32_t uy = f32_to_u32(vy);
    uint32_t uz = f32_to_u32(vz);
    if ((ux & 0x7fffffffu) > 0x7f800000u ||
        (uy & 0x7fffffffu) > 0x7f800000u ||
        (uz & 0x7fffffffu) >= 0x7f800001u) {
        out_v[0] = arm_fneg_f32(a0x);
        out_v[1] = arm_fneg_f32(a0y);
        out_v[2] = arm_fneg_f32(a0z);
        return 0u;
    }

    float len = arm_fsqrt_f32(c, ((vx * vx) + (vy * vy)) + (vz * vz));
    if (len > 0.0f) {
        float inv = 1.0f / len;
        vx = vx * inv;
        vy = vy * inv;
        vz = vz * inv;
    } else if (len == 0.0f) {
        out_v[0] = a0x;
        out_v[1] = a0y;
        out_v[2] = a0z;
        return 0u;
    }
    out_v[0] = vx;
    out_v[1] = vy;
    out_v[2] = vz;
    return 1u;
}

ACNH_HOT void hle_game_02f539c0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t out_v = (uint32_t)c->x[0];
    uint32_t ang_p = (uint32_t)c->x[1];
    float ang[2]   = { m_ldf32(m, ang_p + 0u), m_ldf32(m, ang_p + 4u) };
    float res[3];
    uint32_t ok = t38_aim_vec_02f539c0(c, res, ang,
                                       (uint32_t)c->x[2], (uint32_t)c->x[3], (uint32_t)c->x[4]);
    m_stf32(m, out_v + 0u, res[0]);
    m_stf32(m, out_v + 4u, res[1]);
    m_stf32(m, out_v + 8u, res[2]);
    c->x[0] = (uint64_t)ok;
}

// 4. 0x02f59530 (117 insns): swing-twist aim quaternion builder
static ACNH_HOT uint32_t t38_aim_quat_02f59530(Cpu *c, float q_out[4], const float ang[3],
                                      uint32_t ax0_va, uint32_t ax1_va, uint32_t ax2_va) {
    const uint8_t *m = c->mem;
    float aim[3];
    t38_aim_vec_02f539c0(c, aim, ang, ax0_va, ax1_va, ax2_va);

    float s5  = m_ldf32(m, ax0_va + 0u);
    float s2  = m_ldf32(m, ax0_va + 4u);
    float s1  = m_ldf32(m, ax0_va + 8u);
    float s7  = aim[0], s3 = aim[1], s4 = aim[2];

    float dp1 = ((((s2 * s3) + (s7 * s5)) + (s4 * s1)) + 1.0f);
    float eps = m_ldf32(m, 0x039d6188u); // 1.1920929e-6f
    // 0x02f59594: fcmp s6, s16; b.ls #0x2f596d0 -> taken iff dp1 <= eps (false on NaN!)
    if (dp1 <= eps) {
        q_out[0] = 0.0f;
        q_out[1] = 0.0f;
        q_out[2] = 0.0f;
        q_out[3] = 1.0f; // s0 == 1.0f from 0x02f59584!
        return 0u;
    }

    float s8  = (s3 * s5) - (s2 * s7);
    float s9  = (s1 * s7) - (s4 * s5);
    float s10 = (s2 * s4) - (s1 * s3);

    float sr  = arm_fsqrt_f32(c, dp1 + dp1);
    float sw  = sr * 0.5f;
    float inv = 1.0f / sr;

    float    idx_f  = ang[2] * m_ldf32(m, 0x039d6184u);
    int64_t  idx64  = arm_fcvtzs_i64(idx_f);
    uint32_t frac_u = ((uint32_t)idx64 >> 1) & 0x00ffffffu;
    uint32_t tab_i  = (uint32_t)(((uint64_t)idx64 >> 25) & 0x7full);
    float    frac   = (float)frac_u * m_ldf32(m, 0x039d5c7cu);
    uint32_t sc_tbl = m_ldp32(m, 0x042d1428u) + (tab_i << 4);
    float    sn     = m_ldf32(m, sc_tbl + 0x00u) + (m_ldf32(m, sc_tbl + 0x04u) * frac);
    float    cs     = m_ldf32(m, sc_tbl + 0x08u) + (m_ldf32(m, sc_tbl + 0x0cu) * frac);

    float t4 = m_ldf32(m, ax0_va + 0u) * sn;
    float t5 = m_ldf32(m, ax0_va + 4u) * sn;
    float t6 = m_ldf32(m, ax0_va + 8u) * sn;
    float qx = s10 * inv;
    float qy = s9  * inv;
    float qz = s8  * inv;

    float ow = (((sw * cs) - (qx * t4)) - (qy * t5)) - (qz * t6);
    float ox = ((qy * t6) + ((qx * cs) + (sw * t4))) - (qz * t5);
    float oy = (qz * t4) + ((qy * cs) + ((sw * t5) - (qx * t6)));
    float oz = (qz * cs) + (((qx * t5) + (sw * t6)) - (qy * t4));

    q_out[0] = ox;
    q_out[1] = oy;
    q_out[2] = oz;
    q_out[3] = ow;
    return 1u;
}

ACNH_HOT void hle_game_02f59530(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t out_q = (uint32_t)c->x[0];
    uint32_t ang_p = (uint32_t)c->x[1];
    float ang[3]   = { m_ldf32(m, ang_p + 0u), m_ldf32(m, ang_p + 4u), m_ldf32(m, ang_p + 8u) };
    float q[4];
    uint32_t ok = t38_aim_quat_02f59530(c, q, ang,
                                        (uint32_t)c->x[2], (uint32_t)c->x[3], (uint32_t)c->x[4]);
    m_stf32(m, out_q + 0u,  q[0]);
    m_stf32(m, out_q + 4u,  q[1]);
    m_stf32(m, out_q + 8u,  q[2]);
    m_stf32(m, out_q + 12u, q[3]);
    c->x[0] = (uint64_t)ok;
}

// 5 & 6. 0x02f537b0 & 0x02f53bf0 (131 insns each, identical): stereographic capsule containment
static ACNH_HOT uint32_t t38_stereo_capsule_contains(const uint8_t *m, float ang0, float ang1,
                                            float s12_in, float s13_in,
                                            float s9_in, float s11_in) {
    float s8  = tanf(ang1 * 0.5f);
    float s10 = tanf(ang0 * 0.5f);
    float lim = m_ldf32(m, 0x039d5e58u); // 1e7f
    if (((s8  < 0.0f) ? arm_fneg_f32(s8)  : s8)  > lim) return 0u;
    if (((s10 < 0.0f) ? arm_fneg_f32(s10) : s10) > lim) return 0u;

    float s9  = tanf(s9_in  * 0.5f);
    float s11 = tanf(s11_in * 0.5f);
    float s12 = tanf(s12_in * 0.5f);
    float s0  = tanf(s13_in * 0.5f);
    if (((s12 < 0.0f) ? arm_fneg_f32(s12) : s12) > lim) return 0u;
    if (((s0  < 0.0f) ? arm_fneg_f32(s0)  : s0)  > lim) return 0u;
    if (((s9  < 0.0f) ? arm_fneg_f32(s9)  : s9)  > lim) return 0u;
    if (((s11 < 0.0f) ? arm_fneg_f32(s11) : s11) > lim) return 0u;

    float s1 = s11 - s9;
    float s2 = s0  - s12;
    float p_major, p_minor, lo_maj, hi_maj, lo_min, hi_min, span_min;
    if (s1 > s2) {
        span_min = s2;
        lo_maj   = s9;
        hi_maj   = s11;
        lo_min   = s12;
        hi_min   = s0;
        p_major  = s8;
        p_minor  = s10;
    } else if (!(s1 < s2)) {
        // s1 == s2 (or unordered: b.le taken, b.pl taken): circle test
        float cy = (s9 + s11) * 0.5f;
        float cx = (s12 + s0) * 0.5f;
        float dy = s8  - cy;
        float dx = s10 - cx;
        float r  = s1 * 0.5f;
        float r2 = r * r;
        float d2 = (dy * dy) + (dx * dx);
        return (d2 <= r2) ? 1u : 0u;
    } else {
        span_min = s1;
        lo_maj   = s12;
        hi_maj   = s0;
        lo_min   = s9;
        hi_min   = s11;
        p_major  = s10;
        p_minor  = s8;
    }

    float r  = span_min * 0.5f;
    float c0 = lo_maj + r;
    float c1 = hi_maj - r;
    // Exact ARM64 b.hi (`!(a <= b)`) / b.ls (`a <= b`) checks
    if ((p_minor <= hi_min) && (lo_min <= p_minor) && (c0 <= p_major) && (p_major <= c1)) {
        return 1u;
    }
    float mid_min = (lo_min + hi_min) * -0.5f;
    float r2      = r * r;
    float d0      = p_major - c0;
    float dm      = p_minor + mid_min;
    float dm2     = dm * dm;
    if ((dm2 + (d0 * d0)) <= r2) {
        return 1u;
    }
    float d1 = p_major - c1;
    return ((dm2 + (d1 * d1)) <= r2) ? 1u : 0u;
}

ACNH_HOT void hle_game_02f537b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t ang_p   = (uint32_t)c->x[0];
    uint32_t ok = t38_stereo_capsule_contains(
        m, m_ldf32(m, ang_p + 0u), m_ldf32(m, ang_p + 4u),
        v_get_f32(c, 0u), v_get_f32(c, 1u), v_get_f32(c, 2u), v_get_f32(c, 3u));
    c->x[0] = (uint64_t)ok;
}

ACNH_HOT void hle_game_02f53bf0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t ang_p   = (uint32_t)c->x[0];
    uint32_t ok = t38_stereo_capsule_contains(
        m, m_ldf32(m, ang_p + 0u), m_ldf32(m, ang_p + 4u),
        v_get_f32(c, 0u), v_get_f32(c, 1u), v_get_f32(c, 2u), v_get_f32(c, 3u));
    c->x[0] = (uint64_t)ok;
}

// 9. 0x02f59d40 (243 insns): stereographic circle nearest-point projection
static ACNH_HOT float t38_project_stereo_circle_02f59d40(Cpu *c, float out_ang[2], const float target_dir[3],
                                                float s0_in, float s1_in,
                                                float s9_in, float s8_in, float s10_in) {
    const uint8_t *m = c->mem;
    float eps_p = m_ldf32(m, 0x039d6484u); // +1.1920929e-7f
    float eps_n = m_ldf32(m, 0x039d6400u); // -1.1920929e-7f

    float cand0[2] = { 0.0f, 0.0f };
    float cand1[2] = { 0.0f, 0.0f };
    float s9 = s9_in, s8 = s8_in;

    float det = (s1_in * s9_in) - (s0_in * s8_in);
    det = det + det;

    if ((!(det <= eps_p)) || (det < eps_n)) {
        float c_sq = ((s9 * s9) + (s8 * s8)) - (s10_in * s10_in);
        float p_sq = ((s0_in * s0_in) + (s1_in * s1_in)) + -1.0f;
        float k4   = c_sq + -1.0f;
        float mx   = arm_fneg_f32((p_sq * s8) - (k4 * s1_in)) / det;
        float my   = ((p_sq * s9) - (k4 * s0_in)) / det;
        float dy   = my - s8;
        float dx   = mx - s9;
        float d2   = (dx * dx) + (dy * dy);
        float rad  = arm_fsqrt_f32(c, arm_fmax_f32(d2 - (s10_in * s10_in), 0.0f));

        float a1   = dy * s10_in;
        float a15  = dx * s10_in;
        float a13  = dy * rad;
        float a2   = dx * rad;

        float x0   = (((a15 - a13) * s10_in) / d2) + s9;
        float y0   = (((a1  + a2 ) * s10_in) / d2) + s8;
        cand0[0]   = atanf(x0); cand0[0] = cand0[0] + cand0[0];
        cand0[1]   = atanf(y0); cand0[1] = cand0[1] + cand0[1];

        s9         = (((a15 + a13) * s10_in) / d2) + s9;
        s8         = (((a1  - a2 ) * s10_in) / d2) + s8;
    } else {
        float dx = s0_in - s9;
        float dy = s1_in - s8;
        float d  = arm_fsqrt_f32(c, (dx * dx) + (dy * dy));
        if ((!(d <= eps_p)) || (d < eps_n)) {
            float sx = (dx * s10_in) / d;
            float sy = (dy * s10_in) / d;
            float t0 = atanf(sx + s9); cand0[0] = t0 + t0;
            float t1 = atanf(sy + s8); cand0[1] = t1 + t1;
            s9 = s9 - sx;
            s8 = s8 - sy;
        } else {
            float t0 = atanf(s9); cand0[0] = t0 + t0;
            float t1 = atanf(s8); cand0[1] = t1 + t1;
        }
    }

    float r0 = atanf(s9); cand1[0] = r0 + r0;
    float r1 = atanf(s8); cand1[1] = r1 + r1;

    uint32_t ax0 = m_ldp32(m, 0x042d4a50u);
    uint32_t ax1 = m_ldp32(m, 0x042e5f18u);
    uint32_t ax2 = m_ldp32(m, 0x042d5cb8u);
    float v0[3], v1[3];
    t38_aim_vec_02f539c0(c, v0, cand0, ax0, ax1, ax2);
    t38_aim_vec_02f539c0(c, v1, cand1, ax0, ax1, ax2);

    float tx = target_dir[0], ty = target_dir[1], tz = target_dir[2];

    float dot0 = ((tx * v0[0]) + (ty * v0[1])) + (tz * v0[2]);
    float c0x  = (ty * v0[2]) - (v0[1] * tz);
    float c0y  = (v0[0] * tz) - (tx * v0[2]);
    float c0z  = (tx * v0[1]) - (v0[0] * ty);
    float cr0  = arm_fsqrt_f32(c, (c0z * c0z) + ((c0x * c0x) + (c0y * c0y)));
    float ang0 = atan2f(cr0, dot0);

    float dot1 = ((tx * v1[0]) + (ty * v1[1])) + (tz * v1[2]);
    float c1x  = (ty * v1[2]) - (v1[1] * tz);
    float c1y  = (v1[0] * tz) - (tx * v1[2]);
    float c1z  = (tx * v1[1]) - (v1[0] * ty);
    float cr1  = arm_fsqrt_f32(c, (c1z * c1z) + ((c1x * c1x) + (c1y * c1y)));
    float ang1 = atan2f(cr1, dot1);

    if (ang0 < ang1) {
        out_ang[0] = cand0[0];
        out_ang[1] = cand0[1];
        return ang0;
    }
    out_ang[0] = cand1[0];
    out_ang[1] = cand1[1];
    return ang1;
}

ACNH_HOT void hle_game_02f59d40(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t out_p  = (uint32_t)c->x[0];
    uint32_t tdir_p = (uint32_t)c->x[1];
    float tdir[3]   = { m_ldf32(m, tdir_p + 0u), m_ldf32(m, tdir_p + 4u), m_ldf32(m, tdir_p + 8u) };
    float res[2];
    float best = t38_project_stereo_circle_02f59d40(
        c, res, tdir,
        v_get_f32(c, 0u), v_get_f32(c, 1u),
        v_get_f32(c, 2u), v_get_f32(c, 3u), v_get_f32(c, 4u));
    m_stf32(m, out_p + 0u, res[0]);
    m_stf32(m, out_p + 4u, res[1]);
    v_setf32_zero_hi(c, 0u, best);
}

// 8. 0x02f59710 (382 insns): stereographic capsule boundary clamp (6x tanf + 5x atanf!)
static ACNH_HOT uint32_t t38_clamp_stereo_capsule_02f59710(Cpu *c, uint32_t out0_va, uint32_t out1_va,
                                                  uint32_t state_va,
                                                  float s0_in, float s1_in, float s2_hyst,
                                                  float s3_lo_y, float s4_hi_y,
                                                  float s5_lo_x, float s6_hi_x) {
    uint8_t *m = c->mem;
    float s8 = tanf(s0_in * 0.5f);
    float s9 = tanf(s1_in * 0.5f);
    float lim = m_ldf32(m, 0x039d5e58u); // 1e7f
    if ((((s8 < 0.0f) ? arm_fneg_f32(s8) : s8) > lim) ||
        (((s9 < 0.0f) ? arm_fneg_f32(s9) : s9) > lim)) {
        m_st32(m, out0_va, 0x40490fdbu);
        m_st32(m, out1_va, 0x40490fdbu);
        return 0u;
    }

    float s11 = tanf(s3_lo_y * 0.5f);
    float s12 = tanf(s4_hi_y * 0.5f);
    float s13 = tanf(s5_lo_x * 0.5f);
    float s14 = tanf(s6_hi_x * 0.5f);
    if ((((s13 < 0.0f) ? arm_fneg_f32(s13) : s13) > lim) ||
        (((s14 < 0.0f) ? arm_fneg_f32(s14) : s14) > lim) ||
        (((s11 < 0.0f) ? arm_fneg_f32(s11) : s11) > lim) ||
        (((s12 < 0.0f) ? arm_fneg_f32(s12) : s12) > lim)) {
        return 0u;
    }

    float in_ang[2] = { s0_in, s1_in };
    float tdir[3];
    t38_aim_vec_02f539c0(c, tdir, in_ang,
                         m_ldp32(m, 0x042d4a50u), m_ldp32(m, 0x042e5f18u), m_ldp32(m, 0x042d5cb8u));

    float span_x = s14 - s13;
    float span_y = s12 - s11;
    float eps_p  = m_ldf32(m, 0x039d6484u); // +1.1920929e-7f
    float eps_n  = m_ldf32(m, 0x039d6400u); // -1.1920929e-7f
    float diff   = span_y - span_x;

    // Equal-span circle case: !(diff > eps_p) && !(diff < eps_n)
    if ((diff <= eps_p) && (!(diff < eps_n))) {
        float cx = (s13 + s14) * 0.5f;
        float cy = (s11 + s12) * 0.5f;
        float r  = span_x * 0.5f;
        float res[2];
        t38_project_stereo_circle_02f59d40(c, res, tdir, s8, s9, cx, cy, r);
        m_stf32(m, out0_va, res[0]);
        m_stf32(m, out1_va, res[1]);
        m_st32(m, state_va, 1u);
        return 1u;
    }

    if (span_y > span_x) {
        // Major axis = Y (s11..s12), Minor axis = X (s13..s14)
        float r  = span_x * 0.5f;
        float c0 = s11 + r;
        float c1 = s12 - r;

        if ((!(s9 <= eps_p)) || (s9 < eps_n)) {
            // Non-zero s9: line intersection with X=s13 or X=s14
            float edge = (s8 <= s13) ? s13 : s14;
            if ((s8 <= s13) || (!(s8 < s14))) {
                float num = ((((s8 * s8) + (s9 * s9)) + (s8 * (edge * -2.0f))) + -1.0f);
                float y_h = num / (s9 + s9);
                float sq  = arm_fsqrt_f32(c, ((edge * edge) + (y_h * y_h)) + 1.0f);
                float sgn = (s9 >= 0.0f) ? 1.0f : -1.0f;
                float y_i = y_h + (sgn * sq);
                // fcmp y_i, c0; fccmp y_i, c1, #2, ge; b.ls #0x2f59cac
                if ((y_i >= c0) && (y_i <= c1)) {
                    float a0 = atanf(edge);
                    float a1 = atanf(y_i);
                    m_stf32(m, out0_va, a0 + a0);
                    m_stf32(m, out1_va, a1 + a1);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
        } else {
            // s9 ~ 0
            if (s8 <= s13) {
                if ((s8 * (s8 - (s13 + s13))) <= 1.0f) {
                    float a0 = atanf(s13);
                    m_stf32(m, out0_va, a0 + a0);
                    m_st32(m, out1_va, 0u);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
            if (!(s8 < s14)) {
                if ((s8 * (s8 - (s14 + s14))) <= 1.0f) {
                    float a0 = atanf(s14);
                    m_stf32(m, out0_va, a0 + a0);
                    m_st32(m, out1_va, 0u);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
        }
        // Project onto both endcap circles at (cx, c0) and (cx, c1)
        float cx = (s13 + s14) * 0.5f;
        float r0[2], r1[2];
        float d0 = t38_project_stereo_circle_02f59d40(c, r0, tdir, s8, s9, cx, c0, r);
        float d1 = t38_project_stereo_circle_02f59d40(c, r1, tdir, s8, s9, cx, c1, r);
        if (d0 < d1) {
            m_stf32(m, out0_va, r0[0]);
            m_stf32(m, out1_va, r0[1]);
            m_st32(m, state_va, 4u);
        } else {
            m_stf32(m, out0_va, r1[0]);
            m_stf32(m, out1_va, r1[1]);
            m_st32(m, state_va, 3u);
        }
        return 1u;
    } else {
        // Major axis = X (s13..s14), Minor axis = Y (s11..s12)
        float r  = span_y * 0.5f;
        float c0 = s13 + r;
        float c1 = s14 - r;

        if ((!(s8 <= eps_p)) || (s8 < eps_n)) {
            float edge = (s9 <= s11) ? s11 : s12;
            if ((s9 <= s11) || (!(s9 < s12))) {
                float num = ((((s8 * s8) + (s9 * s9)) + (s9 * (edge * -2.0f))) + -1.0f);
                float x_h = num / (s8 + s8);
                float sq  = arm_fsqrt_f32(c, ((edge * edge) + (x_h * x_h)) + 1.0f);
                float sgn = (s8 >= 0.0f) ? 1.0f : -1.0f;
                float x_i = x_h + (sgn * sq);
                if ((x_i >= c0) && (x_i <= c1)) {
                    float a0 = atanf(x_i);
                    float a1 = atanf(edge);
                    m_stf32(m, out0_va, a0 + a0);
                    m_stf32(m, out1_va, a1 + a1);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
        } else {
            if (s9 <= s11) {
                if ((s9 * (s9 - (s11 + s11))) <= 1.0f) {
                    float a1 = atanf(s11);
                    m_st32(m, out0_va, 0u);
                    m_stf32(m, out1_va, a1 + a1);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
            if (!(s9 < s12)) {
                if ((s9 * (s9 - (s12 + s12))) <= 1.0f) {
                    float a1 = atanf(s12);
                    m_st32(m, out0_va, 0u);
                    m_stf32(m, out1_va, a1 + a1);
                    m_st32(m, state_va, 2u);
                    return 1u;
                }
            }
        }
        // Project onto both endcap circles at (c0, cy) and (c1, cy) with state hysteresis
        float cy = (s11 + s12) * 0.5f;
        float r0[2], r1[2];
        float d0 = t38_project_stereo_circle_02f59d40(c, r0, tdir, s8, s9, c0, cy, r);
        float d1 = t38_project_stereo_circle_02f59d40(c, r1, tdir, s8, s9, c1, cy, r);
        uint32_t prev_st = m_ld32(m, state_va);
        uint32_t pick_0;
        if (d0 < d1) {
            if ((d0 + s2_hyst) < d1) {
                pick_0 = 1u;
            } else {
                pick_0 = (prev_st == 5u) ? 0u : 1u;
            }
        } else {
            if (prev_st == 6u) {
                pick_0 = ((d1 + s2_hyst) < d0) ? 0u : 1u;
            } else {
                pick_0 = 0u;
            }
        }
        if (pick_0 != 0u) {
            m_stf32(m, out0_va, r0[0]);
            m_stf32(m, out1_va, r0[1]);
            m_st32(m, state_va, 6u);
        } else {
            m_stf32(m, out0_va, r1[0]);
            m_stf32(m, out1_va, r1[1]);
            m_st32(m, state_va, 5u);
        }
        return 1u;
    }
}

ACNH_HOT void hle_game_02f59710(Cpu *c) {
    uint32_t ok = t38_clamp_stereo_capsule_02f59710(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2],
        v_get_f32(c, 0u), v_get_f32(c, 1u), v_get_f32(c, 2u),
        v_get_f32(c, 3u), v_get_f32(c, 4u), v_get_f32(c, 5u), v_get_f32(c, 6u));
    c->x[0] = (uint64_t)ok;
}

// 7. 0x02f59d10 (10 insns): thunk -> 0x02f59710
ACNH_HOT void hle_game_02f59d10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t out_va  = (uint32_t)c->x[0];
    uint32_t in_va   = (uint32_t)c->x[1];
    uint32_t ok = t38_clamp_stereo_capsule_02f59710(
        c, out_va, out_va + 4u, (uint32_t)c->x[2],
        m_ldf32(m, in_va + 0u), m_ldf32(m, in_va + 4u),
        v_get_f32(c, 0u), v_get_f32(c, 1u), v_get_f32(c, 2u),
        v_get_f32(c, 3u), v_get_f32(c, 4u));
    c->x[0] = (uint64_t)ok;
}

// ============================================================================
// Group B: Phive SpringBone Solver & Model Helpers (13 PCs)
// ============================================================================

// 10. 0x02f56640 (3 insns): PhiveModel::getWorldMtxPtr
ACNH_HOT void hle_game_02f56640(Cpu *c) {
    const uint8_t *m = c->mem;
    c->x[0] = m_ld64(m, (uint32_t)c->x[0] + 0x28u) + 0x238ull;
}

// 11. 0x02f56a30 (205 insns): PhiveModel::getRestBoneXf(model, out_xf, bone_idx)
static ACNH_HOT void t38_get_rest_bone_xf_02f56a30(Cpu *c, uint32_t model_va, uint32_t out_va, int32_t bone_idx) {
    uint8_t *m   = c->mem;
    uint32_t x8  = m_ldp32(m, model_va + 0x28u);
    int32_t  x9  = (int16_t)m_ld16(m, model_va + 0x30u);
    uint32_t x8b = m_ldp32(m, x8 + 0x38u);
    uint32_t x8c = m_ldp32(m, x8b + (uint32_t)((int64_t)x9 << 3));
    uint64_t x21 = m_ld64(m, x8c);

    uint32_t guard_va = m_ldp32(m, 0x042e8440u);
    if (__builtin_expect((t38_ldarb(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t38_call(c, 0x0320e3e0ull, 0x02f56d38ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t rtti_src = m_ld64(m, 0x042e8450u) + 0x10ull;
            uint32_t rtti_dst = m_ldp32(m, 0x042e8448u);
            m_st64(m, rtti_dst, rtti_src);
            c->x[0] = (uint64_t)guard_va;
            t38_call(c, 0x0320e3f0ull, 0x02f56d60ull);
        }
    }

    uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)x21));
    c->x[0] = x21;
    c->x[1] = m_ld64(m, 0x042e8448u);
    t38_call(c, vfn0, 0x02f56a8cull);

    uint32_t obj   = ((c->x[0] & 1ull) != 0ull) ? (uint32_t)x21 : 0u;
    uint32_t skel  = m_ldp32(m, m_ldp32(m, obj + 0x110u));
    uint32_t cap   = m_ld32(m, model_va + 0x08u);
    uint32_t map_p = m_ldp32(m, model_va + 0x10u);
    int64_t  midx  = (cap > (uint32_t)bone_idx) ? (int64_t)bone_idx : 0LL;
    int32_t  bidx  = (int16_t)m_ld16(m, map_p + (uint32_t)(midx << 1));
    uint32_t bone  = m_ldp32(m, skel + 0x10u) + (uint32_t)((int64_t)bidx * 0x60LL);

    float __attribute__((aligned(16))) eul[4];
    {
        t38_u32a *eu = (t38_u32a *)eul;
        const uint8_t *bs = m + bone + 0x44u;
        eu[0] = le_ld32(bs + 0u);
        eu[1] = le_ld32(bs + 4u);
        eu[2] = le_ld32(bs + 8u);
        eu[3] = 0u;
    }
    float c_inv2pi = m_ldf32(m, m_ldp32(m, 0x04317868u));
    float c_2pi    = m_ldf32(m, m_ldp32(m, 0x04317870u));
    float c_hpi    = m_ldf32(m, m_ldp32(m, 0x04317878u));
    float c_pi     = m_ldf32(m, m_ldp32(m, 0x04317890u));
    float neg_hpi  = arm_fneg_f32(c_hpi);
    float neg_pi   = arm_fneg_f32(c_pi);

    uint32_t p_sin = m_ldp32(m, 0x04317880u);
    float sc0 = m_ldf32(m, p_sin + 0x00u);
    float sc1 = m_ldf32(m, p_sin + 0x04u);
    float sc2 = arm_fneg_f32(m_ldf32(m, p_sin + 0x08u));
    float sc3 = m_ldf32(m, p_sin + 0x0cu);
    float sc4 = arm_fneg_f32(m_ldf32(m, p_sin + 0x10u));

    uint32_t p_cos = m_ldp32(m, 0x04317888u);
    float cc0 = m_ldf32(m, p_cos + 0x00u);
    float cc1 = m_ldf32(m, p_cos + 0x04u);
    float cc2 = arm_fneg_f32(m_ldf32(m, p_cos + 0x08u));
    float cc3 = m_ldf32(m, p_cos + 0x0cu);
    float cc4 = arm_fneg_f32(m_ldf32(m, p_cos + 0x10u));

#ifdef __WIIU__
    float __attribute__((aligned(16))) r2_v[4];
    float __attribute__((aligned(16))) sgn_v[4];
    float __attribute__((aligned(16))) sn[4];
    float __attribute__((aligned(16))) cs[4];
    for (uint32_t k = 0u; k < 3u; k++) {
        float a   = eul[k];
        float t   = a * c_inv2pi;
        float h   = (t >= 0.0f) ? 0.5f : -0.5f;
        float n   = (float)arm_fcvtzs_i32(t + h);
        float r   = fmaf(-n, c_2pi, a);
        int   gt  = (r > c_hpi);
        float r1  = gt ? (c_pi - r) : r;
        int   lt  = (neg_hpi > r1);
        r2_v[k]   = lt ? (neg_pi - r1) : r1;
        sgn_v[k]  = (gt || lt) ? -1.0f : 1.0f;
    }
    r2_v[3]  = 0.0f;
    sgn_v[3] = 1.0f;
    {
        float __attribute__((aligned(16))) poly_c[22] = {
            sc0, sc0, sc1, sc1, sc2, sc2, sc3, sc3, sc4, sc4,
            cc0, cc0, cc1, cc1, cc2, cc2, cc3, cc3, cc4, cc4,
            1.0f, 1.0f
        };
        double rA, rB, sqA, sqB, pA, pB, c0, c1, c2, c3, c4, v1;
        __asm__ volatile(
            "psq_l   %[rA],  0(%[rp]), 0, 0\n\t"
            "psq_l   %[rB],  8(%[rp]), 0, 0\n\t"
            "ps_mul  %[sqA], %[rA], %[rA]\n\t"
            "ps_mul  %[sqB], %[rB], %[rB]\n\t"
            "psq_l   %[c0],  0(%[cp]), 0, 0\n\t"
            "psq_l   %[c1],  8(%[cp]), 0, 0\n\t"
            "psq_l   %[c2], 16(%[cp]), 0, 0\n\t"
            "psq_l   %[c3], 24(%[cp]), 0, 0\n\t"
            "psq_l   %[c4], 32(%[cp]), 0, 0\n\t"
            "psq_l   %[v1], 80(%[cp]), 0, 0\n\t"
            // Interleaved 3-angle sin Horner FMA: fmaf(-x2, sc0, sc1) ...
            "ps_neg  %[pA],  %[sqA]\n\t"
            "ps_neg  %[pB],  %[sqB]\n\t"
            "ps_madd %[pA],  %[pA],  %[c0], %[c1]\n\t"
            "ps_madd %[pB],  %[pB],  %[c0], %[c1]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c2]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c2]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c3]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c3]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c4]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c4]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[v1]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[v1]\n\t"
            "ps_mul  %[pA],  %[rA],  %[pA]\n\t"
            "ps_mul  %[pB],  %[rB],  %[pB]\n\t"
            "psq_st  %[pA],  0(%[snp]), 0, 0\n\t"
            "psq_st  %[pB],  8(%[snp]), 0, 0\n\t"
            // Interleaved 3-angle cos Horner FMA: fmaf(-x2, cc0, cc1) ...
            "psq_l   %[rA],  0(%[gp]), 0, 0\n\t"
            "psq_l   %[rB],  8(%[gp]), 0, 0\n\t"
            "psq_l   %[c0], 40(%[cp]), 0, 0\n\t"
            "psq_l   %[c1], 48(%[cp]), 0, 0\n\t"
            "psq_l   %[c2], 56(%[cp]), 0, 0\n\t"
            "psq_l   %[c3], 64(%[cp]), 0, 0\n\t"
            "psq_l   %[c4], 72(%[cp]), 0, 0\n\t"
            "ps_neg  %[pA],  %[sqA]\n\t"
            "ps_neg  %[pB],  %[sqB]\n\t"
            "ps_madd %[pA],  %[pA],  %[c0], %[c1]\n\t"
            "ps_madd %[pB],  %[pB],  %[c0], %[c1]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c2]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c2]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c3]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c3]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[c4]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[c4]\n\t"
            "ps_madd %[pA],  %[sqA], %[pA], %[v1]\n\t"
            "ps_madd %[pB],  %[sqB], %[pB], %[v1]\n\t"
            "ps_mul  %[pA],  %[rA],  %[pA]\n\t"
            "ps_mul  %[pB],  %[rB],  %[pB]\n\t"
            "psq_st  %[pA],  0(%[csp]), 0, 0\n\t"
            "psq_st  %[pB],  8(%[csp]), 0, 0\n\t"
            : [rA] "=&f"(rA), [rB] "=&f"(rB), [sqA] "=&f"(sqA), [sqB] "=&f"(sqB),
              [pA] "=&f"(pA), [pB] "=&f"(pB), [c0] "=&f"(c0), [c1] "=&f"(c1),
              [c2] "=&f"(c2), [c3] "=&f"(c3), [c4] "=&f"(c4), [v1] "=&f"(v1),
              "=m"(sn), "=m"(cs)
            : [rp] "b"(r2_v), [gp] "b"(sgn_v), [cp] "b"(poly_c),
              [snp] "b"(sn), [csp] "b"(cs),
              "m"(r2_v), "m"(sgn_v), "m"(poly_c)
        );
    }

    float sx = sn[0], sy = sn[1], sz = sn[2];
    float cx = cs[0], cy = cs[1], cz = cs[2];

    float __attribute__((aligned(16))) m34[12];
    {
        float __attribute__((aligned(8))) czsz[2] = { cz, sz };
        static const float __attribute__((aligned(8))) k_n1_p1[2] = { -1.0f,  1.0f };
        static const float __attribute__((aligned(8))) k_p1_n1[2] = {  1.0f, -1.0f };
        float __attribute__((aligned(16))) cols[6];
        double v_czsz, v_szcz, v11, t0, t1, s1, s2;
        __asm__ volatile(
            "psq_l      %[v_czsz], 0(%[czp]), 0, 0\n\t"
            "ps_merge10 %[v_szcz], %[v_czsz], %[v_czsz]\n\t"
            "psq_l      %[s1],     0(%[np]), 0, 0\n\t"
            "psq_l      %[s2],     0(%[pn]), 0, 0\n\t"
            "ps_muls0   %[t0],     %[v_czsz], %[cy]\n\t"
            "psq_st     %[t0],     0(%[cp]), 0, 0\n\t"
            "ps_muls0   %[v11],    %[v_czsz], %[sy]\n\t"
            "ps_muls0   %[t0],     %[v_szcz], %[cx]\n\t"
            "ps_mul     %[t0],     %[t0],     %[s1]\n\t"
            "ps_muls0   %[t1],     %[v11],    %[sx]\n\t"
            "ps_add     %[t0],     %[t0],     %[t1]\n\t"
            "psq_st     %[t0],     8(%[cp]), 0, 0\n\t"
            "ps_muls0   %[t0],     %[v_szcz], %[sx]\n\t"
            "ps_mul     %[t0],     %[t0],     %[s2]\n\t"
            "ps_muls0   %[t1],     %[v11],    %[cx]\n\t"
            "ps_add     %[t0],     %[t0],     %[t1]\n\t"
            "psq_st     %[t0],     16(%[cp]), 0, 0\n\t"
            : [v_czsz] "=&f"(v_czsz), [v_szcz] "=&f"(v_szcz), [v11] "=&f"(v11),
              [t0] "=&f"(t0), [t1] "=&f"(t1), [s1] "=&f"(s1), [s2] "=&f"(s2),
              "=m"(cols)
            : [czp] "b"(czsz), [np] "b"(k_n1_p1), [pn] "b"(k_p1_n1), [cp] "b"(cols),
              [sx] "f"(sx), [sy] "f"(sy), [cx] "f"(cx), [cy] "f"(cy),
              "m"(czsz), "m"(k_n1_p1), "m"(k_p1_n1)
        );
        m34[0]  = cols[0];
        m34[1]  = cols[2];
        m34[2]  = cols[4];
        m34[4]  = cols[1];
        m34[5]  = cols[3];
        m34[6]  = cols[5];
        m34[8]  = sy * -1.0f;
        m34[9]  = 0.0f + ((cy * 1.0f) * sx);
        m34[10] = 0.0f + ((cy * 1.0f) * cx);
    }
    uint32_t tx_u = m_ld32(m, bone + 0x54u);
    uint32_t ty_u = m_ld32(m, bone + 0x58u);
    uint32_t tz_u = m_ld32(m, bone + 0x5cu);
    {
        t38_u32a *mu = (t38_u32a *)m34;
        mu[3] = tx_u; mu[7] = ty_u; mu[11] = tz_u;
    }
    float q[4];
    t38_mat34_to_quat_02a3bbb0(c, m34, q);
    {
        const t38_u32a *qu = (const t38_u32a *)q;
        uint8_t *od = m + out_va;
        le_st32(od + 0x00u, qu[0]);
        le_st32(od + 0x04u, qu[1]);
        le_st32(od + 0x08u, qu[2]);
        le_st32(od + 0x0cu, qu[3]);
        le_st32(od + 0x10u, tx_u);
        le_st32(od + 0x14u, ty_u);
        le_st32(od + 0x18u, tz_u);
    }
#else
    float sn[3], cs[3];
    for (uint32_t k = 0u; k < 3u; k++) {
        float a   = eul[k];
        float t   = a * c_inv2pi;
        float h   = (t >= 0.0f) ? 0.5f : -0.5f;
        float n   = (float)arm_fcvtzs_i32(t + h);
        // Exact ARM64 fmls v0.4s, v2.4s, v5.s[0] -> fmaf(-n, c_2pi, a)
        float r   = fmaf(-n, c_2pi, a);
        int   gt  = (r > c_hpi);
        float r1  = gt ? (c_pi - r) : r;
        int   lt  = (neg_hpi > r1);
        float r2  = lt ? (neg_pi - r1) : r1;
        float x2  = r2 * r2;

        // Exact ARM64 Horner fmls/fmla chain (0x02f56bb4..0x02f56c30)
        float sp  = fmaf(-x2, sc0, sc1);
        sp        = fmaf(x2, sp, sc2);
        sp        = fmaf(x2, sp, sc3);
        sp        = fmaf(x2, sp, sc4);
        sp        = fmaf(x2, sp, 1.0f);
        sn[k]     = r2 * sp;

        float cp  = fmaf(-x2, cc0, cc1);
        cp        = fmaf(x2, cp, cc2);
        cp        = fmaf(x2, cp, cc3);
        cp        = fmaf(x2, cp, cc4);
        cp        = fmaf(x2, cp, 1.0f);
        float csg = (gt || lt) ? -1.0f : 1.0f;
        cs[k]     = csg * cp;
    }

    float sx = sn[0], sy = sn[1], sz = sn[2];
    float cx = cs[0], cy = cs[1], cz = cs[2];

    // Exact NEON Euler -> 3x4 row-major matrix (0x02f56c34..0x02f56cdc)
    float m34[12];
    m34[0]  = cz * cy;
    m34[1]  = ((sz * cx) * -1.0f) + ((cz * sy) * sx);
    m34[2]  = ((sz * sx) *  1.0f) + ((cz * sy) * cx);
    m34[3]  = m_ldf32(m, bone + 0x54u);

    m34[4]  = sz * cy;
    m34[5]  = ((cz * cx) *  1.0f) + ((sz * sy) * sx);
    m34[6]  = ((cz * sx) * -1.0f) + ((sz * sy) * cx);
    m34[7]  = m_ldf32(m, bone + 0x58u);

    m34[8]  = sy * -1.0f;
    m34[9]  = 0.0f + ((cy * 1.0f) * sx);
    m34[10] = 0.0f + ((cy * 1.0f) * cx);
    m34[11] = m_ldf32(m, bone + 0x5cu);

    float q[4];
    t38_mat34_to_quat_02a3bbb0(c, m34, q);
    m_stf32(m, out_va + 0x00u, q[0]);
    m_stf32(m, out_va + 0x04u, q[1]);
    m_stf32(m, out_va + 0x08u, q[2]);
    m_stf32(m, out_va + 0x0cu, q[3]);
    m_stf32(m, out_va + 0x10u, m34[3]);
    m_stf32(m, out_va + 0x14u, m34[7]);
    m_stf32(m, out_va + 0x18u, m34[11]);
#endif
}

ACNH_HOT void hle_game_02f56a30(Cpu *c) {
    t38_get_rest_bone_xf_02f56a30(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (int32_t)(uint32_t)c->x[2]);
}

// Shared implementation for 0x02f4fa60 (base offset=0x00) and 0x02f533e0 (range offset=0x40)
static ACNH_HOT void t38_spring_calc_ref_xf(Cpu *c, uint32_t self_va, uint32_t out_va, uint32_t off) {
    uint8_t *m    = c->mem;
    int32_t  idx  = (int32_t)m_ld32(m, self_va + 0x28u);
    uint32_t cap  = m_ld32(m, self_va + 0x90u);
    uint32_t arr  = m_ldp32(m, self_va + 0x98u);
    uint32_t ent  = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x88LL)) : arr;

    // Position field offsets differ slightly between 0x02f4fa60 (pos=+8, q=+0x14)
    // and 0x02f533e0 (q=+0x48, pos=+0x58).
    uint32_t pos_off = (off == 0u) ? 0x08u : 0x58u;
    uint32_t q_off   = (off == 0u) ? 0x14u : 0x48u;

    uint32_t px_u = m_ld32(m, ent + pos_off + 0u);
    uint32_t py_u = m_ld32(m, ent + pos_off + 4u);
    uint32_t pz_u = m_ld32(m, ent + pos_off + 8u);

    int32_t p_b0 = (int16_t)m_ld16(m, ent + off + 0u);
    if (p_b0 != -1) {
        int32_t p_b1 = (int16_t)m_ld16(m, ent + off + 2u);
        if (p_b1 != -1) {
            c->x[0] = m_ld64(m, self_va + 0x18u);
            c->x[1] = (uint64_t)(int64_t)p_b1;
            t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull,
                         (off == 0u) ? 0x02f4fad0ull : 0x02f53450ull);
            uint32_t xf_va = (uint32_t)c->x[0];
            // Exact 0x02f46ec0 on (px, py, pz)
            float s4 = u32_to_f32(px_u), s5 = u32_to_f32(py_u), s2 = u32_to_f32(pz_u);
            float s0 = m_ldf32(m, xf_va + 0u), s1 = m_ldf32(m, xf_va + 4u);
            float s6 = m_ldf32(m, xf_va + 8u), s7 = m_ldf32(m, xf_va + 12u);
            float s3  = ((s1 * s2) - (s6 * s5)) + (s7 * s4);
            float s16 = (s5 * s7) + ((s6 * s4) - (s2 * s0));
            float s17 = (s2 * s7) + ((s5 * s0) - (s1 * s4));
            float t2  = (arm_fneg_f32(s4 * s0) - (s1 * s5)) - (s2 * s6);
            float rx  = ((s1 * s17) + ((s7 * s3) - (s6 * s16))) - (s0 * t2);
            float ry  = (((s6 * s3) + (s7 * s16)) - (s0 * s17)) - (s1 * t2);
            float rz  = ((s7 * s17) + ((s0 * s16) - (s1 * s3))) - (s6 * t2);
            px_u = f32_to_u32(m_ldf32(m, xf_va + 0x10u) + rx);
            py_u = f32_to_u32(m_ldf32(m, xf_va + 0x14u) + ry);
            pz_u = f32_to_u32(m_ldf32(m, xf_va + 0x18u) + rz);
        }
    }

    uint32_t qx_u = m_ld32(m, ent + q_off + 0u);
    uint32_t qy_u = m_ld32(m, ent + q_off + 4u);
    uint32_t qz_u = m_ld32(m, ent + q_off + 8u);
    uint32_t qw_u = m_ld32(m, ent + q_off + 12u);

    int32_t r_b0 = (int16_t)m_ld16(m, ent + off + 4u);
    if (r_b0 != -1) {
        int32_t r_b1 = (int16_t)m_ld16(m, ent + off + 6u);
        if (r_b1 != -1) {
            c->x[0] = m_ld64(m, self_va + 0x18u);
            c->x[1] = (uint64_t)(int64_t)r_b1;
            t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull,
                         (off == 0u) ? 0x02f4fb04ull : 0x02f53484ull);
            uint32_t xf_va = (uint32_t)c->x[0];
            float s1 = u32_to_f32(qx_u), s2 = u32_to_f32(qy_u);
            float s3 = u32_to_f32(qz_u), s0 = u32_to_f32(qw_u);
            float s6 = m_ldf32(m, xf_va + 0u), s7 = m_ldf32(m, xf_va + 4u);
            float s4 = m_ldf32(m, xf_va + 8u), s5 = m_ldf32(m, xf_va + 12u);

            float ow = (((s5 * s0) - (s6 * s1)) - (s7 * s2)) - (s4 * s3);
            float ox = (((s5 * s1) + (s6 * s0)) + (s7 * s3)) - (s4 * s2);
            float oy = (s4 * s1) + ((s7 * s0) + ((s5 * s2) - (s6 * s3)));
            float oz = (s4 * s0) + (((s5 * s3) + (s6 * s2)) - (s7 * s1));
            qx_u = f32_to_u32(ox);
            qy_u = f32_to_u32(oy);
            qz_u = f32_to_u32(oz);
            qw_u = f32_to_u32(ow);
        }
    }

    m_st32(m, out_va + 0x00u, qx_u);
    m_st32(m, out_va + 0x04u, qy_u);
    m_st32(m, out_va + 0x08u, qz_u);
    m_st32(m, out_va + 0x0cu, qw_u);
    m_st32(m, out_va + 0x10u, px_u);
    m_st32(m, out_va + 0x14u, py_u);
    m_st32(m, out_va + 0x18u, pz_u);
}

// 12. 0x02f4fa60 (94 insns): SpringBone::calcBaseWorldXf (indirect return in x8)
ACNH_HOT void hle_game_02f4fa60(Cpu *c) {
    t38_spring_calc_ref_xf(c, (uint32_t)c->x[0], (uint32_t)c->x[8], 0x00u);
}

// 13. 0x02f533e0 (94 insns): SpringBone::calcRangeWorldXf (indirect return in x8)
ACNH_HOT void hle_game_02f533e0(Cpu *c) {
    t38_spring_calc_ref_xf(c, (uint32_t)c->x[0], (uint32_t)c->x[8], 0x40u);
}

// 14. 0x02f51f80 (71 insns): SpringBone::calcRootWorldXf (indirect return in x8)
static ACNH_HOT void t38_calc_root_world_xf_02f51f80(Cpu *c, uint32_t self_va, uint32_t out_va) {
    uint8_t *m = c->mem;
    if (m_ld32(m, self_va + 0x70u) == 0u) {
        t38_xf_identity_mem(m, out_va);
        return;
    }

    T38Xf acc;
    t38_xf_identity_val(m, &acc);

    uint32_t skel_va  = m_ldp32(m, self_va + 0x18u);
    uint32_t model_va = m_ldp32(m, skel_va + 0x08u);
    uint32_t mtx_va   = m_ldp32(m, model_va + 0x28u) + 0x238u; // 0x02f56640

    float m34[12];
    for (uint32_t i = 0u; i < 12u; i++) {
        m34[i] = m_ldf32(m, mtx_va + (i << 2));
    }
    float mq[4];
    t38_mat34_to_quat_02a3bbb0(c, m34, mq);
    T38Xf world_xf = { .qx = mq[0], .qy = mq[1], .qz = mq[2], .qw = mq[3],
                       .tx = m34[3], .ty = m34[7], .tz = m34[11], ._pad = 0.0f };
    t38_xf_compose_02f469c0(&acc, &acc, &world_xf);

    uint32_t b0_va = m_ldp32(m, self_va + 0x78u);
    int32_t  b0_id = (int16_t)m_ld16(m, b0_va + 0x32u);
    c->x[0] = (uint64_t)skel_va;
    c->x[1] = (uint64_t)(int64_t)b0_id;
    t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f5201cull);
    T38Xf bone_xf;
    t38_xf_load(m, (uint32_t)c->x[0], &bone_xf);
    t38_xf_compose_02f469c0(&acc, &acc, &bone_xf);

    int32_t  idx = (int32_t)m_ld32(m, self_va + 0x28u);
    uint32_t cap = m_ld32(m, self_va + 0x90u);
    uint32_t arr = m_ldp32(m, self_va + 0x98u);
    uint32_t ent = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x88LL)) : arr;
    T38Xf off_xf;
    t38_xf_load(m, ent + 0x24u, &off_xf);
    t38_xf_compose_02f469c0(&acc, &acc, &off_xf);

    t38_xf_store(m, out_va, &acc);
}

ACNH_HOT void hle_game_02f51f80(Cpu *c) {
    t38_calc_root_world_xf_02f51f80(c, (uint32_t)c->x[0], (uint32_t)c->x[8]);
}

// 15. 0x02f51df0 (100 insns): SpringBone::calcTargetAngles(self, out_yaw, out_pitch, out_dist)
ACNH_HOT void hle_game_02f51df0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t yaw_va   = (uint32_t)c->x[1];
    uint32_t pitch_va = (uint32_t)c->x[2];
    uint64_t dist_va  = c->x[3];

    uint32_t zvec = m_ldp32(m, 0x042d06b0u);
    uint32_t vx_u = m_ld32(m, zvec + 0u);
    uint32_t vy_u = m_ld32(m, zvec + 4u);
    uint32_t vz_u = m_ld32(m, zvec + 8u);
    float    len  = 0.0f;

    if (m_ld32(m, self_va + 0x70u) != 0u) {
        uint32_t b0_va = m_ldp32(m, self_va + 0x78u);
        if ((int16_t)m_ld16(m, b0_va + 0x30u) != -1 &&
            (int16_t)m_ld16(m, b0_va + 0x32u) != -1) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
            c->sp = (uint64_t)sp_va;

            t38_calc_root_world_xf_02f51f80(c, self_va, sp_va + 0x10u);
            m_st64(m, sp_va + 0x00u, m_ld64(m, self_va + 0x50u));
            m_st32(m, sp_va + 0x08u, m_ld32(m, self_va + 0x58u));

            c->x[0] = (uint64_t)(sp_va + 0x10u);
            c->x[1] = (uint64_t)sp_va;
            c->x[2] = (uint64_t)sp_va;
            t38_call_ext(c, hle_game_02f46fa0, 0x02f46fa0ull, 0x02f51e7cull);

            float lx = m_ldf32(m, sp_va + 0u);
            float ly = m_ldf32(m, sp_va + 4u);
            float lz = m_ldf32(m, sp_va + 8u);
            len = arm_fsqrt_f32(c, ((lx * lx) + (ly * ly)) + (lz * lz));
            if (len > 0.0f) {
                float inv = 1.0f / len;
                vx_u = f32_to_u32(inv * lx);
                vy_u = f32_to_u32(inv * ly);
                vz_u = f32_to_u32(inv * lz);
            } else {
                vx_u = m_ld32(m, sp_va + 0u);
                vy_u = m_ld32(m, sp_va + 4u);
                vz_u = m_ld32(m, sp_va + 8u);
            }
            c->sp = saved_sp;
        }
    }

    if (dist_va != 0ull) {
        m_stf32(m, (uint32_t)dist_va, len);
    }

    float eps_p = m_ldf32(m, 0x039d6484u);
    float eps_n = m_ldf32(m, 0x039d6400u);
    if ((!(len <= eps_p)) || (len < eps_n)) {
        float yaw = arm_fneg_f32(atan2f(u32_to_f32(vx_u), u32_to_f32(vz_u)));
        m_stf32(m, yaw_va, yaw);
        float y = u32_to_f32(vy_u);
        float y_clamped = (y < -1.0f) ? -1.0f : arm_fmin_f32(y, 1.0f);
        m_stf32(m, pitch_va, asinf(y_clamped));
    } else {
        m_st32(m, yaw_va, 0u);
        m_st32(m, pitch_va, 0u);
    }
    c->x[0] = 1ull;
}

// 16. 0x02f53060 (221 insns): SpringBone::calcTwistFromAim(self, ang_vec3)
static ACNH_HOT void t38_calc_twist_02f53060(Cpu *c, uint32_t self_va, uint32_t ang_va) {
    uint8_t *m = c->mem;
    m_st32(m, ang_va + 8u, 0u);

    uint32_t ax0_va = m_ldp32(m, 0x042d4a50u);
    uint32_t ax1_va = m_ldp32(m, 0x042e5f18u);
    uint32_t ax2_va = m_ldp32(m, 0x042d5cb8u);
    float ang[3] = { m_ldf32(m, ang_va + 0u), m_ldf32(m, ang_va + 4u), 0.0f };
    float q[4];
    uint32_t ok = t38_aim_quat_02f59530(c, q, ang, ax0_va, ax1_va, ax2_va);

    float s8, s11, s12, s7, s13, s18;
    float u0, u1, u2;
    if ((ok & 1u) != 0u) {
        float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
        float y2  = qy + qy;
        float w2  = qw + qw;
        float x2  = qx + qx;
        float yy  = qy * y2;
        float yz  = y2 * qz;
        float xx  = qx * x2;
        float xy  = qy * x2;
        float xz  = qz * x2;
        float yw  = qy * w2;
        float z2  = qz + qz;
        float zz  = qz * z2;
        float xw  = qx * w2;
        float zw  = qz * w2;

        s8  = xz + yw;
        float one_m_xx = 1.0f - xx;
        s11 = one_m_xx - zz;
        s12 = yz - xw;
        s7  = yz + xw;
        s13 = one_m_xx - yy;
        s18 = xy - zw;
        u0 = m_ldf32(m, ax1_va + 0u);
        u1 = m_ldf32(m, ax1_va + 4u);
        u2 = m_ldf32(m, ax1_va + 8u);
    } else {
        u0 = m_ldf32(m, ax1_va + 0u);
        u1 = m_ldf32(m, ax1_va + 4u);
        u2 = m_ldf32(m, ax1_va + 8u);
        float c_pos = m_ldf32(m, 0x039d5b8cu); // +8.742278e-8f
        float c_neg = m_ldf32(m, 0x039d5b90u); // -8.742278e-8f
        float u0_2  = u0 + u0;
        float t18   = u2 * c_pos;
        float t17   = u1 * c_pos;
        float t19   = u0 * c_neg;
        float xy    = u1 * u0_2;
        float xx    = u0 * u0_2;
        float xz    = u0_2 * u2;
        float u1_2  = u1 + u1;
        float u2_2  = u2 + u2;
        float yy    = u1 * u1_2;
        float zz    = u2 * u2_2;
        float yz    = u1_2 * u2;

        s12 = yz - t19;
        s8  = xz - t17;
        float one_m_xx = 1.0f - xx;
        s18 = xy + t18;
        s11 = one_m_xx - zz;
        s7  = t19 + yz;
        s13 = one_m_xx - yy;
    }

    float s15 = (s13 * u1) - (s12 * u2);
    float s9  = (s8  * u2) - (s13 * u0);
    float s10 = (s12 * u0) - (s8  * u1);
    float len = arm_fsqrt_f32(c, (s10 * s10) + ((s15 * s15) + (s9 * s9)));

    float r14, r10, r9;
    if (len > 0.0f) {
        float inv = 1.0f / len;
        s15 = s15 * inv;
        s9  = inv * s9;
        s10 = inv * s10;
        r14 = (s12 * s10) - (s13 * s9);
        r10 = (s13 * s15) - (s8  * s10);
        r9  = (s8  * s9)  - (s12 * s15);
    } else if (len == 0.0f) {
        r14 = m_ldf32(m, ax0_va + 0u);
        if (s12 > 0.0f) {
            r14 = arm_fneg_f32(r14);
            r10 = arm_fneg_f32(m_ldf32(m, ax0_va + 4u));
            r9  = arm_fneg_f32(m_ldf32(m, ax0_va + 8u));
        } else {
            r10 = m_ldf32(m, ax0_va + 4u);
            r9  = m_ldf32(m, ax0_va + 8u);
        }
    } else {
        r14 = (s12 * s10) - (s13 * s9);
        r10 = (s13 * s15) - (s8  * s10);
        r9  = (s8  * s9)  - (s12 * s15);
    }

    float c0 = (s11 * r9)  - (s7  * r10);
    float c1 = (s7  * r14) - (s18 * r9);
    float c2 = (s18 * r10) - (s11 * r14);
    float dp = (s13 * c2) + ((s8 * c0) + (s12 * c1));
    float dp_clamped = (dp < -1.0f) ? -1.0f : arm_fmin_f32(dp, 1.0f);
    float twist = asinf(dp_clamped);

    float cos_check = (s7 * r9) + ((s11 * r10) + (s18 * r14));
    if (cos_check < 0.0f) {
        float pi_s = (twist < 0.0f) ? m_ldf32(m, 0x039d4ef4u) : m_ldf32(m, 0x039d4ef0u);
        twist = pi_s - twist;
    }

    float a1      = m_ldf32(m, ang_va + 4u);
    float abs_a1  = (a1 < 0.0f) ? arm_fneg_f32(a1) : a1;
    float inv_hpi = m_ldf32(m, 0x039d5fa0u); // 2/pi
    float norm_a1 = abs_a1 * inv_hpi;

    int32_t  idx = (int32_t)m_ld32(m, self_va + 0x28u);
    uint32_t cap = m_ld32(m, self_va + 0x90u);
    uint32_t arr = m_ldp32(m, self_va + 0x98u);
    uint32_t ent = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x88LL)) : arr;
    uint32_t set = m_ldp32(m, ent + 0x80u);

    float hi = m_ldf32(m, set + 0x2d0u) * inv_hpi;
    float w  = 0.0f;
    if (!(hi <= norm_a1)) {
        float lo = m_ldf32(m, set + 0x2b0u) * inv_hpi;
        if (lo >= norm_a1) {
            w = 1.0f;
        } else {
            float u  = ((norm_a1 - lo) / (hi - lo)) + 0.5f;
            float sn = sinf(u * m_ldf32(m, 0x039d5b98u));
            float v  = (sn * 0.5f) + 0.5f;
            w = (v < 0.0f) ? 0.0f : arm_fmin_f32(v, 1.0f);
        }
    }
    float res = (twist * arm_fmax_f32(w, 0.0f)) + 0.0f;
    m_stf32(m, ang_va + 8u, res);
}

ACNH_HOT void hle_game_02f53060(Cpu *c) {
    t38_calc_twist_02f53060(c, (uint32_t)c->x[0], (uint32_t)c->x[1]);
}

// 17. 0x02f4f840 (135 insns): SpringBone::updateTargetInRange(self, entry, local_target)
static ACNH_HOT void t38_update_target_in_range_02f4f840(Cpu *c, uint32_t self_va,
                                                uint32_t ent_va, uint32_t tgt_va) {
    uint8_t *m   = c->mem;
    uint32_t set = m_ldp32(m, ent_va + 0x80u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    m_st64(m, sp_va + 0x20u, m_ld64(m, tgt_va + 0u));
    m_st32(m, sp_va + 0x28u, m_ld32(m, tgt_va + 8u));
    m_st64(m, sp_va + 0x30u, 0ull); // ang[2]

    t38_spring_calc_ref_xf(c, self_va, sp_va, 0x40u);

    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)(sp_va + 0x20u);
    c->x[2] = (uint64_t)(sp_va + 0x20u);
    t38_call_ext(c, hle_game_02f46fa0, 0x02f46fa0ull, 0x02f4f888ull);

    float vx  = m_ldf32(m, sp_va + 0x20u);
    float vy  = m_ldf32(m, sp_va + 0x24u);
    float vz  = m_ldf32(m, sp_va + 0x28u);
    float len = arm_fsqrt_f32(c, ((vx * vx) + (vy * vy)) + (vz * vz));
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, sp_va + 0x20u, inv * vx);
        m_stf32(m, sp_va + 0x24u, inv * vy);
        m_stf32(m, sp_va + 0x28u, inv * vz);
    }
    if (len == 0.0f) {
        uint16_t fl = m_ld16(m, self_va + 0x60u);
        m_st16(m, self_va + 0x60u, (uint16_t)(fl & ~1u));
        c->sp = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    c->x[1] = 0ull;
    c->x[2] = m_ld64(m, 0x04326b10u);
    c->x[3] = (uint64_t)(sp_va + 0x20u);
    c->x[4] = m_ld64(m, 0x042d4a50u);
    c->x[5] = m_ld64(m, 0x042e5f18u);
    c->x[6] = m_ld64(m, 0x042d5cb8u);
    t38_call_ext(c, hle_game_02f59220, 0x02f59220ull, 0x02f4f948ull);
    if ((c->x[0] & 1ull) == 0ull) {
        m_st64(m, sp_va + 0x30u, 0x40490fdbull);
    }

    float ang0 = m_ldf32(m, sp_va + 0x30u);
    float ang1 = m_ldf32(m, sp_va + 0x34u);
    uint16_t fl = m_ld16(m, self_va + 0x60u);
    float max_d = m_ldf32(m, set + 0x4f0u);
    if ((fl & 1u) != 0u) {
        if ((len > max_d) || (len < m_ldf32(m, set + 0x510u)) ||
            (t38_stereo_capsule_contains(
                 m, ang0, ang1,
                 arm_fneg_f32(m_ldf32(m, set + 0x410u)), m_ldf32(m, set + 0x3f0u),
                 arm_fneg_f32(m_ldf32(m, set + 0x450u)), m_ldf32(m, set + 0x430u)) == 0u)) {
            m_st16(m, self_va + 0x60u, (uint16_t)(fl & ~1u));
        }
    } else {
        float enter_max = max_d - m_ldf32(m, set + 0x530u);
        if (len < enter_max) {
            float enter_min = m_ldf32(m, set + 0x510u) + m_ldf32(m, set + 0x550u);
            if (len > enter_min) {
                if (t38_stereo_capsule_contains(
                        m, ang0, ang1,
                        m_ldf32(m, set + 0x490u) - m_ldf32(m, set + 0x410u),
                        m_ldf32(m, set + 0x3f0u) - m_ldf32(m, set + 0x470u),
                        m_ldf32(m, set + 0x4d0u) - m_ldf32(m, set + 0x450u),
                        m_ldf32(m, set + 0x430u) - m_ldf32(m, set + 0x4b0u)) != 0u) {
                    m_st16(m, self_va + 0x60u, (uint16_t)(fl | 1u));
                }
            }
        }
    }
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02f4f840(Cpu *c) {
    t38_update_target_in_range_02f4f840(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

// 18. 0x02f4e690 (260 insns): SpringBone::switchSetting(self, new_idx)
ACNH_HOT void hle_game_02f4e690(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    int32_t  new_idx = (int32_t)(uint32_t)c->x[1];
    if (new_idx < 0 || (int32_t)m_ld32(m, self_va + 0x30u) <= new_idx) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    t38_spring_calc_ref_xf(c, self_va, sp_va, 0x00u);
    float s9  = m_ldf32(m, sp_va + 0u);
    float s8  = m_ldf32(m, sp_va + 4u);
    float s11 = m_ldf32(m, sp_va + 8u);
    float s10 = m_ldf32(m, sp_va + 12u);

    m_st32(m, self_va + 0x28u, (uint32_t)new_idx);
    t38_spring_calc_ref_xf(c, self_va, sp_va, 0x00u);
    float s1 = m_ldf32(m, sp_va + 0u);
    float s0 = m_ldf32(m, sp_va + 4u);
    float s3 = m_ldf32(m, sp_va + 8u);
    float s2 = m_ldf32(m, sp_va + 12u);
    c->sp = saved_sp;

    float eps = m_ldf32(m, 0x039d6484u);
    float l1  = (s11 * s11) + ((s8 * s8) + ((s9 * s9) + (s10 * s10)));
    float q1w = s10, q1x = s9, q1y = s8, q1z = s11;
    if (l1 > eps) {
        float inv = 1.0f / l1;
        q1w = s10 * inv;
        q1x = s9  * inv;
        q1y = s8  * inv;
        q1z = s11 * inv;
    }

    float l2  = (s3 * s3) + ((s0 * s0) + ((s1 * s1) + (s2 * s2)));
    float q2w = s2, q2x = s1, q2y = s0, q2z = s3;
    if (l2 > eps) {
        float inv = 1.0f / l2;
        q2w = s2 * inv;
        q2x = s1 * inv;
        q2y = s0 * inv;
        q2z = s3 * inv;
    }

    uint32_t n_bones = m_ld32(m, self_va + 0x70u);
    if (n_bones != 0u) {
        uint32_t b_va = m_ldp32(m, self_va + 0x78u);
        float n1x = arm_fneg_f32(q1x), n1y = arm_fneg_f32(q1y), n1z = arm_fneg_f32(q1z);
        float n2x = arm_fneg_f32(q2x), n2y = arm_fneg_f32(q2y), n2z = arm_fneg_f32(q2z);

        for (uint32_t i = 0u; i < n_bones; i++, b_va += 0x40u) {
            float bx = m_ldf32(m, b_va + 0x10u);
            float by = m_ldf32(m, b_va + 0x14u);
            float bz = m_ldf32(m, b_va + 0x18u);
            float bw = m_ldf32(m, b_va + 0x1cu);

            // Step 1: p = old * bone
            float pw = (((s10 * bw) - (s9 * bx)) - (s8 * by)) - (s11 * bz);
            float px = (((s9 * bw) + (s10 * bx)) + (s8 * bz)) - (s11 * by);
            float py = (s11 * bx) + ((s8 * bw) + ((s10 * by) - (s9 * bz)));
            float pz = (s11 * bw) + (((s9 * by) + (s10 * bz)) - (s8 * bx));

            // Step 2: r = p * old_inv (q1w, n1x, n1y, n1z)
            float rw = (((q1w * pw) - (px * n1x)) - (py * n1y)) - (pz * n1z);
            float rx = (((pw * n1x) + (q1w * px)) + (py * n1z)) - (pz * n1y);
            float ry = (pz * n1x) + ((q1w * py) + ((pw * n1y) - (px * n1z)));
            float rz = (q1w * pz) + (((pw * n1z) + (px * n1y)) - (py * n1x));

            // Step 3: t = new_inv * r (q2w, n2x, n2y, n2z) * (rw, rx, ry, rz)
            float tw = (((q2w * rw) - (rx * n2x)) - (ry * n2y)) - (rz * n2z);
            float tx = (((rw * n2x) + (q2w * rx)) + (rz * n2y)) - (ry * n2z);
            float ty = (rx * n2z) + ((rw * n2y) + ((q2w * ry) - (rz * n2x)));
            float tz = (rw * n2z) + (((ry * n2x) + (q2w * rz)) - (rx * n2y));

            // Step 4: o = t * new (tw, tx, ty, tz) * (s2, s1, s0, s3)
            float ow = (((s2 * tw) - (s1 * tx)) - (s0 * ty)) - (s3 * tz);
            float ox = (((s2 * tx) + (s1 * tw)) + (s3 * ty)) - (s0 * tz);
            float oy = (s1 * tz) + ((s2 * ty) + ((s0 * tw) - (s3 * tx)));
            float oz = (s2 * tz) + (((s0 * tx) + (s3 * tw)) - (s1 * ty));

            m_stf32(m, b_va + 0x10u, ox);
            m_stf32(m, b_va + 0x14u, oy);
            m_stf32(m, b_va + 0x18u, oz);
            m_stf32(m, b_va + 0x1cu, ow);
        }
    }

    int32_t cur_idx = (int32_t)m_ld32(m, self_va + 0x28u);
    if (cur_idx < 0 || (int32_t)m_ld32(m, self_va + 0x30u) <= cur_idx) {
        return;
    }
    uint32_t cap = m_ld32(m, self_va + 0x90u);
    uint32_t arr = m_ldp32(m, self_va + 0x98u);
    uint32_t ent = (cap > (uint32_t)cur_idx) ? (arr + (uint32_t)((int64_t)cur_idx * 0x88LL)) : arr;
    uint64_t set64 = m_ld64(m, ent + 0x80u);
    uint32_t b_arr = m_ldp32(m, self_va + 0x78u);
    uint32_t cnt   = m_ld32(m, self_va + 0x70u);
    if (cnt == 0u) return;

    if (set64 != 0ull) {
        uint32_t set = (uint32_t)set64;
        for (uint32_t i = 0u; i < cnt; i++) {
            uint32_t pcnt = m_ld32(m, set + 0x748u);
            if (i >= pcnt) {
                m_st64(m, b_arr + (i << 6) + 0x38u, 0ull);
                break;
            }
            uint64_t pval = m_ld64(m, set + 0x750u) + ((uint64_t)i * 0x140ull);
            m_st64(m, b_arr + (i << 6) + 0x38u, pval);
            if (pval == 0ull) {
                break;
            }
        }
    } else {
        for (uint32_t i = 0u; i < cnt; i++) {
            m_st64(m, b_arr + (i << 6) + 0x38u, 0ull);
        }
    }
}

// Helper: backward-accumulated quaternion product over bone array offset (0x00 or 0x10)
static ACNH_HOT void t38_accum_bones_quat_bwd(const uint8_t *m, uint32_t self_va, uint32_t q_off,
                                     float out_q[4]) {
    uint32_t id_va = m_ldp32(m, 0x04326b10u);
    float rx = m_ldf32(m, id_va + 0u);
    float ry = m_ldf32(m, id_va + 4u);
    float rz = m_ldf32(m, id_va + 8u);
    float rw = m_ldf32(m, id_va + 12u);

    int32_t n = (int32_t)m_ld32(m, self_va + 0x70u);
    if (n != 0) {
        uint32_t arr = m_ldp32(m, self_va + 0x78u);
        uint32_t p   = arr + (uint32_t)((int64_t)n << 6) - (0x40u - q_off);
        for (int32_t k = 0; k < n; k++, p -= 0x40u) {
            float bx = m_ldf32(m, p + 0u);
            float by = m_ldf32(m, p + 4u);
            float bz = m_ldf32(m, p + 8u);
            float bw = m_ldf32(m, p + 12u);

            float ow = (((rw * bw) - (rx * bx)) - (ry * by)) - (rz * bz);
            float ox = (((rx * bw) + (rw * bx)) + (ry * bz)) - (rz * by);
            float oy = (rz * bx) + ((ry * bw) + ((rw * by) - (rx * bz)));
            float oz = (rz * bw) + (((rx * by) + (rw * bz)) - (ry * bx));
            rx = ox; ry = oy; rz = oz; rw = ow;
        }
    }
    out_q[0] = rx; out_q[1] = ry; out_q[2] = rz; out_q[3] = rw;
}

// Helper: exact quat angle = 2 * acosf(clamp(|dot(norm(qA), qB)|, 0, 1)) matching 0x02f4ee50..0x02f4eefc
static ACNH_HOT float t38_quat_diff_angle(const uint8_t *m, const float qa[4], const float qb[4]) {
    float qx = qa[0], qy = qa[1], qz = qa[2], qw = qa[3];
    float len2 = (qz * qz) + ((qy * qy) + ((qx * qx) + (qw * qw)));
    if (len2 > m_ldf32(m, 0x039d6484u)) {
        float inv = 1.0f / len2;
        qw = qw * inv;
        qx = qx * inv;
        qy = qy * inv;
        qz = qz * inv;
    }
    float dp = (qz * qb[2]) + ((qy * qb[1]) + ((qx * qb[0]) + (qw * qb[3])));
    float adp = (dp < 0.0f) ? arm_fneg_f32(dp) : dp;
    float cl  = (adp < 0.0f) ? 0.0f : arm_fmin_f32(adp, 1.0f);
    float ang = acosf(cl);
    return ang + ang;
}

// Helper: exact quat_diff_angle variant at 0x02f4f240 (order of mul: inv*q, s2*s2 + s0*s0)
static ACNH_HOT float t38_quat_diff_angle_v2(const uint8_t *m, const float qa[4], const float qb[4]) {
    float qx = qa[0], qy = qa[1], qz = qa[2], qw = qa[3];
    float len2 = (qz * qz) + ((qy * qy) + ((qx * qx) + (qw * qw)));
    if (len2 > m_ldf32(m, 0x039d6484u)) {
        float inv = 1.0f / len2;
        qw = inv * qw;
        qx = inv * qx;
        qy = inv * qy;
        qz = inv * qz;
    }
    float dp = (qz * qb[2]) + ((qy * qb[1]) + ((qx * qb[0]) + (qw * qb[3])));
    float adp = (dp < 0.0f) ? arm_fneg_f32(dp) : dp;
    float cl  = (adp < 0.0f) ? 0.0f : arm_fmin_f32(adp, 1.0f);
    float ang = acosf(cl);
    return ang + ang;
}

// Helper: exact quat_diff_angle variant at 0x02f4f2f4 (s9*s9 + s14*s14, s11*s9 + s12*s14)
static ACNH_HOT float t38_quat_diff_angle_v3(const uint8_t *m, const float qa[4], const float qb[4]) {
    float qx = qa[0], qy = qa[1], qz = qa[2], qw = qa[3];
    float len2 = (qz * qz) + ((qy * qy) + ((qw * qw) + (qx * qx)));
    if (len2 > m_ldf32(m, 0x039d6484u)) {
        float inv = 1.0f / len2;
        qw = inv * qw;
        qx = inv * qx;
        qy = inv * qy;
        qz = inv * qz;
    }
    float dp = (qb[2] * qz) + ((qb[1] * qy) + ((qb[0] * qx) + (qb[3] * qw)));
    float adp = (dp < 0.0f) ? arm_fneg_f32(dp) : dp;
    float cl  = (adp < 0.0f) ? 0.0f : arm_fmin_f32(adp, 1.0f);
    float ang = acosf(cl);
    return ang + ang;
}

// Helper: shared pre-pass for 0x02f4f400 and 0x02f4eaa0 (rest-pose reset when [set+0x670] != 0)
static ACNH_HOT void t38_spring_reset_rest_bones(Cpu *c, uint32_t self_va, uint32_t skel_va,
                                        uint32_t bones_va, uint32_t n_bones,
                                        uint32_t scratch_xf_va) {
    uint8_t *m = c->mem;
    uint32_t model_va = m_ldp32(m, skel_va + 0x08u);
    if (model_va == 0u || n_bones == 0u) return;
    for (uint32_t i = 0u; i < n_bones; i++) {
        uint32_t b = bones_va + (i << 6);
        int32_t b0 = (int16_t)m_ld16(m, b + 0x30u);
        if (b0 == -1) continue;
        int32_t b1 = (int16_t)m_ld16(m, b + 0x32u);
        if (b1 == -1) continue;
        t38_xf_identity_mem(m, scratch_xf_va);
        t38_get_rest_bone_xf_02f56a30(c, model_va, scratch_xf_va, b1);
        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)b1;
        c->x[2] = (uint64_t)scratch_xf_va;
        t38_call_ext(c, hle_game_02f57fe0, 0x02f57fe0ull, 0x02f4f4e0ull);
    }
}

// 19. 0x02f4f400 (178 insns): SpringBone::calcReturn(self, dt)
ACNH_HOT void hle_game_02f4f400(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t skel_va = m_ldp32(m, self_va + 0x18u);
    if (skel_va == 0u) return;
    if (m_ld64(m, self_va + 0x20u) == 0ull) return;
    int32_t  idx = (int32_t)m_ld32(m, self_va + 0x28u);
    int32_t  cap = (int32_t)m_ld32(m, self_va + 0x90u);
    if (idx >= cap) return;

    uint32_t arr = m_ldp32(m, self_va + 0x98u);
    uint32_t ent = ((uint32_t)cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x88LL)) : arr;
    uint32_t set = m_ldp32(m, ent + 0x80u);
    if (set == 0u) return;

    uint32_t bones_va = m_ldp32(m, self_va + 0x78u);
    uint32_t n_bones  = m_ld32(m, self_va + 0x70u);
    float    dt       = v_get_f32(c, 0u);
    for (uint32_t i = 0u; i < n_bones; i++) {
        if (m_ld64(m, bones_va + (i << 6) + 0x38u) == 0ull) return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    if (m_ld8(m, set + 0x670u) != 0u) {
        t38_spring_reset_rest_bones(c, self_va, skel_va, bones_va, n_bones, sp_va + 0x20u);
    }

    t38_spring_calc_ref_xf(c, self_va, sp_va + 0x20u, 0x00u);
    t38_xf_identity_mem(m, sp_va);
    t38_xf_inverse_impl(m, sp_va, sp_va + 0x20u);

    uint32_t id_va = m_ldp32(m, 0x04326b10u);
    uint32_t nb2   = m_ld32(m, self_va + 0x70u);
    if (nb2 != 0u) {
        uint32_t b = m_ldp32(m, self_va + 0x78u);
        uint32_t id0 = m_ld32(m, id_va + 0u), id1 = m_ld32(m, id_va + 4u);
        uint32_t id2 = m_ld32(m, id_va + 8u), id3 = m_ld32(m, id_va + 12u);
        for (uint32_t i = 0u; i < nb2; i++, b += 0x40u) {
            m_st32(m, b + 0u, id0);
            m_st32(m, b + 4u, id1);
            m_st32(m, b + 8u, id2);
            m_st32(m, b + 12u, id3);
        }
    }

    c->x[0] = (uint64_t)self_va;
    v_setf32_zero_hi(c, 0u, dt);
    v_setf32_zero_hi(c, 1u, m_ldf32(m, set + 0x630u));
    t38_call_ext(c, hle_game_02f51670, 0x02f51670ull, 0x02f4f560ull);

    float q_acc[4];
    t38_accum_bones_quat_bwd(m, self_va, 0x10u, q_acc);
    float w_abs = (q_acc[3] < 0.0f) ? arm_fneg_f32(q_acc[3]) : q_acc[3];
    float w_cl  = (w_abs < 0.0f) ? 0.0f : arm_fmin_f32(w_abs, 1.0f);
    float ang   = acosf(w_cl);
    ang = ang + ang;
    if (ang > m_ldf32(m, 0x039d647cu)) {
        c->x[0] = (uint64_t)self_va;
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        c->x[2] = (uint64_t)sp_va;
        t38_call_ext(c, hle_game_02f518b0, 0x02f518b0ull, 0x02f4f668ull);
    } else {
        uint32_t nb3 = m_ld32(m, self_va + 0x70u);
        if (nb3 != 0u) {
            uint32_t b = m_ldp32(m, self_va + 0x78u);
            uint32_t id0 = m_ld32(m, id_va + 0u), id1 = m_ld32(m, id_va + 4u);
            uint32_t id2 = m_ld32(m, id_va + 8u), id3 = m_ld32(m, id_va + 12u);
            for (uint32_t i = 0u; i < nb3; i++, b += 0x40u) {
                m_st32(m, b + 0x10u, id0);
                m_st32(m, b + 0x14u, id1);
                m_st32(m, b + 0x18u, id2);
                m_st32(m, b + 0x1cu, id3);
            }
        }
        m_st32(m, self_va + 0x64u, 4u);
    }
    c->sp = saved_sp;
}

// Helper for 0x02f4fbe0: shortest-arc quaternion from v_from -> v_to (exact ARM64 op order)
static ACNH_HOT void t38_quat_from_to_vec(Cpu *c, float q_out[4], const float vf[3], const float vt[3]) {
    const uint8_t *m = c->mem;
    float s1 = vf[0], s0 = vf[1], s2 = vf[2];
    float s6 = vt[0], s3 = vt[1], s4 = vt[2];

    float dp1 = ((((s0 * s3) + (s6 * s1)) + (s4 * s2)) + 1.0f);
    float eps_p = m_ldf32(m, 0x039d6188u); // +1.1920929e-6f
    if (!(dp1 <= eps_p)) {
        float cz = (s3 * s1) - (s0 * s6);
        float cy = (s2 * s6) - (s4 * s1);
        float cx = (s0 * s4) - (s2 * s3);
        float sr = arm_fsqrt_f32(c, dp1 + dp1);
        float inv = 1.0f / sr;
        q_out[3] = sr * 0.5f;
        q_out[0] = cx * inv;
        q_out[1] = cy * inv;
        q_out[2] = cz * inv;
        return;
    }
    float eps_n = m_ldf32(m, 0x039d60f4u); // -1.1920929e-6f
    if ((!(s0 <= eps_p)) || (s0 < eps_n)) {
        float ratio = (s1 * s1) / (s0 * s0);
        float inv_r = 1.0f / (ratio + 1.0f);
        q_out[0] = arm_fneg_f32(arm_fsqrt_f32(c, inv_r));
        q_out[1] = arm_fsqrt_f32(c, ratio * inv_r);
        q_out[2] = 0.0f;
        q_out[3] = 0.0f;
    } else {
        q_out[0] = 0.0f;
        q_out[1] = 1.0f;
        q_out[2] = 0.0f;
        q_out[3] = 0.0f;
    }
}

// Helper for 0x02f4fbe0: slerp(id_q, q, t) exact op order matching 0x02f4ff14..0x02f50028
static ACNH_HOT void t38_slerp_from_id(const uint8_t *m, float out_q[4], const float q[4], float t) {
    uint32_t id_va = m_ldp32(m, 0x04326b10u);
    float i0 = m_ldf32(m, id_va + 0u), i1 = m_ldf32(m, id_va + 4u);
    float i2 = m_ldf32(m, id_va + 8u), i3 = m_ldf32(m, id_va + 12u);

    float dp = (((q[0] * i0) + (q[1] * i1)) + (q[2] * i2)) + (q[3] * i3);
    float cl;
    if (dp > 1.0f) cl = 1.0f;
    else if (!(dp < -1.0f)) cl = dp;
    else cl = -1.0f;

    float adp = (cl < 0.0f) ? arm_fneg_f32(cl) : cl;
    float ang = acosf(adp);
    float sn  = sinf(ang);
    float abs_sn = (sn < 0.0f) ? arm_fneg_f32(sn) : sn;

    float w0, w1;
    if (abs_sn < m_ldf32(m, 0x039d6484u)) {
        w0 = 1.0f - t;
        w1 = t;
    } else {
        float t_ang = t * ang;
        float inv_s = 1.0f / sn;
        w0 = inv_s * sinf(ang - t_ang);
        w1 = inv_s * sinf(t_ang);
    }
    if (cl < 0.0f) {
        w1 = arm_fneg_f32(w1);
    }
    out_q[0] = (w0 * i0) + (q[0] * w1);
    out_q[1] = (q[1] * w1) + (w0 * i1);
    out_q[2] = (q[2] * w1) + (w0 * i2);
    out_q[3] = (q[3] * w1) + (w0 * i3);
}

// Helper for 0x02f4fbe0: rotate vec3 by quat q (exact op order matching 0x02f50024..0x02f500d0)
static ACNH_HOT void t38_quat_rot_vec3_a(float out[3], const float q[4], const float v[3]) {
    float s1 = q[0], s2 = q[1], s3 = q[2], s0 = q[3];
    float s6 = v[0], s7 = v[1], s4 = v[2];

    float s5  = ((s2 * s4) - (s3 * s7)) + (s0 * s6);
    float s16 = (s7 * s0) + ((s3 * s6) - (s1 * s4));
    float s17 = (s4 * s0) + ((s1 * s7) - (s2 * s6));
    float t4  = (arm_fneg_f32(s1 * s6) - (s2 * s7)) - (s4 * s3);

    out[0] = ((s2 * s17) + ((s0 * s5) - (s3 * s16))) - (s1 * t4);
    out[1] = (((s3 * s5) + (s0 * s16)) - (s1 * s17)) - (s2 * t4);
    out[2] = ((s0 * s17) + ((s1 * s16) - (s2 * s5))) - (s3 * t4);
}

// Helper for 0x02f4fbe0: clamp bound = clamp(±val * inv_rate, -3.1241393, +3.1241393)
ACNH_ALWAYS_INLINE float t38_clamp_neg_bound(float inv_rate, float val, float hi, float lo) {
    float pos = inv_rate * val;
    float neg = arm_fneg_f32(inv_rate * val);
    float mn  = arm_fmin_f32(neg, hi);
    return (pos > hi) ? lo : mn;
}
ACNH_ALWAYS_INLINE float t38_clamp_pos_bound(float inv_rate, float val, float hi, float lo) {
    float pos = inv_rate * val;
    float mn  = arm_fmin_f32(pos, hi);
    return (pos < lo) ? lo : mn;
}

// 21. 0x02f4fbe0 (1700 insns): PhiveSpringBone core IK/aim-limit/chain solver
static ACNH_HOT void t38_spring_solve_02f4fbe0(Cpu *c, uint32_t self_va, uint32_t ent_va,
                                      uint32_t tgt_va, uint32_t base_xf_va,
                                      uint32_t inv_base_xf_va) {
    uint8_t *m   = c->mem;
    uint32_t set = m_ldp32(m, ent_va + 0x80u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x160ull);
    c->sp = (uint64_t)sp_va;

    // Guest scratch slots on stack for external calls (0x02f59220, 0x02f46fa0, 0x02a10870, etc.)
    const uint32_t slot_vec_a8 = sp_va + 0x00u; // 12 bytes
    const uint32_t slot_vec_b8 = sp_va + 0x10u; // 12 bytes
    const uint32_t slot_vec_c8 = sp_va + 0x20u; // 12 bytes
    const uint32_t slot_ang_d8 = sp_va + 0x30u; // 12 bytes
    const uint32_t slot_ang_78 = sp_va + 0x40u; // 12 bytes
    const uint32_t slot_xf_e8  = sp_va + 0x50u; // 28 bytes
    const uint32_t slot_xf_58  = sp_va + 0x70u; // 28 bytes
    const uint32_t slot_vec_48 = sp_va + 0x90u; // 12 bytes
    const uint32_t slot_q_b8   = sp_va + 0xa0u; // 16 bytes
    const uint32_t slot_vec_t  = sp_va + 0xb0u; // 12 bytes

    m_st64(m, slot_vec_a8 + 0u, m_ld64(m, tgt_va + 0u));
    m_st32(m, slot_vec_a8 + 8u, m_ld32(m, tgt_va + 8u));
    t38_xf_transform_pt_impl(m, inv_base_xf_va, slot_vec_b8, slot_vec_a8);

    float bx = m_ldf32(m, slot_vec_b8 + 0u);
    float by = m_ldf32(m, slot_vec_b8 + 4u);
    float bz = m_ldf32(m, slot_vec_b8 + 8u);
    m_stf32(m, slot_vec_c8 + 0u, bx);
    m_stf32(m, slot_vec_c8 + 4u, by);
    m_stf32(m, slot_vec_c8 + 8u, bz);

    float dist = arm_fsqrt_f32(c, ((bx * bx) + (by * by)) + (bz * bz));
    if (dist > 0.0f) {
        float inv = 1.0f / dist;
        m_stf32(m, slot_vec_c8 + 0u, inv * bx);
        m_stf32(m, slot_vec_c8 + 4u, inv * by);
        m_stf32(m, slot_vec_c8 + 8u, inv * bz);
    }

    float rate = m_ldf32(m, set + 0xe0u);
    if (dist == 0.0f || rate == 0.0f) {
        uint32_t nb = m_ld32(m, self_va + 0x70u);
        uint32_t ba = m_ldp32(m, self_va + 0x78u);
        for (uint32_t i = 0u; i < nb; i++, ba += 0x40u) {
            m_st64(m, ba + 0u, 0ull);
            m_st64(m, ba + 8u, 0x3f80000000000000ull);
        }
        c->sp = saved_sp;
        return;
    }

    m_st64(m, slot_ang_d8 + 0u, 0ull);
    m_st32(m, slot_ang_d8 + 8u, 0u);

    uint32_t id_va  = m_ldp32(m, 0x04326b10u);
    uint32_t ax0_va = m_ldp32(m, 0x042d4a50u);
    uint32_t ax1_va = m_ldp32(m, 0x042e5f18u);
    uint32_t ax2_va = m_ldp32(m, 0x042d5cb8u);

    c->x[0] = (uint64_t)slot_ang_d8;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)id_va;
    c->x[3] = (uint64_t)slot_vec_c8;
    c->x[4] = (uint64_t)ax0_va;
    c->x[5] = (uint64_t)ax1_va;
    c->x[6] = (uint64_t)ax2_va;
    t38_call_ext(c, hle_game_02f59220, 0x02f59220ull, 0x02f4fd88ull);
    if ((c->x[0] & 1ull) == 0ull) {
        m_st64(m, slot_ang_d8 + 0u, 0x40490fdbull);
        m_st32(m, slot_ang_d8 + 8u, 0u);
    }

    T38Xf xf_e8;
    if (m_ld32(m, self_va + 0x70u) != 0u) {
        uint32_t b0 = m_ldp32(m, self_va + 0x78u);
        if ((int16_t)m_ld16(m, b0 + 0x30u) != -1 &&
            (int16_t)m_ld16(m, b0 + 0x32u) != -1) {
            c->x[0] = m_ld64(m, self_va + 0x18u);
            c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, b0 + 0x32u);
            t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f4fdccull);
            t38_xf_load(m, (uint32_t)c->x[0], &xf_e8);
        } else {
            t38_xf_identity_val(m, &xf_e8);
        }
    } else {
        t38_xf_identity_val(m, &xf_e8);
    }

    float ang_orig[3] = {
        m_ldf32(m, slot_ang_d8 + 0u),
        m_ldf32(m, slot_ang_d8 + 4u),
        m_ldf32(m, slot_ang_d8 + 8u),
    };

    if (rate != 1.0f) {
        float vf[3] = { m_ldf32(m, ax0_va + 0u), m_ldf32(m, ax0_va + 4u), m_ldf32(m, ax0_va + 8u) };
        float vt[3] = { m_ldf32(m, slot_vec_c8 + 0u), m_ldf32(m, slot_vec_c8 + 4u), m_ldf32(m, slot_vec_c8 + 8u) };
        float q_arc[4], q_sl[4], rdir[3];
        t38_quat_from_to_vec(c, q_arc, vf, vt);
        t38_slerp_from_id(m, q_sl, q_arc, rate);
        t38_quat_rot_vec3_a(rdir, q_sl, vf);

        m_stf32(m, slot_vec_c8 + 0u, rdir[0]);
        m_stf32(m, slot_vec_c8 + 4u, rdir[1]);
        m_stf32(m, slot_vec_c8 + 8u, rdir[2]);
        m_stf32(m, slot_vec_b8 + 0u, dist * rdir[0]);
        m_stf32(m, slot_vec_b8 + 4u, dist * rdir[1]);
        m_stf32(m, slot_vec_b8 + 8u, dist * rdir[2]);
        if (m_ld8(m, set + 0x1e0u) != 0u) {
            t38_xf_transform_pt_impl(m, base_xf_va, slot_vec_a8, slot_vec_b8);
        }
        c->x[0] = (uint64_t)slot_ang_d8;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)id_va;
        c->x[3] = (uint64_t)slot_vec_c8;
        c->x[4] = (uint64_t)ax0_va;
        c->x[5] = (uint64_t)ax1_va;
        c->x[6] = (uint64_t)ax2_va;
        t38_call_ext(c, hle_game_02f59220, 0x02f59220ull, 0x02f50138ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st64(m, slot_ang_d8 + 0u, 0x40490fdbull);
            m_st32(m, slot_ang_d8 + 8u, 0u);
        }
    }

    // Angle limit capsule clamp ([set + 0x570] != 0)
    if (m_ld8(m, set + 0x570u) != 0u) {
        float inv_rate = 1.0f / rate;
        float lim_hi   = m_ldf32(m, 0x039d5bf0u); // +3.1241393f
        float lim_lo   = m_ldf32(m, 0x039d60b8u); // -3.1241393f
        float b_lo_x   = t38_clamp_neg_bound(inv_rate, m_ldf32(m, set + 0x5d0u), lim_hi, lim_lo);
        float b_hi_x   = t38_clamp_pos_bound(inv_rate, m_ldf32(m, set + 0x5b0u), lim_hi, lim_lo);
        float b_lo_y   = t38_clamp_neg_bound(inv_rate, m_ldf32(m, set + 0x610u), lim_hi, lim_lo);
        float b_hi_y   = t38_clamp_pos_bound(inv_rate, m_ldf32(m, set + 0x5f0u), lim_hi, lim_lo);

        if (t38_stereo_capsule_contains(m, ang_orig[0], ang_orig[1],
                                        b_lo_x, b_hi_x, b_lo_y, b_hi_y) != 0u) {
            m_st32(m, self_va + 0x5cu, 0u);
        } else {
            m_st64(m, slot_ang_78, 0ull);
            t38_clamp_stereo_capsule_02f59710(
                c, slot_ang_78, slot_ang_78 + 4u, self_va + 0x5cu,
                ang_orig[0], ang_orig[1], m_ldf32(m, set + 0x690u),
                b_lo_y, b_hi_y, b_lo_x, b_hi_x);

            float c_ang[2] = { m_ldf32(m, slot_ang_78 + 0u), m_ldf32(m, slot_ang_78 + 4u) };
            float v_cl[3];
            if (t38_aim_vec_02f539c0(c, v_cl, c_ang, ax0_va, ax1_va, ax2_va) == 0u) {
                v_cl[0] = arm_fneg_f32(m_ldf32(m, ax0_va + 0u));
                v_cl[1] = arm_fneg_f32(m_ldf32(m, ax0_va + 4u));
                v_cl[2] = arm_fneg_f32(m_ldf32(m, ax0_va + 8u));
            }
            if (rate != 1.0f) {
                float vf[3] = { m_ldf32(m, ax0_va + 0u), m_ldf32(m, ax0_va + 4u), m_ldf32(m, ax0_va + 8u) };
                float q_arc[4], q_sl[4], rdir[3];
                t38_quat_from_to_vec(c, q_arc, vf, v_cl);
                t38_slerp_from_id(m, q_sl, q_arc, rate);
                t38_quat_rot_vec3_a(rdir, q_sl, vf);
                v_cl[0] = rdir[0]; v_cl[1] = rdir[1]; v_cl[2] = rdir[2];
            }

            float blend_lim = m_ldf32(m, set + 0x590u);
            if (blend_lim != 0.0f) {
                float d_ang[2] = { m_ldf32(m, slot_ang_d8 + 0u), m_ldf32(m, slot_ang_d8 + 4u) };
                float v_orig[3];
                if (t38_aim_vec_02f539c0(c, v_orig, d_ang, ax0_va, ax1_va, ax2_va) == 0u) {
                    v_orig[0] = arm_fneg_f32(m_ldf32(m, ax0_va + 0u));
                    v_orig[1] = arm_fneg_f32(m_ldf32(m, ax0_va + 4u));
                    v_orig[2] = arm_fneg_f32(m_ldf32(m, ax0_va + 8u));
                }
                // Note exact order at 0x02f505f4: cross(v_cl, v_orig) -> q from v_cl to v_orig!
                // Wait: verify signs at 0x02f5061c..0x02f50644:
                //   s2,s0,s1 = v_orig; s4,s3,s5 = v_cl;
                //   s12 (cx) = s3*s1 - s5*s0 = v_cl.y*v_orig.z - v_cl.z*v_orig.y
                //   s9  (cy) = s5*s2 - s1*s4 = v_cl.z*v_orig.x - v_orig.z*v_cl.x
                //   s10 (cz) = s0*s4 - s3*s2 = v_orig.y*v_cl.x - v_cl.y*v_orig.x
                //   That IS t38_quat_from_to_vec(v_cl -> v_orig)! (And fallback checks v_cl.y!)
                float q_arc[4], q_sl[4], rdir[3];
                t38_quat_from_to_vec(c, q_arc, v_cl, v_orig);
                t38_slerp_from_id(m, q_sl, q_arc, blend_lim);
                t38_quat_rot_vec3_a(rdir, q_sl, v_cl);
                v_cl[0] = rdir[0]; v_cl[1] = rdir[1]; v_cl[2] = rdir[2];
            }

            m_stf32(m, slot_vec_t + 0u, v_cl[0]);
            m_stf32(m, slot_vec_t + 4u, v_cl[1]);
            m_stf32(m, slot_vec_t + 8u, v_cl[2]);
            c->x[0] = (uint64_t)slot_ang_78;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)id_va;
            c->x[3] = (uint64_t)slot_vec_t;
            c->x[4] = (uint64_t)ax0_va;
            c->x[5] = (uint64_t)ax1_va;
            c->x[6] = (uint64_t)ax2_va;
            t38_call_ext(c, hle_game_02f59220, 0x02f59220ull, 0x02f508e4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, slot_ang_d8 + 0u, m_ld32(m, slot_ang_78 + 0u));
                m_st32(m, slot_ang_d8 + 4u, m_ld32(m, slot_ang_78 + 4u));
            } else {
                m_st32(m, slot_ang_d8 + 0u, 0x40490fdbu);
                m_st32(m, slot_ang_d8 + 4u, 0u);
            }
            m_stf32(m, slot_vec_c8 + 0u, v_cl[0]);
            m_stf32(m, slot_vec_c8 + 4u, v_cl[1]);
            m_stf32(m, slot_vec_c8 + 8u, v_cl[2]);
            m_stf32(m, slot_vec_b8 + 0u, dist * v_cl[0]);
            m_stf32(m, slot_vec_b8 + 4u, dist * v_cl[1]);
            m_stf32(m, slot_vec_b8 + 8u, dist * v_cl[2]);
            if (m_ld8(m, set + 0x1e0u) != 0u) {
                t38_xf_transform_pt_impl(m, base_xf_va, slot_vec_a8, slot_vec_b8);
            }
        }
    } else {
        m_st32(m, self_va + 0x5cu, 0u);
    }

    if (m_ld8(m, set + 0x290u) != 0u) {
        t38_calc_twist_02f53060(c, self_va, slot_ang_d8);
    }

    // Per-bone weight computation (0x02f50960..0x02f509d8)
    float a1     = m_ldf32(m, slot_ang_d8 + 4u);
    float abs_a1 = (a1 < 0.0f) ? arm_fneg_f32(a1) : a1;
    float s0_n   = abs_a1 * m_ldf32(m, 0x039d5fa0u);
    float t_w    = (s0_n < 0.0f) ? 0.0f : arm_fmin_f32(s0_n, 1.0f);
    float tot_w  = 0.0f;
    uint32_t nb  = m_ld32(m, self_va + 0x70u);
    if (nb != 0u) {
        float ease = t_w * (2.0f - t_w);
        uint32_t ba = m_ldp32(m, self_va + 0x78u);
        for (uint32_t i = 0u; i < nb; i++, ba += 0x40u) {
            uint32_t param = m_ldp32(m, ba + 0x38u);
            float w0 = m_ldf32(m, param + 0x90u);
            float w1 = m_ldf32(m, param + 0xb0u);
            float bw = w0 + (ease * (w1 - w0));
            tot_w    = tot_w + bw;
            m_stf32(m, ba + 0x34u, bw);
        }
    }

    if (m_ld8(m, set + 0x1e0u) == 0u) {
        // Simple angle-distribution path (0x02f51504..0x02f51644)
        float ang_f[3] = {
            m_ldf32(m, slot_ang_d8 + 0u),
            m_ldf32(m, slot_ang_d8 + 4u),
            m_ldf32(m, slot_ang_d8 + 8u),
        };
        float q_aim[4];
        if (t38_aim_quat_02f59530(c, q_aim, ang_f, ax0_va, ax1_va, ax2_va) == 0u) {
            q_aim[0] = m_ldf32(m, ax1_va + 0u);
            q_aim[1] = m_ldf32(m, ax1_va + 4u);
            q_aim[2] = m_ldf32(m, ax1_va + 8u);
            q_aim[3] = m_ldf32(m, 0x039d5d04u); // -4.3711388e-8f
        }
        float q_off[4] = {
            m_ldf32(m, ent_va + 0x64u), m_ldf32(m, ent_va + 0x68u),
            m_ldf32(m, ent_va + 0x6cu), m_ldf32(m, ent_va + 0x70u),
        };
        // Exact op order 0x02f51570..0x02f515ec: q_aim * q_off
        float s1 = q_aim[0], s0 = q_aim[1], s2 = q_aim[2], s3 = q_aim[3];
        float s7 = q_off[0], s16 = q_off[1], s4 = q_off[2], s5 = q_off[3];
        float ow = (((s3 * s5) - (s1 * s7)) - (s0 * s16)) - (s2 * s4);
        float ox = (((s5 * s1) + (s3 * s7)) + (s0 * s4)) - (s16 * s2);
        float oy = (s7 * s2) + ((s5 * s0) + ((s3 * s16) - (s1 * s4)));
        float oz = (s5 * s2) + (((s1 * s16) + (s3 * s4)) - (s7 * s0));
        m_stf32(m, slot_q_b8 + 0u,  ox);
        m_stf32(m, slot_q_b8 + 4u,  oy);
        m_stf32(m, slot_q_b8 + 8u,  oz);
        m_stf32(m, slot_q_b8 + 12u, ow);

        uint32_t nb3 = m_ld32(m, self_va + 0x70u);
        uint32_t ba  = m_ldp32(m, self_va + 0x78u);
        for (uint32_t i = 0u; i < nb3; i++, ba += 0x40u) {
            float bw = m_ldf32(m, ba + 0x34u);
            if (bw == 0.0f) {
                m_st64(m, ba + 0u, 0ull);
                m_st64(m, ba + 8u, 0x3f80000000000000ull);
            } else {
                v_setf32_zero_hi(c, 0u, bw / tot_w);
                c->x[0] = (uint64_t)ba;
                c->x[1] = (uint64_t)id_va;
                c->x[2] = (uint64_t)slot_q_b8;
                t38_call_ext(c, hle_game_02a10870, 0x02a10870ull, 0x02f51638ull);
            }
        }
        c->sp = saved_sp;
        return;
    }

    // Per-bone world-space chain solver ([set + 0x1e0] != 0, 0x02f509e4..0x02f51500)
    T38Xf xf_b8;
    t38_xf_identity_val(m, &xf_b8);
    if ((int16_t)m_ld16(m, self_va + 0x68u) != -1 &&
        (int16_t)m_ld16(m, self_va + 0x6au) != -1) {
        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, self_va + 0x6au);
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f50a0cull);
        t38_xf_load(m, (uint32_t)c->x[0], &xf_b8);
    }

    int32_t n_chain = (int32_t)m_ld32(m, self_va + 0x80u);
    if (n_chain == 0) {
        c->sp = saved_sp;
        return;
    }

    uint32_t chain_arr = m_ldp32(m, self_va + 0x88u);
    uint32_t ent_off24 = ent_va + 0x24u;
    T38Xf xf_ent24;
    t38_xf_load(m, ent_off24, &xf_ent24);

    float eps_w = m_ldf32(m, 0x039d5b54u); // 1e-4f
    float rem_w = tot_w;

    for (int32_t k = n_chain - 1; k >= 0; k--) {
        uint32_t ce_va   = chain_arr + ((uint32_t)k << 4);
        uint32_t bone_va = m_ldp32(m, ce_va + 0u);
        if (bone_va == 0u) {
            c->x[0] = m_ld64(m, self_va + 0x18u);
            c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, ce_va + 0x0au);
            t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f50accull);
            T38Xf bl;
            t38_xf_load(m, (uint32_t)c->x[0], &bl);
            t38_xf_compose_02f469c0(&xf_b8, &xf_b8, &bl);
            continue;
        }

        float bw = m_ldf32(m, bone_va + 0x34u);
        int32_t bid = (int16_t)m_ld16(m, bone_va + 0x32u);
        if (bw == 0.0f) {
            c->x[0] = m_ld64(m, self_va + 0x18u);
            c->x[1] = (uint64_t)(int64_t)bid;
            t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f50a98ull);
            T38Xf bl;
            t38_xf_load(m, (uint32_t)c->x[0], &bl);
            t38_xf_compose_02f469c0(&xf_b8, &xf_b8, &bl);
            m_st64(m, bone_va + 0u, 0ull);
            m_st64(m, bone_va + 8u, 0x3f80000000000000ull);
            continue;
        }

        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f50b08ull);
        uint32_t bm_va = (uint32_t)c->x[0];

        // xf_98 = inv(bone_model_xf) * xf_e8 * ent24; xf_78 = inv(xf_98)
        t38_xf_inverse_impl(m, slot_xf_e8, bm_va);
        T38Xf xf_98;
        t38_xf_load(m, slot_xf_e8, &xf_98);
        t38_xf_compose_02f469c0(&xf_98, &xf_98, &xf_e8);
        t38_xf_compose_02f469c0(&xf_98, &xf_98, &xf_ent24);
        t38_xf_store(m, slot_xf_e8, &xf_98);
        t38_xf_inverse_impl(m, slot_xf_58, slot_xf_e8);
        T38Xf xf_78;
        t38_xf_load(m, slot_xf_58, &xf_78);

        // xf_58 = id * xf_b8 * bone_local * xf_98
        T38Xf xf_58;
        t38_xf_identity_val(m, &xf_58);
        t38_xf_compose_02f469c0(&xf_58, &xf_58, &xf_b8);
        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f50b64ull);
        T38Xf bone_loc;
        t38_xf_load(m, (uint32_t)c->x[0], &bone_loc);
        t38_xf_compose_02f469c0(&xf_58, &xf_58, &bone_loc);
        t38_xf_compose_02f469c0(&xf_58, &xf_58, &xf_98);
        t38_xf_store(m, slot_xf_58, &xf_58);

        c->x[0] = (uint64_t)slot_xf_58;
        c->x[1] = (uint64_t)slot_vec_48;
        c->x[2] = (uint64_t)slot_vec_a8;
        t38_call_ext(c, hle_game_02f46fa0, 0x02f46fa0ull, 0x02f50b94ull);

        float lx = m_ldf32(m, slot_vec_48 + 0u);
        float ly = m_ldf32(m, slot_vec_48 + 4u);
        float lz = m_ldf32(m, slot_vec_48 + 8u);
        float ll = arm_fsqrt_f32(c, ((lx * lx) + (ly * ly)) + (lz * lz));
        if (ll > 0.0f) {
            float inv = 1.0f / ll;
            lx = inv * lx;
            ly = inv * ly;
            lz = inv * lz;
        }
        if (ll == 0.0f) {
            // 0x02f51648: reset ALL bones to identity and exit!
            uint32_t nb4 = m_ld32(m, self_va + 0x70u);
            uint32_t ba4 = m_ldp32(m, self_va + 0x78u);
            for (uint32_t i = 0u; i < nb4; i++, ba4 += 0x40u) {
                m_st64(m, ba4 + 0u, 0ull);
                m_st64(m, ba4 + 8u, 0x3f80000000000000ull);
            }
            c->sp = saved_sp;
            return;
        }

        float vf[3] = { m_ldf32(m, ax0_va + 0u), m_ldf32(m, ax0_va + 4u), m_ldf32(m, ax0_va + 8u) };
        float vt[3] = { lx, ly, lz };
        float q_arc[4];
        t38_quat_from_to_vec(c, q_arc, vf, vt);

        float q_sl[4];
        if (rem_w > eps_w) {
            t38_slerp_from_id(m, q_sl, q_arc, bw / rem_w);
            rem_w = rem_w - bw;
        } else {
            q_sl[0] = m_ldf32(m, id_va + 0u);
            q_sl[1] = m_ldf32(m, id_va + 4u);
            q_sl[2] = m_ldf32(m, id_va + 8u);
            q_sl[3] = m_ldf32(m, id_va + 12u);
        }

        // Exact 3-quat product 0x02f50e5c..0x02f50fd0:
        //   p = id_q * xf_98.q;  r = q_sl * p;  q18 = r * xf_78.q
        float i0 = m_ldf32(m, id_va + 0u), i1 = m_ldf32(m, id_va + 4u);
        float i2 = m_ldf32(m, id_va + 8u), i3 = m_ldf32(m, id_va + 12u);
        float pw = (((i3 * xf_98.qw) - (i0 * xf_98.qx)) - (i1 * xf_98.qy)) - (i2 * xf_98.qz);
        float px = (((xf_98.qw * i0) + (i3 * xf_98.qx)) + (i1 * xf_98.qz)) - (xf_98.qy * i2);
        float py = (xf_98.qx * i2) + ((xf_98.qw * i1) + ((i3 * xf_98.qy) - (i0 * xf_98.qz)));
        float pz = (xf_98.qw * i2) + (((i0 * xf_98.qy) + (i3 * xf_98.qz)) - (xf_98.qx * i1));

        float rw = (((q_sl[3] * pw) - (q_sl[0] * px)) - (q_sl[1] * py)) - (q_sl[2] * pz);
        float rx = (((q_sl[0] * pw) + (q_sl[3] * px)) + (q_sl[2] * py)) - (q_sl[1] * pz);
        float ry = (q_sl[0] * pz) + ((q_sl[3] * py) + ((q_sl[1] * pw) - (q_sl[2] * px)));
        float rz = (q_sl[3] * pz) + (((q_sl[2] * pw) + (q_sl[1] * px)) - (q_sl[0] * py));

        float q18w = (((rw * xf_78.qw) - (rx * xf_78.qx)) - (ry * xf_78.qy)) - (rz * xf_78.qz);
        float q18x = (((rx * xf_78.qw) + (rw * xf_78.qx)) + (ry * xf_78.qz)) - (rz * xf_78.qy);
        float q18y = (rz * xf_78.qx) + ((ry * xf_78.qw) + ((rw * xf_78.qy) - (rx * xf_78.qz)));
        float q18z = (rz * xf_78.qw) + (((rx * xf_78.qy) + (rw * xf_78.qz)) - (ry * xf_78.qx));
        float __attribute__((aligned(16))) q18[4] = { q18x, q18y, q18z, q18w };

        // 0x02f50fd4..0x02f51010: xf_28.q = bone_local.q * q18; xf_28.t = bone_local.t
        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f50fe0ull);
        uint32_t bl_va1 = (uint32_t)c->x[0];
        float __attribute__((aligned(16))) bl_q[4] = {
            m_ldf32(m, bl_va1 + 0u), m_ldf32(m, bl_va1 + 4u),
            m_ldf32(m, bl_va1 + 8u), m_ldf32(m, bl_va1 + 12u),
        };
        float __attribute__((aligned(16))) xf28_q[4];
        t38_quat_mul_02f46b30(xf28_q, bl_q, q18);

        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f50ffcull);
        uint32_t bl_va2 = (uint32_t)c->x[0];
        T38Xf xf_28 = {
            .qx = xf28_q[0], .qy = xf28_q[1], .qz = xf28_q[2], .qw = xf28_q[3],
            .tx = m_ldf32(m, bl_va2 + 0x10u), .ty = m_ldf32(m, bl_va2 + 0x14u),
            .tz = m_ldf32(m, bl_va2 + 0x18u), ._pad = 0.0f,
        };

        // Twist distribution ([set + 0x290] != 0, 0x02f51014..0x02f511c4)
        if (m_ld8(m, set + 0x290u) != 0u) {
            float __attribute__((aligned(16))) q_tw[4];
            if (tot_w > eps_w) {
                float s7  = xf_b8.qx, s3  = xf_b8.qy, s5  = xf_b8.qz, s16 = xf_b8.qw;
                float s4  = xf_28.qx, s17 = xf_28.qy, s18 = xf_28.qz, s6  = xf_28.qw;
                float qw = (((s16 * s6) - (s7 * s4)) - (s3 * s17)) - (s5 * s18);
                float qx = (((s6 * s7) + (s16 * s4)) + (s3 * s18)) - (s17 * s5);
                float qy = (s4 * s5) + ((s6 * s3) + ((s16 * s17) - (s7 * s18)));
                float qz = (s6 * s5) + (((s7 * s17) + (s16 * s18)) - (s4 * s3));

                float vx = m_ldf32(m, slot_vec_c8 + 0u);
                float vy = m_ldf32(m, slot_vec_c8 + 4u);
                float vz = m_ldf32(m, slot_vec_c8 + 8u);

                float t2 = (vx * qw) + ((vy * qz) - (vz * qy));
                float t5 = (vy * qw) + ((vz * qx) - (vx * qz));
                float t7 = (qw * vz) + ((vx * qy) - (vy * qx));
                float t0 = (vz * qz) + ((vx * qx) + (vy * qy));

                float ax_z = (qz * t0) + ((qw * t7) + ((qy * t2) - (qx * t5)));
                float ax_y = (qy * t0) + ((qx * t7) + ((qw * t5) - (qz * t2)));
                float ax_x = (qx * t0) + (((qw * t2) + (qz * t5)) - (qy * t7));

                float half_a = ((m_ldf32(m, slot_ang_d8 + 8u) * m_ldf32(m, bone_va + 0x34u)) / tot_w) * 0.5f;
                float c_ha   = cosf(half_a);
                float s_ha   = sinf(half_a);
                q_tw[0] = ax_x * s_ha;
                q_tw[1] = ax_y * s_ha;
                q_tw[2] = ax_z * s_ha;
                q_tw[3] = c_ha;
            } else {
                q_tw[0] = m_ldf32(m, id_va + 0u);
                q_tw[1] = m_ldf32(m, id_va + 4u);
                q_tw[2] = m_ldf32(m, id_va + 8u);
                q_tw[3] = m_ldf32(m, id_va + 12u);
            }
            float __attribute__((aligned(16))) q_res[4];
            t38_quat_mul_02f46b30(q_res, xf28_q, q_tw);
            xf_28.qx = q_res[0]; xf_28.qy = q_res[1]; xf_28.qz = q_res[2]; xf_28.qw = q_res[3];
        }

        t38_xf_compose_02f469c0(&xf_b8, &xf_b8, &xf_28);

        // Delta quat writeback (0x02f511d8..0x02f514f0)
        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f511e4ull);
        uint32_t bl_va3 = (uint32_t)c->x[0];
        float b2 = m_ldf32(m, bl_va3 + 0u), b1 = m_ldf32(m, bl_va3 + 4u);
        float b0 = m_ldf32(m, bl_va3 + 8u), b3 = m_ldf32(m, bl_va3 + 12u);
        float bl_l2 = (((b3 * b3) + (b2 * b2)) + (b1 * b1)) + (b0 * b0);
        float eps_q = m_ldf32(m, 0x039d6484u);
        if (bl_l2 > eps_q) {
            float inv = 1.0f / bl_l2;
            b3 = b3 * inv; b2 = b2 * inv; b1 = b1 * inv; b0 = b0 * inv;
        }
        float x5 = xf_28.qx, x4 = xf_28.qy, x7 = xf_28.qz, x6 = xf_28.qw;
        float d12 = (((b3 * x6) + (x5 * b2)) + (x4 * b1)) + (x7 * b0);
        float d14 = (((b3 * x5) - (x6 * b2)) - (x7 * b1)) + (x4 * b0);
        float d15 = (((b3 * x4) + (x7 * b2)) - (x6 * b1)) - (x5 * b0);
        float d8  = (((b3 * x7) - (x4 * b2)) + (x5 * b1)) - (x6 * b0);

        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f512b4ull);
        uint32_t bm_va2 = (uint32_t)c->x[0];
        float m2 = m_ldf32(m, bm_va2 + 0u), m3 = m_ldf32(m, bm_va2 + 4u);
        float m0 = m_ldf32(m, bm_va2 + 8u), m1 = m_ldf32(m, bm_va2 + 12u);
        float p9  = (((d12 * m1) - (d14 * m2)) - (d15 * m3)) - (d8 * m0);
        float p10 = (((d14 * m1) + (d12 * m2)) + (d8 * m3)) - (d15 * m0);
        float p13 = (d14 * m0) + ((d12 * m3) + ((m1 * d15) - (d8 * m2)));
        float p14 = (d12 * m0) + (((m1 * d8) + (d15 * m2)) - (d14 * m3));

        c->x[0] = m_ld64(m, self_va + 0x18u);
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f51338ull);
        uint32_t bm_va3 = (uint32_t)c->x[0];
        float n3 = m_ldf32(m, bm_va3 + 0u), n2 = m_ldf32(m, bm_va3 + 4u);
        float n0 = m_ldf32(m, bm_va3 + 8u), n1 = m_ldf32(m, bm_va3 + 12u);
        float bm_l2 = (((n1 * n1) + (n3 * n3)) + (n2 * n2)) + (n0 * n0);
        if (bm_l2 > eps_q) {
            float inv = 1.0f / bm_l2;
            n1 = n1 * inv; n3 = n3 * inv; n2 = n2 * inv; n0 = n0 * inv;
        }
        float r4 = (((p9 * n1) + (p10 * n3)) + (p13 * n2)) + (p14 * n0);
        float r6 = (((p10 * n1) - (p9 * n3)) - (p13 * n0)) + (p14 * n2);
        float r0 = ((p13 * n1) + ((p10 * n0) - (p9 * n2))) - (p14 * n3);
        float r1 = (p14 * n1) + (((p10 * arm_fneg_f32(n2)) - (p9 * n0)) + (p13 * n3));

        float ibx = m_ldf32(m, inv_base_xf_va + 0u), iby = m_ldf32(m, inv_base_xf_va + 4u);
        float ibz = m_ldf32(m, inv_base_xf_va + 8u), ibw = m_ldf32(m, inv_base_xf_va + 12u);
        float u1 = (((ibw * r4) - (ibx * r6)) - (iby * r0)) - (ibz * r1);
        float u3 = (((ibx * r4) + (ibw * r6)) + (iby * r1)) - (r0 * ibz);
        float u2 = (r6 * ibz) + ((r4 * iby) + ((ibw * r0) - (ibx * r1)));
        float u0 = (r4 * ibz) + (((ibx * r0) + (ibw * r1)) - (r6 * iby));

        float bxq = m_ldf32(m, base_xf_va + 0u), byq = m_ldf32(m, base_xf_va + 4u);
        float bzq = m_ldf32(m, base_xf_va + 8u), bwq = m_ldf32(m, base_xf_va + 12u);
        float fw = (((bwq * u1) - (bxq * u3)) - (byq * u2)) - (u0 * bzq);
        float fx = (((bwq * u3) + (bxq * u1)) + (u2 * bzq)) - (byq * u0);
        float fy = (bxq * u0) + ((bwq * u2) + ((u1 * byq) - (u3 * bzq)));
        float fz = (bwq * u0) + (((u3 * byq) + (u1 * bzq)) - (bxq * u2));

        m_stf32(m, bone_va + 0u,  fx);
        m_stf32(m, bone_va + 4u,  fy);
        m_stf32(m, bone_va + 8u,  fz);
        m_stf32(m, bone_va + 12u, fw);
    }
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02f4fbe0(Cpu *c) {
    t38_spring_solve_02f4fbe0(c, (uint32_t)c->x[0], (uint32_t)c->x[1],
                              (uint32_t)c->x[2], (uint32_t)c->x[3], (uint32_t)c->x[4]);
}

// 20. 0x02f4eaa0 (600 insns): PhiveSpringBone main active update(self, dt)
ACNH_HOT void hle_game_02f4eaa0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t skel_va = m_ldp32(m, self_va + 0x18u);
    if (skel_va == 0u) return;
    if (m_ld64(m, self_va + 0x20u) == 0ull) return;
    int32_t idx = (int32_t)m_ld32(m, self_va + 0x28u);
    int32_t cap = (int32_t)m_ld32(m, self_va + 0x90u);
    if (idx >= cap) return;

    uint32_t arr = m_ldp32(m, self_va + 0x98u);
    uint32_t ent = ((uint32_t)cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x88LL)) : arr;
    uint32_t set = m_ldp32(m, ent + 0x80u);
    if (set == 0u) return;

    uint32_t bones_va = m_ldp32(m, self_va + 0x78u);
    uint32_t n_bones  = m_ld32(m, self_va + 0x70u);
    float    dt       = v_get_f32(c, 0u);
    for (uint32_t i = 0u; i < n_bones; i++) {
        if (m_ld64(m, bones_va + (i << 6) + 0x38u) == 0ull) return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x00: inv_base_xf (28B), sp_va+0x20: local_tgt (12B), sp_va+0x30: base_xf (28B)

    if (m_ld8(m, set + 0x670u) != 0u) {
        t38_spring_reset_rest_bones(c, self_va, skel_va, bones_va, n_bones, sp_va + 0x30u);
        skel_va = m_ldp32(m, self_va + 0x18u);
    }

    // World target -> model-local target via 0x02f56640 inverse-orthonormal 3x4
    float tx = m_ldf32(m, self_va + 0x50u);
    float ty = m_ldf32(m, self_va + 0x54u);
    float tz = m_ldf32(m, self_va + 0x58u);
    uint32_t model_va = m_ldp32(m, skel_va + 0x08u);
    uint32_t mtx_va   = m_ldp32(m, model_va + 0x28u) + 0x238u;

    float dx = tx - m_ldf32(m, mtx_va + 0x0cu);
    float dy = ty - m_ldf32(m, mtx_va + 0x1cu);
    float dz = tz - m_ldf32(m, mtx_va + 0x2cu);
    float lx = ((dx * m_ldf32(m, mtx_va + 0x00u)) + (dy * m_ldf32(m, mtx_va + 0x10u))) + (dz * m_ldf32(m, mtx_va + 0x20u));
    float ly = ((dx * m_ldf32(m, mtx_va + 0x04u)) + (dy * m_ldf32(m, mtx_va + 0x14u))) + (dz * m_ldf32(m, mtx_va + 0x24u));
    float lz = ((dx * m_ldf32(m, mtx_va + 0x08u)) + (dy * m_ldf32(m, mtx_va + 0x18u))) + (dz * m_ldf32(m, mtx_va + 0x28u));
    m_stf32(m, sp_va + 0x20u, lx);
    m_stf32(m, sp_va + 0x24u, ly);
    m_stf32(m, sp_va + 0x28u, lz);

    uint16_t prev_flags = m_ld16(m, self_va + 0x60u);
    uint16_t cur_flags;
    if (m_ld8(m, set + 0x2f0u) != 0u) {
        t38_update_target_in_range_02f4f840(c, self_va, ent, sp_va + 0x20u);
        cur_flags = m_ld16(m, self_va + 0x60u);
    } else {
        cur_flags = (uint16_t)(prev_flags | 1u);
        m_st16(m, self_va + 0x60u, cur_flags);
    }

    uint32_t id_va = m_ldp32(m, 0x04326b10u);

    if ((cur_flags & 1u) == 0u) {
        // Out of range branch (0x02f4ef3c..0x02f4f0d4)
        float q_acc[4];
        t38_accum_bones_quat_bwd(m, self_va, 0x10u, q_acc);
        float w_abs = (q_acc[3] < 0.0f) ? arm_fneg_f32(q_acc[3]) : q_acc[3];
        float w_cl  = (w_abs < 0.0f) ? 0.0f : arm_fmin_f32(w_abs, 1.0f);
        float ang   = acosf(w_cl);
        ang = ang + ang;
        uint32_t nb2 = m_ld32(m, self_va + 0x70u);
        uint32_t b   = m_ldp32(m, self_va + 0x78u);
        uint32_t id0 = m_ld32(m, id_va + 0u), id1 = m_ld32(m, id_va + 4u);
        uint32_t id2 = m_ld32(m, id_va + 8u), id3 = m_ld32(m, id_va + 12u);
        if (ang > m_ldf32(m, 0x039d647cu)) {
            for (uint32_t i = 0u; i < nb2; i++, b += 0x40u) {
                m_st32(m, b + 0u, id0);
                m_st32(m, b + 4u, id1);
                m_st32(m, b + 8u, id2);
                m_st32(m, b + 12u, id3);
            }
            c->x[0] = (uint64_t)self_va;
            v_setf32_zero_hi(c, 0u, dt);
            v_setf32_zero_hi(c, 1u, m_ldf32(m, set + 0x630u));
            t38_call_ext(c, hle_game_02f51670, 0x02f51670ull, 0x02f4f080ull);
            t38_spring_calc_ref_xf(c, self_va, sp_va + 0x30u, 0x00u);
            t38_xf_identity_mem(m, sp_va);
            t38_xf_inverse_impl(m, sp_va, sp_va + 0x30u);

            c->x[0] = (uint64_t)self_va;
            c->x[1] = (uint64_t)(sp_va + 0x30u);
            c->x[2] = (uint64_t)sp_va;
            t38_call_ext(c, hle_game_02f518b0, 0x02f518b0ull, 0x02f4f3d4ull);
        } else {
            for (uint32_t i = 0u; i < nb2; i++, b += 0x40u) {
                m_st32(m, b + 0x10u, id0);
                m_st32(m, b + 0x14u, id1);
                m_st32(m, b + 0x18u, id2);
                m_st32(m, b + 0x1cu, id3);
            }
        }
        c->sp = saved_sp;
        return;
    }

    // In-range active branch (0x02f4ec9c..0x02f4f3d4)
    t38_spring_calc_ref_xf(c, self_va, sp_va + 0x30u, 0x00u);
    t38_xf_identity_mem(m, sp_va);
    t38_xf_inverse_impl(m, sp_va, sp_va + 0x30u);

    t38_spring_solve_02f4fbe0(c, self_va, ent, sp_va + 0x20u, sp_va + 0x30u, sp_va);

    float s9_rate = m_ldf32(m, set + 0x650u);
    float q_cur[4], q_tgt[4];
    t38_accum_bones_quat_bwd(m, self_va, 0x10u, q_cur);
    t38_accum_bones_quat_bwd(m, self_va, 0x00u, q_tgt);

    if ((prev_flags & 1u) == 0u) {
        m_stf32(m, self_va + 0x44u, s9_rate);
        m_st32(m, self_va + 0x48u, 0u);
        float diff_ang = t38_quat_diff_angle(m, q_tgt, q_cur);
        m_stf32(m, self_va + 0x4cu, diff_ang);
    }

    uint32_t st = m_ld32(m, self_va + 0x38u);
    if (st == 0u) {
        m_st32(m, self_va + 0x38u, 2u);
        uint32_t nb2 = m_ld32(m, self_va + 0x70u);
        uint32_t b   = m_ldp32(m, self_va + 0x78u);
        for (uint32_t i = 0u; i < nb2; i++, b += 0x40u) {
            m_st64(m, b + 0x10u, m_ld64(m, b + 0x00u));
            m_st64(m, b + 0x18u, m_ld64(m, b + 0x08u));
        }
    } else if (st == 1u) {
        m_st32(m, self_va + 0x38u, 2u);
        uint32_t nb2 = m_ld32(m, self_va + 0x70u);
        uint32_t b   = m_ldp32(m, self_va + 0x78u);
        for (uint32_t i = 0u; i < nb2; i++, b += 0x40u) {
            m_st64(m, b + 0x10u, 0ull);
            m_st64(m, b + 0x18u, 0x3f80000000000000ull);
        }
    } else if (st == 2u) {
        c->x[0] = (uint64_t)self_va;
        v_setf32_zero_hi(c, 0u, dt);
        v_setf32_zero_hi(c, 1u, m_ldf32(m, self_va + 0x44u));
        t38_call_ext(c, hle_game_02f51670, 0x02f51670ull, 0x02f4ef2cull);
    }

    float prog  = m_ldf32(m, self_va + 0x48u);
    float total = m_ldf32(m, self_va + 0x4cu);
    if (prog < total) {
        float q_now[4];
        t38_accum_bones_quat_bwd(m, self_va, 0x10u, q_now);

        float step_ang = t38_quat_diff_angle_v2(m, q_cur, q_now);
        float new_prog = m_ldf32(m, self_va + 0x48u) + step_ang;
        m_stf32(m, self_va + 0x48u, new_prog);

        float rem_ang = t38_quat_diff_angle_v3(m, q_now, q_tgt);
        float p_now   = m_ldf32(m, self_va + 0x48u);
        float t_now   = m_ldf32(m, self_va + 0x4cu);
        if ((t_now - p_now) > rem_ang) {
            p_now = t_now - rem_ang;
            m_stf32(m, self_va + 0x48u, p_now);
        }
        float frac = p_now / t_now;
        float cl   = (frac < 0.0f) ? 0.0f : arm_fmin_f32(frac, 1.0f);
        float new_rate = s9_rate + ((1.0f - s9_rate) * cl);
        m_stf32(m, self_va + 0x44u, new_rate);
    } else {
        m_stf32(m, self_va + 0x44u, 1.0f);
    }

    c->x[0] = (uint64_t)self_va;
    c->x[1] = (uint64_t)(sp_va + 0x30u);
    c->x[2] = (uint64_t)sp_va;
    t38_call_ext(c, hle_game_02f518b0, 0x02f518b0ull, 0x02f4f3d4ull);
    c->sp = saved_sp;
}

// 22. 0x02f4a1a0 (97 insns): PhiveBoneConstraint::evalDriverPos (t18 cache-miss 1!)
ACNH_HOT void hle_game_02f4a1a0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    int32_t  drv_idx = (int32_t)(uint32_t)c->x[1];

    uint32_t res_va  = m_ldp32(m, self_va + 0x10u);
    uint32_t rcap    = m_ld32(m, res_va + 0x268u);
    uint32_t rptr    = m_ldp32(m, res_va + 0x270u);
    uint32_t desc_va = (rcap > (uint32_t)drv_idx)
                           ? (rptr + (uint32_t)((int64_t)drv_idx * 0x130LL))
                           : rptr;

    uint32_t bcap    = m_ld32(m, self_va + 0x20u);
    uint32_t bptr    = m_ldp32(m, self_va + 0x28u);
    int32_t  map_i   = (int32_t)m_ld32(m, desc_va + 0x48u);
    uint32_t map_va  = (bcap > (uint32_t)map_i)
                           ? (bptr + (uint32_t)((int64_t)map_i << 2))
                           : bptr;

    if ((int16_t)m_ld16(m, map_va + 0u) == -1) return;
    int32_t bone_id = (int16_t)m_ld16(m, map_va + 2u);
    if (bone_id == -1) return;

    int32_t mode = (int32_t)m_ld32(m, desc_va + 0x108u);
    float px, py, pz;
    if (mode == -1) {
        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)bone_id;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f4a234ull);
        uint32_t xf = (uint32_t)c->x[0];
        px = m_ldf32(m, xf + 0x10u);
        py = m_ldf32(m, xf + 0x14u);
        pz = m_ldf32(m, xf + 0x18u);
    } else if (mode == -2) {
        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)bone_id;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f4a228ull);
        uint32_t xf = (uint32_t)c->x[0];
        px = m_ldf32(m, xf + 0x10u);
        py = m_ldf32(m, xf + 0x14u);
        pz = m_ldf32(m, xf + 0x18u);
    } else {
        uint32_t ref_va = (bcap > (uint32_t)mode)
                              ? (bptr + (uint32_t)((int64_t)mode << 2))
                              : bptr;
        if ((int16_t)m_ld16(m, ref_va + 0u) == -1) return;
        int32_t ref_id = (int16_t)m_ld16(m, ref_va + 2u);
        if (ref_id == -1) return;

        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)ref_id;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f4a300ull);
        uint64_t ref_xf = c->x[0];

        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)bone_id;
        t38_call_ext(c, hle_game_02f57ac0, 0x02f57ac0ull, 0x02f4a310ull);
        uint64_t b_xf = c->x[0];

        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
        c->sp = (uint64_t)sp_va;
        c->x[0] = ref_xf;
        c->x[1] = (uint64_t)sp_va;
        c->x[2] = b_xf + 0x10ull;
        t38_call_ext(c, hle_game_02f46fa0, 0x02f46fa0ull, 0x02f4a320ull);
        px = m_ldf32(m, sp_va + 0u);
        py = m_ldf32(m, sp_va + 4u);
        pz = m_ldf32(m, sp_va + 8u);
        c->sp = saved_sp;
    }

    uint32_t fcap = m_ld32(m, self_va + 0x50u);
    uint32_t fptr = m_ldp32(m, self_va + 0x58u);
    uint32_t fva  = (fcap > (uint32_t)drv_idx) ? (fptr + (uint32_t)(int64_t)drv_idx) : fptr;
    m_st8(m, fva, (uint8_t)(m_ld8(m, fva) | 2u));

    uint32_t ccap = m_ld32(m, self_va + 0x40u);
    uint32_t cptr = m_ldp32(m, self_va + 0x48u);
    uint32_t cva  = (ccap > (uint32_t)drv_idx)
                        ? (cptr + (uint32_t)((int64_t)drv_idx * 0x1cLL))
                        : cptr;
    m_stf32(m, cva + 0x0cu, px - m_ldf32(m, desc_va + 0x68u));
    m_stf32(m, cva + 0x10u, py - m_ldf32(m, desc_va + 0x6cu));
    m_stf32(m, cva + 0x14u, pz - m_ldf32(m, desc_va + 0x70u));
}

// ============================================================================
// Group C: LookAt COLD Callees & Helpers (7 PCs)
// ============================================================================

// 23. 0x02f565d0 (25 insns): PhiveModel::findBoneIdxById(model, u16_id) -> packed (idx<<16)|id or 0xffffffff
static ACNH_HOT uint32_t t38_find_bone_idx_02f565d0(const uint8_t *m, uint32_t model_va, uint16_t id) {
    int32_t cnt = (int32_t)m_ld32(m, model_va + 0x08u);
    if (cnt < 1) return 0xffffffffu;
    uint32_t arr = m_ldp32(m, model_va + 0x10u);
    for (int32_t i = 0; i < cnt; i++) {
        if (m_ld16(m, arr + ((uint32_t)i << 1)) == id) {
            return (((uint32_t)i & 0xffffu) << 16) | (uint32_t)id;
        }
    }
    return 0xffffffffu;
}

ACNH_HOT void hle_game_02f565d0(Cpu *c) {
    uint32_t r = t38_find_bone_idx_02f565d0(c->mem, (uint32_t)c->x[0], (uint16_t)c->x[1]);
    c->x[0] = (uint64_t)r;
}

// 24. 0x02f56fa0 (178 insns): PhiveModel::blendBoneXf(model, xf_a, xf_b, bone_idx, do_rot, do_pos, t)
static ACNH_HOT void t38_blend_bone_xf_02f56fa0(Cpu *c, uint32_t model_va, uint32_t xfa_va, uint32_t xfb_va,
                                       int32_t bone_idx, uint32_t do_rot, uint32_t do_pos, float t) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x00: pos/scale scratch (12B), sp_va+0x10: q_slerp (16B) / BoneId pair (4B),
    // sp_va+0x20: mat34 (48B)

    if ((do_rot & 1u) != 0u && (do_pos & 1u) != 0u) {
        v_setf32_zero_hi(c, 0u, t);
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = (uint64_t)xfa_va;
        c->x[2] = (uint64_t)xfb_va;
        t38_call_ext(c, hle_game_02a10870, 0x02a10870ull, 0x02f56ff8ull);

        float ax = m_ldf32(m, xfa_va + 0x10u), ay = m_ldf32(m, xfa_va + 0x14u), az = m_ldf32(m, xfa_va + 0x18u);
        float bx = m_ldf32(m, xfb_va + 0x10u), by = m_ldf32(m, xfb_va + 0x14u), bz = m_ldf32(m, xfb_va + 0x18u);
        float px = ax + ((bx - ax) * t);
        float py = ay + ((by - ay) * t);
        float pz = az + ((bz - az) * t);

        float qx = m_ldf32(m, sp_va + 0x10u), qy = m_ldf32(m, sp_va + 0x14u);
        float qz = m_ldf32(m, sp_va + 0x18u), qw = m_ldf32(m, sp_va + 0x1cu);
        float w2 = qw + qw, x2 = qx + qx, y2 = qy + qy, z2 = qz + qz;
        float yy = qy * y2, yz = y2 * qz, xy = qy * x2, xx = qx * x2, xz = qz * x2;
        float yw = qy * w2, xw = qx * w2, zz = qz * z2, zw = qz * w2;

        float r00 = (1.0f - yy) - zz;
        float r01 = xy - zw;
        float r02 = xz + yw;
        float r10 = xy + zw;
        float r11 = (1.0f - xx) - zz;
        float r12 = yz - xw;
        float r20 = xz - yw;
        float r21 = yz + xw;
        float r22 = (1.0f - xx) - yy;

        m_stf32(m, sp_va + 0x20u, r00); m_stf32(m, sp_va + 0x24u, r01);
        m_stf32(m, sp_va + 0x28u, r02); m_stf32(m, sp_va + 0x2cu, px);
        m_stf32(m, sp_va + 0x30u, r10); m_stf32(m, sp_va + 0x34u, r11);
        m_stf32(m, sp_va + 0x38u, r12); m_stf32(m, sp_va + 0x3cu, py);
        m_stf32(m, sp_va + 0x40u, r20); m_stf32(m, sp_va + 0x44u, r21);
        m_stf32(m, sp_va + 0x48u, r22); m_stf32(m, sp_va + 0x4cu, pz);
    } else {
        uint32_t owner  = m_ldp32(m, model_va + 0x28u);
        int32_t  sidx   = (int16_t)m_ld16(m, model_va + 0x30u);
        uint32_t arr    = m_ldp32(m, owner + 0x38u);
        uint64_t sub64  = m_ld64(m, m_ldp32(m, arr + (uint32_t)((int64_t)sidx << 3)));
        uint32_t cap    = m_ld32(m, model_va + 0x08u);
        uint32_t map_p  = m_ldp32(m, model_va + 0x10u);
        int64_t  midx   = (cap > (uint32_t)bone_idx) ? (int64_t)bone_idx : 0LL;
        int32_t  b_id   = (int16_t)m_ld16(m, map_p + (uint32_t)(midx << 1));
        uint64_t vfn60  = m_ld64(m, m_ldp32(m, (uint32_t)sub64) + 0x60u);

        c->x[0] = sub64;
        c->x[1] = (uint64_t)(sp_va + 0x20u);
        c->x[2] = (uint64_t)sp_va;
        c->x[3] = (uint64_t)(uint32_t)b_id;
        t38_call(c, vfn60, 0x02f570f8ull);

        if ((do_rot & 1u) != 0u) {
            uint32_t tx_u = m_ld32(m, sp_va + 0x2cu);
            uint32_t ty_u = m_ld32(m, sp_va + 0x3cu);
            uint32_t tz_u = m_ld32(m, sp_va + 0x4cu);
            m_st32(m, sp_va + 0x00u, tx_u);
            m_st32(m, sp_va + 0x04u, ty_u);
            m_st32(m, sp_va + 0x08u, tz_u);

            v_setf32_zero_hi(c, 0u, t);
            c->x[0] = (uint64_t)(sp_va + 0x10u);
            c->x[1] = (uint64_t)xfa_va;
            c->x[2] = (uint64_t)xfb_va;
            t38_call_ext(c, hle_game_02a10870, 0x02a10870ull, 0x02f57124ull);

            float qx = m_ldf32(m, sp_va + 0x10u), qy = m_ldf32(m, sp_va + 0x14u);
            float qz = m_ldf32(m, sp_va + 0x18u), qw = m_ldf32(m, sp_va + 0x1cu);
            float x2 = qx + qx, y2 = qy + qy, z2 = qz + qz, w2 = qw + qw;
            float zz = qz * z2, yy = qy * y2, xx = qx * x2;
            float xy = qy * x2, xz = qz * x2, yz = y2 * qz;
            float zw = qz * w2, xw = qx * w2, yw = qy * w2;

            m_st32(m, sp_va + 0x2cu, tx_u);
            m_st32(m, sp_va + 0x3cu, ty_u);
            m_st32(m, sp_va + 0x4cu, tz_u);

            m_stf32(m, sp_va + 0x20u, (1.0f - yy) - zz);
            m_stf32(m, sp_va + 0x24u, xy - zw);
            m_stf32(m, sp_va + 0x28u, xz + yw);
            m_stf32(m, sp_va + 0x30u, xy + zw);
            m_stf32(m, sp_va + 0x34u, (1.0f - xx) - zz);
            m_stf32(m, sp_va + 0x38u, yz - xw);
            m_stf32(m, sp_va + 0x40u, xz - yw);
            m_stf32(m, sp_va + 0x44u, yz + xw);
            m_stf32(m, sp_va + 0x48u, (1.0f - xx) - yy);
        } else if ((do_pos & 1u) != 0u) {
            float ax = m_ldf32(m, xfa_va + 0x10u), ay = m_ldf32(m, xfa_va + 0x14u), az = m_ldf32(m, xfa_va + 0x18u);
            float bx = m_ldf32(m, xfb_va + 0x10u), by = m_ldf32(m, xfb_va + 0x14u), bz = m_ldf32(m, xfb_va + 0x18u);
            float px = ax + ((bx - ax) * t);
            float py = ay + ((by - ay) * t);
            float pz = az + ((bz - az) * t);
            m_stf32(m, sp_va + 0x00u, px); m_stf32(m, sp_va + 0x04u, py); m_stf32(m, sp_va + 0x08u, pz);
            m_stf32(m, sp_va + 0x2cu, px); m_stf32(m, sp_va + 0x3cu, py); m_stf32(m, sp_va + 0x4cu, pz);
        }
    }

    uint32_t cap   = m_ld32(m, model_va + 0x08u);
    uint32_t map_p = m_ldp32(m, model_va + 0x10u);
    int64_t  midx  = (cap > (uint32_t)bone_idx) ? (int64_t)bone_idx : 0LL;
    uint16_t b_id  = m_ld16(m, map_p + (uint32_t)(midx << 1));
    uint16_t s_id  = m_ld16(m, model_va + 0x30u);

    m_st16(m, sp_va + 0x10u, s_id);
    m_st16(m, sp_va + 0x12u, b_id);

    c->x[0] = m_ld64(m, model_va + 0x28u);
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = (uint64_t)(sp_va + 0x20u);
    c->x[3] = m_ld64(m, 0x042d17a8u);
    t38_call_ext(c, hle_game_02ab6b50, 0x02ab6b50ull, 0x02f57248ull);
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02f56fa0(Cpu *c) {
    t38_blend_bone_xf_02f56fa0(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2],
                               (int32_t)(uint32_t)c->x[3], (uint32_t)c->x[4], (uint32_t)c->x[5],
                               v_get_f32(c, 0u));
}

// 25. 0x02f48a10 (78 insns): LookAt::applyDirect(self)
ACNH_HOT void hle_game_02f48a10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t res_va  = m_ldp32(m, self_va + 0x10u);
    int32_t  cnt     = (int32_t)m_ld32(m, res_va + 0x290u);
    if (cnt < 1) return;

    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t wcap = m_ld32(m, self_va + 0x30u);
        uint32_t wptr = m_ldp32(m, self_va + 0x38u);
        uint32_t wva  = (i < wcap) ? (wptr + (i << 3)) : wptr;
        if (!(m_ldf32(m, wva + 4u) > 0.0f)) continue;

        uint32_t r2   = m_ldp32(m, self_va + 0x10u);
        uint32_t dcap = m_ld32(m, r2 + 0x2e0u);
        uint32_t dptr = m_ldp32(m, r2 + 0x2e8u);
        uint32_t dva  = (i < dcap) ? (dptr + (i * 0xd0u)) : dptr;
        int32_t  bidx = (int32_t)m_ld32(m, dva + 0x48u);
        if (bidx < 0) continue;
        int32_t  bcap = (int32_t)m_ld32(m, self_va + 0x20u);
        if (bidx >= bcap) continue;

        uint32_t bptr = m_ldp32(m, self_va + 0x28u);
        uint32_t mapv = ((uint32_t)bcap > (uint32_t)bidx)
                            ? (bptr + (uint32_t)((int64_t)bidx << 2))
                            : bptr;
        uint32_t do_rot = 0u, do_pos = 0u;
        if (r2 != 0u) {
            do_rot = (~m_ld32(m, dva + 0xc8u)) >> 31;
            do_pos = (~m_ld32(m, dva + 0x88u)) >> 31;
        }
        if ((int16_t)m_ld16(m, mapv + 0u) == -1) continue;
        int32_t bid = (int16_t)m_ld16(m, mapv + 2u);
        if (bid == -1) continue;

        uint64_t skel64  = m_ld64(m, self_va + 0x08u);
        uint64_t model64 = m_ld64(m, (uint32_t)skel64 + 0x08u);
        c->x[0] = skel64;
        c->x[1] = (uint64_t)(int64_t)bid;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f48ae8ull);
        uint64_t xf_va = c->x[0];

        c->x[0] = model64;
        c->x[1] = xf_va;
        c->x[2] = (uint64_t)(int64_t)(int16_t)m_ld16(m, mapv + 2u);
        c->x[3] = (uint64_t)do_rot;
        c->x[4] = (uint64_t)do_pos;
        t38_call_ext(c, hle_game_02f56d70, 0x02f56d70ull, 0x02f48b00ull);
    }
}

// 26. 0x02f48b50 (120 insns): LookAt::applyBlend(self, other, blend_t)
ACNH_HOT void hle_game_02f48b50(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t other_va = (uint32_t)c->x[1];
    float    blend_t  = v_get_f32(c, 0u);

    uint32_t res_va = m_ldp32(m, self_va + 0x10u);
    int32_t  cnt    = (int32_t)m_ld32(m, res_va + 0x290u);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t wcap = m_ld32(m, self_va + 0x30u);
        uint32_t wptr = m_ldp32(m, self_va + 0x38u);
        uint32_t wva  = (i < wcap) ? (wptr + (i << 3)) : wptr;
        if (!(m_ldf32(m, wva + 4u) > 0.0f)) continue;

        uint32_t skel  = m_ldp32(m, self_va + 0x08u);
        uint32_t r2    = m_ldp32(m, self_va + 0x10u);
        uint32_t dcap  = m_ld32(m, r2 + 0x2e0u);
        uint32_t dptr  = m_ldp32(m, r2 + 0x2e8u);
        uint32_t dva   = (i < dcap) ? (dptr + (i * 0xd0u)) : dptr;
        int32_t  bidx  = (int32_t)m_ld32(m, dva + 0x48u);
        uint32_t bcap  = m_ld32(m, self_va + 0x20u);
        uint32_t bptr  = m_ldp32(m, self_va + 0x28u);
        uint32_t mapv  = (bcap > (uint32_t)bidx)
                             ? (bptr + (uint32_t)((int64_t)bidx << 2))
                             : bptr;
        uint32_t packed = m_ld32(m, mapv);
        int32_t  w21    = (int32_t)packed >> 16;

        uint32_t smod  = m_ldp32(m, skel + 0x08u);
        uint32_t scap  = m_ld32(m, smod + 0x08u);
        uint32_t smap  = m_ldp32(m, smod + 0x10u);
        int64_t  sidx  = (scap > (uint32_t)w21) ? (int64_t)w21 : 0LL;
        uint16_t rawid = m_ld16(m, smap + (uint32_t)(sidx << 1));

        uint32_t omod  = m_ldp32(m, m_ldp32(m, other_va + 0x08u) + 0x08u);
        uint32_t found = t38_find_bone_idx_02f565d0(m, omod, rawid);

        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(uint32_t)w21;
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f48c38ull);
        uint32_t xfa_va = (uint32_t)c->x[0];

        // If low16 == 0xffff OR high16 == 0xffff (cmn w23, #0x10000; b.hs): blend against rest pose
        if (((~found) & 0xffffu) == 0u || found >= 0xffff0000u) {
            t38_xf_identity_mem(m, sp_va);
            uint32_t mod_va = m_ldp32(m, m_ldp32(m, self_va + 0x08u) + 0x08u);
            t38_get_rest_bone_xf_02f56a30(c, mod_va, sp_va, w21);
            uint32_t mod_va2 = m_ldp32(m, m_ldp32(m, self_va + 0x08u) + 0x08u);
            t38_blend_bone_xf_02f56fa0(c, mod_va2, xfa_va, sp_va, w21, 1u, 1u, blend_t);
        } else {
            c->x[0] = m_ld64(m, other_va + 0x08u);
            c->x[1] = (uint64_t)(uint32_t)((int32_t)found >> 16);
            t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f48c50ull);
            uint32_t xfb_va = (uint32_t)c->x[0];

            uint32_t mod_va = m_ldp32(m, m_ldp32(m, self_va + 0x08u) + 0x08u);
            uint32_t r3     = m_ldp32(m, self_va + 0x10u);
            uint32_t do_rot = 0u, do_pos = 0u;
            if (r3 != 0u) {
                uint32_t dcap2 = m_ld32(m, r3 + 0x2e0u);
                uint32_t dptr2 = m_ldp32(m, r3 + 0x2e8u);
                uint32_t dva2  = (i < dcap2) ? (dptr2 + (i * 0xd0u)) : dptr2;
                do_rot = (~m_ld32(m, dva2 + 0xc8u)) >> 31;
                do_pos = (~m_ld32(m, dva2 + 0x88u)) >> 31;
            }
            t38_blend_bone_xf_02f56fa0(c, mod_va, xfa_va, xfb_va, w21, do_rot, do_pos, blend_t);
        }
    }
    c->sp = saved_sp;
}

// 27. 0x02f48d30 (104 insns): LookAt::updateWeights(self, step) -> bool(max_w != 0)
ACNH_HOT void hle_game_02f48d30(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    float    step    = v_get_f32(c, 0u);
    float    max_w   = 0.0f;

    uint32_t res_va = m_ldp32(m, self_va + 0x10u);
    if (res_va != 0u) {
        int32_t cnt = (int32_t)m_ld32(m, res_va + 0x290u);
        if (cnt >= 1) {
            uint32_t flags = m_ld32(m, self_va + 0x18u);
            uint32_t cap   = m_ld32(m, self_va + 0x30u);
            uint32_t ptr   = m_ldp32(m, self_va + 0x38u);
            if ((flags & 0x41u) == 1u) {
                for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
                    uint32_t ent = (i < cap) ? (ptr + (i << 3)) : ptr;
                    uint8_t  b   = m_ld8(m, ent);
                    float    tgt = (((~b) & 3u) == 0u && ((b & 0x0cu) != 0u)) ? 1.0f : 0.0f;
                    float    cur = m_ldf32(m, ent + 4u);
                    if (cur < tgt) {
                        float nxt = cur + step;
                        uint32_t clamp = (nxt >= tgt) || (nxt < cur);
                        m_stf32(m, ent + 4u, clamp ? tgt : nxt);
                    } else if (cur > tgt) {
                        float nxt = cur - step;
                        uint32_t clamp = (nxt <= tgt) || (cur < nxt);
                        m_stf32(m, ent + 4u, clamp ? tgt : nxt);
                    }
                    cap = m_ld32(m, self_va + 0x30u);
                    ptr = m_ldp32(m, self_va + 0x38u);
                    uint32_t ent2 = (i < cap) ? (ptr + (i << 3)) : ptr;
                    float    nw   = m_ldf32(m, ent2 + 4u);
                    max_w = (max_w > nw) ? max_w : nw;
                }
            } else {
                for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
                    uint32_t ent = (i < cap) ? (ptr + (i << 3)) : ptr;
                    float    cur = m_ldf32(m, ent + 4u);
                    if (cur < 0.0f) {
                        float nxt = cur + step;
                        uint32_t clamp = (nxt >= 0.0f) || (nxt < cur);
                        m_stf32(m, ent + 4u, clamp ? 0.0f : nxt);
                    } else if (cur > 0.0f) {
                        float nxt = cur - step;
                        uint32_t clamp = (nxt <= 0.0f) || (cur < nxt);
                        m_stf32(m, ent + 4u, clamp ? 0.0f : nxt);
                    }
                    cap = m_ld32(m, self_va + 0x30u);
                    ptr = m_ldp32(m, self_va + 0x38u);
                    uint32_t ent2 = (i < cap) ? (ptr + (i << 3)) : ptr;
                    float    nw   = m_ldf32(m, ent2 + 4u);
                    max_w = (max_w > nw) ? max_w : nw;
                }
            }
        }
    }
    c->x[0] = (max_w != 0.0f) ? 1ull : 0ull;
}

// 28. 0x02f48ed0 (159 insns): LookAt::applyOverride(self) -> direct-calls hle_game_02f59530!
ACNH_HOT void hle_game_02f48ed0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t res_va  = m_ldp32(m, self_va + 0x10u);
    int32_t  cnt     = (int32_t)m_ld32(m, res_va + 0x218u);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x00: PhiveXf (28B), sp_va+0x20: Quat (16B)

    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t ocap = m_ld32(m, self_va + 0x40u);
        uint32_t optr = m_ldp32(m, self_va + 0x48u);
        uint32_t ova  = (i < ocap) ? (optr + (i * 0x1cu)) : optr;
        if (m_ld8(m, ova + 0x18u) == 0u) continue;

        uint32_t r2   = m_ldp32(m, self_va + 0x10u);
        uint32_t dcap = m_ld32(m, r2 + 0x268u);
        uint32_t dptr = m_ldp32(m, r2 + 0x270u);
        uint32_t dva  = (i < dcap) ? (dptr + (i * 0x130u)) : dptr;
        int32_t  bidx = (int32_t)m_ld32(m, dva + 0x48u);
        uint32_t bcap = m_ld32(m, self_va + 0x20u);
        uint32_t bptr = m_ldp32(m, self_va + 0x28u);
        uint32_t mapv = (bcap > (uint32_t)bidx)
                            ? (bptr + (uint32_t)((int64_t)bidx << 2))
                            : bptr;
        if ((int16_t)m_ld16(m, mapv + 0u) == -1) continue;
        if ((int16_t)m_ld16(m, mapv + 2u) == -1) continue;

        float tx = m_ldf32(m, ova + 0x0cu) + m_ldf32(m, dva + 0x68u);
        float ty = m_ldf32(m, ova + 0x10u) + m_ldf32(m, dva + 0x6cu);
        float tz = m_ldf32(m, ova + 0x14u) + m_ldf32(m, dva + 0x70u);

        // Direct call to hle_game_02f59530!
        c->x[0] = (uint64_t)(sp_va + 0x20u);
        c->x[1] = (uint64_t)ova;
        c->x[2] = (uint64_t)(dva + 0xb8u);
        c->x[3] = (uint64_t)(dva + 0xe0u);
        c->x[4] = (uint64_t)(dva + 0x120u);
        hle_game_02f59530(c);

        float ox = 0.0f, oy = 0.0f, oz = 0.0f, ow = 1.0f;
        if ((c->x[0] & 1ull) != 0ull) {
            float s6  = m_ldf32(m, sp_va + 0x20u);
            float s5  = m_ldf32(m, sp_va + 0x24u);
            float s18 = m_ldf32(m, sp_va + 0x28u);
            float s17 = m_ldf32(m, sp_va + 0x2cu);
            float s7  = m_ldf32(m, dva + 0x90u);
            float s16 = m_ldf32(m, dva + 0x94u);
            float s3  = m_ldf32(m, dva + 0x98u);
            float s4  = m_ldf32(m, dva + 0x9cu);

            ow = (((s4 * s17) - (s7 * s6)) - (s16 * s5)) - (s3 * s18);
            ox = (((s17 * s7) + (s4 * s6)) + (s16 * s18)) - (s5 * s3);
            oy = (s6 * s3) + ((s17 * s16) + ((s4 * s5) - (s7 * s18)));
            oz = (s17 * s3) + (((s7 * s5) + (s4 * s18)) - (s6 * s16));
        }
        m_stf32(m, sp_va + 0x20u, ox);
        m_stf32(m, sp_va + 0x24u, oy);
        m_stf32(m, sp_va + 0x28u, oz);
        m_stf32(m, sp_va + 0x2cu, ow);

        t38_xf_identity_mem(m, sp_va);
        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, mapv + 2u);
        t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f49064ull);

        m_stf32(m, sp_va + 0x00u, ox);
        m_stf32(m, sp_va + 0x04u, oy);
        m_stf32(m, sp_va + 0x08u, oz);
        m_stf32(m, sp_va + 0x0cu, ow);
        m_stf32(m, sp_va + 0x10u, tx);
        m_stf32(m, sp_va + 0x14u, ty);
        m_stf32(m, sp_va + 0x18u, tz);

        c->x[0] = m_ld64(m, self_va + 0x08u);
        c->x[1] = (uint64_t)(int64_t)(int16_t)m_ld16(m, mapv + 2u);
        c->x[2] = (uint64_t)sp_va;
        t38_call_ext(c, hle_game_02f57fe0, 0x02f57fe0ull, 0x02f49094ull);

        if ((int16_t)m_ld16(m, mapv + 0u) != -1) {
            int32_t bid2 = (int16_t)m_ld16(m, mapv + 2u);
            if (bid2 != -1) {
                uint64_t skel64  = m_ld64(m, self_va + 0x08u);
                uint64_t model64 = m_ld64(m, (uint32_t)skel64 + 0x08u);
                c->x[0] = skel64;
                c->x[1] = (uint64_t)(int64_t)bid2;
                t38_call_ext(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f490b8ull);
                uint64_t xf_va = c->x[0];

                c->x[0] = model64;
                c->x[1] = xf_va;
                c->x[2] = (uint64_t)(int64_t)(int16_t)m_ld16(m, mapv + 2u);
                c->x[3] = 1ull;
                c->x[4] = 1ull;
                t38_call_ext(c, hle_game_02f56d70, 0x02f56d70ull, 0x02f490d0ull);
            }
        }

        uint32_t fcap = m_ld32(m, self_va + 0x50u);
        uint32_t fptr = m_ldp32(m, self_va + 0x58u);
        uint32_t fva  = (i < fcap) ? (fptr + i) : fptr;
        m_st8(m, fva, (uint8_t)(m_ld8(m, fva) | 3u));
    }
    c->sp = saved_sp;
}

// 29. 0x02f58110 (29 insns): PhiveSkel::resetBoneToRest(skel, bone_idx)
ACNH_HOT void hle_game_02f58110(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    int32_t  bidx    = (int32_t)(uint32_t)c->x[1];

    t38_call_ext(c, hle_game_02f57ed0, 0x02f57ed0ull, 0x02f5812cull);

    uint32_t cap  = m_ld32(m, self_va + 0x10u);
    uint32_t ptr  = m_ldp32(m, self_va + 0x18u);
    uint32_t xfv  = (cap > (uint32_t)bidx)
                        ? (ptr + (uint32_t)((int64_t)bidx * 0x1cLL))
                        : ptr;
    uint32_t mod  = m_ldp32(m, self_va + 0x08u);
    t38_get_rest_bone_xf_02f56a30(c, mod, xfv, bidx);

    uint32_t fcap = m_ld32(m, self_va + 0x30u);
    uint32_t fptr = m_ldp32(m, self_va + 0x38u);
    uint32_t fva  = (fcap > (uint32_t)bidx) ? (fptr + (uint32_t)(int64_t)bidx) : fptr;
    m_st8(m, fva, 2u);
    m_st8(m, self_va + 0x40u, 0u);
}

// ============================================================================
// Group D: ASModelCalcCallback & ASSkelBlender (17 PCs)
// ============================================================================

// Fast-path delegate isBound() virtual call ([[dlg]+0x10](dlg)):
// 0x02664fd0 is the empty-delegate stub (`mov w0, wzr; ret`).
ACNH_ALWAYS_INLINE uint32_t t38_dlg_is_bound(Cpu *c, uint32_t dlg_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, dlg_va) + 0x10u);
    if (__builtin_expect(vfn == 0x02664fd0ull, 1)) {
        return 0u;
    }
    c->x[0] = (uint64_t)dlg_va;
    t38_call(c, vfn, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
}

// Fast-path delegate invoke ([[dlg]+0x00](dlg, arg)):
// 0x02664fc0 is the empty-delegate no-op (`ret`).
ACNH_ALWAYS_INLINE void t38_dlg_invoke(Cpu *c, uint32_t dlg_va, uint64_t arg, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, dlg_va));
    if (__builtin_expect(vfn == 0x02664fc0ull, 0)) {
        return;
    }
    c->x[0] = (uint64_t)dlg_va;
    c->x[1] = arg;
    t38_call(c, vfn, ret_lr);
}

// Shared core for 0x02668b60 (save: voff=0x60) & 0x02668d20 (restore: voff=0x48)
static ACNH_HOT void t38_cb_bone_xfs_sync(Cpu *c, uint32_t cb_va, uint32_t use_mask,
                                 uint32_t voff, uint64_t lr_unmasked, uint64_t lr_masked) {
    const uint8_t *m = c->mem;
    uint32_t mgr_va  = m_ldp32(m, cb_va + 0x160u);
    int32_t  n_mod   = (int32_t)m_ld32(m, mgr_va + 0x30u);
    if (n_mod < 1) return;

    if ((use_mask & 1u) == 0u) {
        for (uint32_t mi = 0u; mi < (uint32_t)n_mod; mi++) {
            uint32_t mgr2 = m_ldp32(m, cb_va + 0x160u);
            uint32_t arr  = m_ldp32(m, mgr2 + 0x38u);
            uint64_t sm64 = m_ld64(m, m_ldp32(m, arr + (mi << 3)));
            if (sm64 == 0ull) continue;
            uint32_t ecap = m_ld32(m, cb_va + 0x08u);
            uint32_t eptr = m_ldp32(m, cb_va + 0x10u);
            uint32_t eva  = (mi < ecap) ? (eptr + (mi << 4)) : eptr;
            uint32_t cnt  = m_ld32(m, eva + 0x00u);
            if (cnt == 0u) continue;
            uint32_t bptr = m_ldp32(m, eva + 0x08u);
            for (uint32_t j = 0u; j < cnt; j++) {
                uint32_t base = bptr + j * 0x60u;
                uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)sm64) + voff);
                c->x[0] = sm64;
                c->x[1] = (uint64_t)(base + 0x20u);
                c->x[2] = (uint64_t)(base + 0x50u);
                c->x[3] = (uint64_t)j;
                t38_call(c, vfn, lr_unmasked);
            }
        }
    } else {
        for (uint32_t mi = 0u; mi < (uint32_t)n_mod; mi++) {
            uint32_t mgr2 = m_ldp32(m, cb_va + 0x160u);
            uint32_t arr  = m_ldp32(m, mgr2 + 0x38u);
            uint64_t sm64 = m_ld64(m, m_ldp32(m, arr + (mi << 3)));
            if (sm64 == 0ull) continue;
            uint32_t ecap = m_ld32(m, cb_va + 0x08u);
            uint32_t eptr = m_ldp32(m, cb_va + 0x10u);
            uint32_t eva  = (mi < ecap) ? (eptr + (mi << 4)) : eptr;
            uint32_t cnt  = m_ld32(m, eva + 0x00u);
            if (cnt == 0u) continue;
            uint32_t bptr = m_ldp32(m, eva + 0x08u);
            for (uint32_t j = 0u; j < cnt; j++) {
                uint32_t ecap2 = m_ld32(m, cb_va + 0x08u);
                uint32_t eptr2 = m_ldp32(m, cb_va + 0x10u);
                uint32_t eva2  = (mi < ecap2) ? (eptr2 + (mi << 4)) : eptr2;
                uint32_t bcap  = m_ld32(m, eva2 + 0x00u);
                uint32_t barr  = m_ldp32(m, eva2 + 0x08u);
                uint32_t dlg   = (j < bcap) ? (barr + j * 0x60u) : barr;
                if (t38_dlg_is_bound(c, dlg, lr_masked - 0x20ull) != 0u) {
                    uint32_t base = bptr + j * 0x60u;
                    uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)sm64) + voff);
                    c->x[0] = sm64;
                    c->x[1] = (uint64_t)(base + 0x20u);
                    c->x[2] = (uint64_t)(base + 0x50u);
                    c->x[3] = (uint64_t)j;
                    t38_call(c, vfn, lr_masked);
                }
            }
        }
    }
}

// 30. 0x02668b60 (111 insns): ModelCalcCallback::saveBoneXfs(cb, use_mask)
ACNH_HOT void hle_game_02668b60(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t cb_va = (uint32_t)c->x[0];
    uint32_t umask = (uint32_t)c->x[1];
    if (m_ld64(m, cb_va + 0x160u) == 0ull) return;
    if ((umask & 1u) != 0u && m_ld8(m, cb_va + 0x171u) == 0u) return;
    t38_cb_bone_xfs_sync(c, cb_va, umask, 0x60u, 0x02668c18ull, 0x02668ce4ull);
    m_st8(m, cb_va + 0x170u, 1u);
}

// 31. 0x02668d20 (111 insns): ModelCalcCallback::restoreBoneXfs(cb, use_mask)
ACNH_HOT void hle_game_02668d20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cb_va   = (uint32_t)c->x[0];
    uint32_t umask   = (uint32_t)c->x[1];
    if (m_ld64(m, cb_va + 0x160u) == 0ull) return;
    if (m_ld8(m, cb_va + 0x170u) == 0u) return;
    if ((umask & 1u) != 0u && m_ld8(m, cb_va + 0x171u) == 0u) return;
    t38_cb_bone_xfs_sync(c, cb_va, umask, 0x48u, 0x02668de0ull, 0x02668eacull);
}

// 32. 0x02668ee0 (79 insns): ModelCalcCallback::applyBoneCallbacks(cb)
ACNH_HOT void hle_game_02668ee0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t cb_va = (uint32_t)c->x[0];
    if (m_ld8(m, cb_va + 0x171u) == 0u) return;
    uint32_t mgr_va = m_ldp32(m, cb_va + 0x160u);
    if (mgr_va == 0u) return;
    int32_t n_mod = (int32_t)m_ld32(m, mgr_va + 0x30u);
    if (n_mod < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x00: { ptr(sp_va+0x20), -1 }, sp_va+0x10: scale(12B), sp_va+0x20: mat34(48B)

    for (uint32_t mi = 0u; mi < (uint32_t)n_mod; mi++) {
        uint32_t mgr2 = m_ldp32(m, cb_va + 0x160u);
        uint32_t arr  = m_ldp32(m, mgr2 + 0x38u);
        uint64_t sm64 = m_ld64(m, m_ldp32(m, arr + (mi << 3)));
        if (sm64 == 0ull) continue;
        uint32_t ecap = m_ld32(m, cb_va + 0x08u);
        uint32_t eptr = m_ldp32(m, cb_va + 0x10u);
        uint32_t eva  = (mi < ecap) ? (eptr + (mi << 4)) : eptr;
        uint32_t cnt  = m_ld32(m, eva + 0x00u);
        if (cnt == 0u) continue;
        uint32_t dlg = m_ldp32(m, eva + 0x08u);
        for (uint32_t j = 0u; j < cnt; j++, dlg += 0x60u) {
            if (t38_dlg_is_bound(c, dlg, 0x02668f88ull) != 0u) {
                m_st64(m, sp_va + 0x00u, (uint64_t)(sp_va + 0x20u));
                m_st32(m, sp_va + 0x08u, 0xffffffffu);

                uint64_t vget = m_ld64(m, m_ldp32(m, (uint32_t)sm64) + 0x60u);
                c->x[0] = sm64;
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                c->x[2] = (uint64_t)(sp_va + 0x10u);
                c->x[3] = (uint64_t)j;
                t38_call(c, vget, 0x02668fb0ull);

                t38_dlg_invoke(c, dlg, (uint64_t)sp_va, 0x02668fc4ull);

                uint64_t vset = m_ld64(m, m_ldp32(m, (uint32_t)sm64) + 0x48u);
                c->x[0] = sm64;
                c->x[1] = (uint64_t)(sp_va + 0x20u);
                c->x[2] = (uint64_t)(sp_va + 0x10u);
                c->x[3] = (uint64_t)j;
                t38_call(c, vset, 0x02668fe0ull);
            }
        }
    }
    c->sp = saved_sp;
}

// 33. 0x02669020 (118 insns): ModelCalcCallback::syncSavedBones(cb)
ACNH_HOT void hle_game_02669020(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t cb_va = (uint32_t)c->x[0];
    if (m_ld8(m, cb_va + 0x170u) != 0u) {
        if (m_ld8(m, cb_va + 0x171u) == 0u) return;
        if (m_ld64(m, cb_va + 0x160u) == 0ull) return;
        t38_cb_bone_xfs_sync(c, cb_va, 1u, 0x48u, 0x02669120ull, 0x02669120ull);
    } else {
        if (m_ld64(m, cb_va + 0x160u) == 0ull) return;
        t38_cb_bone_xfs_sync(c, cb_va, 0u, 0x60u, 0x026691bcull, 0x026691bcull);
        m_st8(m, cb_va + 0x170u, 1u);
    }
}

// 34. 0x02669200 (14 insns): ModelCalcCallback::calcMidBase(cb)
ACNH_HOT void hle_game_02669200(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cb_va   = (uint32_t)c->x[0];
    if (m_ld8(m, cb_va + 0x171u) != 0u || m_ld8(m, cb_va + 0x172u) != 0u) {
        c->x[0] = (uint64_t)cb_va;
        hle_game_02669020(c);
    }
    c->x[0] = (uint64_t)cb_va;
    hle_game_02668ee0(c);
}

// 35. 0x02669240 (23 insns): ModelCalcCallback::calcPre(cb, arg)
ACNH_HOT void hle_game_02669240(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cb_va   = (uint32_t)c->x[0];
    uint64_t arg64   = c->x[1];
    uint64_t vfn40   = m_ld64(m, m_ldp32(m, cb_va) + 0x40u);
    if (__builtin_expect(vfn40 != 0x01047b30ull, 0)) {
        c->x[0] = (uint64_t)cb_va;
        c->x[1] = arg64;
        t38_call(c, vfn40, 0x02669260ull);
    }
    uint32_t dlg = cb_va + 0x18u;
    if (t38_dlg_is_bound(c, dlg, 0x02669270ull) != 0u) {
        t38_dlg_invoke(c, dlg, arg64, c->x[30]);
    }
}

// 36. 0x026692a0 (68 insns): ModelCalcCallback::calcMid(cb, arg)
ACNH_HOT void hle_game_026692a0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t cb_va = (uint32_t)c->x[0];
    uint64_t arg64 = c->x[1];
    uint64_t vfn48 = m_ld64(m, m_ldp32(m, cb_va) + 0x48u);
    c->x[0] = (uint64_t)cb_va;
    c->x[1] = arg64;
    if (__builtin_expect(vfn48 == 0x02664f90ull, 1)) {
        hle_game_02664f90(c);
    } else if (vfn48 == 0x02669200ull) {
        hle_game_02669200(c);
    } else {
        t38_call(c, vfn48, 0x026692c4ull);
    }
    if (m_ld8(m, cb_va + 0x172u) != 0u) {
        static const uint64_t k_lr_is[4]  = { 0x026692e0ull, 0x02669314ull, 0x02669348ull, 0x0266937cull };
        static const uint64_t k_lr_inv[4] = { 0x02669300ull, 0x02669334ull, 0x02669368ull, 0x0266939cull };
        for (uint32_t k = 0u; k < 4u; k++) {
            uint32_t dlg = cb_va + 0x38u + (k << 5);
            if (t38_dlg_is_bound(c, dlg, k_lr_is[k]) != 0u &&
                m_ld8(m, cb_va + 0x178u + k) != 0u) {
                t38_dlg_invoke(c, dlg, arg64, k_lr_inv[k]);
            }
        }
    }
    m_st32(m, cb_va + 0x174u, 0u);
}

// 37. 0x026693b0 (68 insns): ModelCalcCallback::calcPost(cb, arg)
ACNH_HOT void hle_game_026693b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t cb_va   = (uint32_t)c->x[0];
    uint64_t arg64   = c->x[1];
    uint64_t vfn50   = m_ld64(m, m_ldp32(m, cb_va) + 0x50u);
    if (__builtin_expect(vfn50 != 0x02669620ull && vfn50 != 0x02664fb0ull, 0)) {
        c->x[0] = (uint64_t)cb_va;
        c->x[1] = arg64;
        t38_call(c, vfn50, 0x026693d4ull);
    }
    static const uint64_t k_lr_is[4]  = { 0x026693e8ull, 0x0266941cull, 0x02669450ull, 0x02669484ull };
    static const uint64_t k_lr_inv[4] = { 0x02669408ull, 0x0266943cull, 0x02669470ull, 0x026694b0ull };
    for (uint32_t k = 0u; k < 4u; k++) {
        uint32_t dlg = cb_va + 0xb8u + (k << 5);
        if (t38_dlg_is_bound(c, dlg, k_lr_is[k]) != 0u &&
            m_ld8(m, cb_va + 0x178u + k) != 0u) {
            t38_dlg_invoke(c, dlg, arg64, (k == 3u) ? c->x[30] : k_lr_inv[k]);
        }
    }
}

// 38. 0x02664e40 (84 insns): ASModelCalcCallback::calcMidImpl(outer)
ACNH_HOT void hle_game_02664e40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t outer_va = (uint32_t)c->x[0];
    if (m_ld8(m, outer_va + 0xa4u) != 0u) {
        c->x[0] = (uint64_t)(outer_va + 0xb8u);
        if (m_ld8(m, outer_va + 0x2b9u) != 0u) {
            hle_game_02669200(c);
        } else {
            hle_game_02668ee0(c);
        }
        c->x[0] = m_ld64(m, outer_va + 0x70u);
        hle_game_02f27c80(c);
        c->x[0] = m_ld64(m, outer_va + 0x70u);
        hle_game_02f27d20(c);
    } else {
        c->x[0] = (uint64_t)(outer_va + 0xb8u);
        hle_game_02669200(c);
    }

    static const uint64_t k_lr_is[4]  = { 0x02664ea0ull, 0x02664ed4ull, 0x02664f08ull, 0x02664f3cull };
    static const uint64_t k_lr_inv[4] = { 0x02664ec0ull, 0x02664ef4ull, 0x02664f28ull, 0x02664f5cull };
    for (uint32_t k = 0u; k < 4u; k++) {
        uint32_t dlg = outer_va + 0x238u + (k << 5);
        if (t38_dlg_is_bound(c, dlg, k_lr_is[k]) != 0u &&
            m_ld8(m, outer_va + 0x230u + k) != 0u) {
            t38_dlg_invoke(c, dlg, m_ld64(m, outer_va + 0x218u), k_lr_inv[k]);
        }
    }

    if (t38_dlg_is_bound(c, outer_va + 0x130u, 0x02664f6cull) != 0u) {
        c->x[0] = (uint64_t)(outer_va + 0xb8u);
        c->x[1] = 0ull;
        hle_game_02668b60(c);
        m_st8(m, outer_va + 0x2b8u, 1u);
    }
}

// 39. 0x02664f90 (2 insns): ASModelCalcCallback::calcMidThunk(cb)
ACNH_HOT void hle_game_02664f90(Cpu *c) {
    c->x[0] -= 0xb8ull;
    hle_game_02664e40(c);
}

// 40. 0x02661520 (2 insns): ASModel::applyBoneResetsThunk(outer)
ACNH_HOT void hle_game_02661520(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x70u);
    hle_game_02f27c80(c);
}

// 41. 0x02661530 (2 insns): ASModel::calcSkelBlendThunk(outer)
ACNH_HOT void hle_game_02661530(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x70u);
    hle_game_02f27d20(c);
}

// 43. 0x02f255c0 (27 insns): ASLayer::resetBoneToIdentity(reset_obj, skel_tgt)
ACNH_HOT void hle_game_02f255c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj_va  = (uint32_t)c->x[0];
    uint64_t tgt64   = c->x[1];
    uint32_t tgt_va  = (uint32_t)tgt64;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint64_t vfn78 = m_ld64(m, m_ldp32(m, tgt_va) + 0x78u);
    c->x[0] = tgt64;
    c->x[1] = (uint64_t)(sp_va + 0x10u);
    c->x[2] = (uint64_t)sp_va;
    c->x[3] = (uint64_t)(int64_t)(int16_t)m_ld16(m, obj_va + 0x08u);
    c->x[4] = (uint64_t)(int64_t)(int16_t)m_ld16(m, obj_va + 0x0au);
    t38_call(c, vfn78, 0x02f255f8ull);

    uint64_t vfn88 = m_ld64(m, m_ldp32(m, tgt_va) + 0x88u);
    c->x[0] = tgt64;
    c->x[1] = m_ld64(m, 0x042d17b0u);
    c->x[2] = (uint64_t)sp_va;
    c->x[3] = (uint64_t)(int64_t)(int16_t)m_ld16(m, obj_va + 0x08u);
    c->x[4] = (uint64_t)(int64_t)(int16_t)m_ld16(m, obj_va + 0x0au);
    t38_call(c, vfn88, 0x02f2561cull);

    c->sp = saved_sp;
}

// 42. 0x02f27c80 (37 insns): ASController::applyBoneResets(as_ctrl)
ACNH_HOT void hle_game_02f27c80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t ctrl_va = (uint32_t)c->x[0];
    if ((m_ld8(m, ctrl_va + 0x1d09u) & 4u) != 0u) return;
    int32_t n = (int32_t)m_ld32(m, ctrl_va + 0x18u);
    if (n < 1) return;

    for (int64_t i = 0; i < (int64_t)n; i++) {
        uint32_t arr  = m_ldp32(m, ctrl_va + 0x20u);
        uint32_t slot = ((uint64_t)i < (uint64_t)(uint32_t)n) ? (arr + ((uint32_t)i << 4)) : arr;
        uint32_t lay  = m_ldp32(m, slot);
        uint64_t robj = m_ld64(m, lay + 0x28u);
        if (robj != 0ull) {
            c->x[0] = robj;
            c->x[1] = m_ld64(m, ctrl_va + 0x28u);
            hle_game_02f255c0(c);
            n = (int32_t)m_ld32(m, ctrl_va + 0x18u);
        }
    }
}

// 46. 0x02f44270 (17 insns): ASBlender::notifyBoneWeight(obj, m_idx, b_idx, weight_s0)
ACNH_HOT void hle_game_02f44270(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj_va  = (uint32_t)c->x[0];
    int32_t  m_idx   = (int32_t)(uint32_t)c->x[1];
    int32_t  b_idx   = (int32_t)(uint32_t)c->x[2];

    uint32_t mcap = m_ld32(m, obj_va + 0x100u);
    uint32_t marr = m_ldp32(m, obj_va + 0x108u);
    uint32_t msl  = (mcap > (uint32_t)m_idx)
                        ? (marr + (uint32_t)((int64_t)m_idx * 0x18LL))
                        : marr;

    uint32_t bcap = m_ld32(m, msl + 0x08u);
    uint32_t barr = m_ldp32(m, msl + 0x10u);
    uint32_t bsl  = (bcap > (uint32_t)b_idx)
                        ? (barr + (uint32_t)((int64_t)b_idx << 4))
                        : barr;

    uint64_t cb64 = m_ld64(m, bsl + 0x08u);
    if (cb64 == 0ull) return;
    uint64_t vfn50 = m_ld64(m, m_ldp32(m, (uint32_t)cb64) + 0x50u);
    c->x[0] = cb64;
    t38_call(c, vfn50, c->x[30]);
}

// 45. 0x02f2ada0 (260 insns): ASSkelBlender::blend(blender, args)
ACNH_HOT void hle_game_02f2ada0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t bld_va = (uint32_t)c->x[0];
    uint32_t arg_va = (uint32_t)c->x[1];
    if (m_ld8(m, bld_va + 0x18u) == 0u) return;
    uint64_t tgt64  = m_ld64(m, arg_va + 0x00u);
    if (tgt64 == 0ull) return;

    uint64_t vfn58 = m_ld64(m, m_ldp32(m, (uint32_t)tgt64) + 0x58u);
    c->x[0] = tgt64;
    t38_call(c, vfn58, 0x02f2adecull);
    int32_t n_mod = (int32_t)(uint32_t)c->x[0];
    if (n_mod < 1) {
        m_st8(m, bld_va + 0x18u, 0u);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x00: q_new (16B), sp_va+0x10: scale (12B), sp_va+0x20: mat34 (48B)
    const uint32_t slot_q   = sp_va + 0x00u;
    const uint32_t slot_scl = sp_va + 0x10u;
    const uint32_t slot_mat = sp_va + 0x20u;

    uint32_t all_done = 1u;
    for (uint32_t mi = 0u; mi < (uint32_t)n_mod; mi++) {
        uint32_t mcap  = m_ld32(m, bld_va + 0x08u);
        uint32_t marr  = m_ldp32(m, bld_va + 0x10u);
        uint32_t mslot = (mi < mcap) ? (marr + (mi << 4)) : marr;

        uint64_t cur_tgt = m_ld64(m, arg_va + 0x00u);
        uint64_t vfn60   = m_ld64(m, m_ldp32(m, (uint32_t)cur_tgt) + 0x60u);
        c->x[0] = cur_tgt;
        c->x[1] = (uint64_t)mi;
        t38_call(c, vfn60, 0x02f2ae40ull);
        int32_t n_bones = (int32_t)(uint32_t)c->x[0];
        if (n_bones < 1) continue;

        for (uint32_t bi = 0u; bi < (uint32_t)n_bones; bi++) {
            uint32_t bcap  = m_ld32(m, mslot + 0x00u);
            uint32_t barr  = m_ldp32(m, mslot + 0x08u);
            uint32_t bst   = (bi < bcap) ? (barr + bi * 0x28u) : barr;
            int32_t  n_lay = (int32_t)m_ld32(m, arg_va + 0x08u);

            float    min_w      = 1.0f;
            uint32_t found      = 0u;
            uint32_t need_blend = 0u;
            if (n_lay >= 1) {
                uint32_t widx = (bi >> 5) & 0x07ffffffu;
                uint32_t bmsk = 1u << (bi & 31u);
                for (int32_t li = 0; li < n_lay; li++) {
                    uint32_t off   = ((uint32_t)li < 0x20u) ? ((uint32_t)li << 3) : 0u;
                    uint32_t w_ptr = m_ldp32(m, arg_va + 0x118u + off);
                    float    w     = m_ldf32(m, w_ptr + 0x0cu);
                    if (!(w < 1.0f)) continue;

                    uint32_t m_ptr = m_ldp32(m, arg_va + 0x18u + off);
                    if (m_ptr != 0u) {
                        uint32_t bm_arr = m_ldp32(m, m_ptr + 0x10u);
                        if (bm_arr != 0u) {
                            uint32_t bm_cap = m_ld32(m, m_ptr + 0x08u);
                            uint32_t bm_row = (mi < bm_cap) ? (bm_arr + (mi << 7)) : bm_arr;
                            if ((m_ld32(m, bm_row + (widx << 2)) & bmsk) == 0u) {
                                continue;
                            }
                        }
                    }
                    if (w < min_w && w > 0.0f) {
                        min_w      = w;
                        found      = 1u;
                        all_done   = 0u;
                        need_blend = (m_ld8(m, w_ptr + 0x10u) != 0u) ? 1u : 0u;
                    }
                }
            }

            if (found == 0u) {
                min_w = 1.0f;
                uint64_t notify = m_ld64(m, arg_va + 0x10u);
                if (notify != 0ull && (m_ld8(m, (uint32_t)notify + 0xdcu) & 1u) != 0u) {
                    c->x[0] = notify;
                    c->x[1] = (uint64_t)mi;
                    c->x[2] = (uint64_t)bi;
                    v_setf32_zero_hi(c, 0u, min_w);
                    hle_game_02f44270(c);
                }
                continue;
            }

            if (need_blend != 0u) {
                uint64_t t_get = m_ld64(m, arg_va + 0x00u);
                uint64_t vfn78 = m_ld64(m, m_ldp32(m, (uint32_t)t_get) + 0x78u);
                float inv_w = 1.0f - min_w;
                c->x[0] = t_get;
                c->x[1] = (uint64_t)slot_mat;
                c->x[2] = (uint64_t)slot_scl;
                c->x[3] = (uint64_t)mi;
                c->x[4] = (uint64_t)bi;
                t38_call(c, vfn78, 0x02f2af40ull);

                // Lerp scale + translation + Matrix -> Quat -> Slerp -> Normalize
#ifdef __WIIU__
                {
                    float __attribute__((aligned(16))) abuf[8];
                    float __attribute__((aligned(16))) bbuf[8];
                    float __attribute__((aligned(16))) obuf[8];
                    t38_u32a *au = (t38_u32a *)abuf;
                    t38_u32a *bu = (t38_u32a *)bbuf;
                    const uint8_t *bs_p = m + bst;
                    const uint8_t *sc_p = m + slot_scl;
                    const uint8_t *sm_p = m + slot_mat;
                    au[0] = le_ld32(bs_p + 0x1cu); au[1] = le_ld32(bs_p + 0x20u);
                    au[2] = le_ld32(bs_p + 0x24u); au[3] = 0u;
                    au[4] = le_ld32(bs_p + 0x00u); au[5] = le_ld32(bs_p + 0x04u);
                    au[6] = le_ld32(bs_p + 0x08u); au[7] = 0u;
                    bu[0] = le_ld32(sc_p + 0x00u); bu[1] = le_ld32(sc_p + 0x04u);
                    bu[2] = le_ld32(sc_p + 0x08u); bu[3] = 0u;
                    bu[4] = le_ld32(sm_p + 0x0cu); bu[5] = le_ld32(sm_p + 0x1cu);
                    bu[6] = le_ld32(sm_p + 0x2cu); bu[7] = 0u;
                    double a0, a1, a2, a3, b0, b1, b2, b3;
                    __asm__ volatile(
                        "psq_l    %[a0],  0(%[ap]), 0, 0\n\t"
                        "psq_l    %[a1],  8(%[ap]), 0, 0\n\t"
                        "psq_l    %[a2], 16(%[ap]), 0, 0\n\t"
                        "psq_l    %[a3], 24(%[ap]), 0, 0\n\t"
                        "psq_l    %[b0],  0(%[bp]), 0, 0\n\t"
                        "psq_l    %[b1],  8(%[bp]), 0, 0\n\t"
                        "psq_l    %[b2], 16(%[bp]), 0, 0\n\t"
                        "psq_l    %[b3], 24(%[bp]), 0, 0\n\t"
                        "ps_muls0 %[a0], %[a0], %[iw]\n\t"
                        "ps_muls0 %[a1], %[a1], %[iw]\n\t"
                        "ps_muls0 %[a2], %[a2], %[iw]\n\t"
                        "ps_muls0 %[a3], %[a3], %[iw]\n\t"
                        "ps_muls0 %[b0], %[b0], %[mw]\n\t"
                        "ps_muls0 %[b1], %[b1], %[mw]\n\t"
                        "ps_muls0 %[b2], %[b2], %[mw]\n\t"
                        "ps_muls0 %[b3], %[b3], %[mw]\n\t"
                        "ps_add   %[a0], %[a0], %[b0]\n\t"
                        "ps_add   %[a1], %[a1], %[b1]\n\t"
                        "ps_add   %[a2], %[a2], %[b2]\n\t"
                        "ps_add   %[a3], %[a3], %[b3]\n\t"
                        "psq_st   %[a0],  0(%[op]), 0, 0\n\t"
                        "psq_st   %[a1],  8(%[op]), 0, 0\n\t"
                        "psq_st   %[a2], 16(%[op]), 0, 0\n\t"
                        "psq_st   %[a3], 24(%[op]), 0, 0\n\t"
                        : [a0] "=&f"(a0), [a1] "=&f"(a1), [a2] "=&f"(a2), [a3] "=&f"(a3),
                          [b0] "=&f"(b0), [b1] "=&f"(b1), [b2] "=&f"(b2), [b3] "=&f"(b3),
                          "=m"(obuf)
                        : [ap] "b"(abuf), [bp] "b"(bbuf), [op] "b"(obuf),
                          [iw] "f"(inv_w), [mw] "f"(min_w), "m"(abuf), "m"(bbuf)
                    );
                    const t38_u32a *ou = (const t38_u32a *)obuf;
                    uint8_t *bd = m + bst;
                    le_st32(bd + 0x1cu, ou[0]); le_st32(bd + 0x20u, ou[1]); le_st32(bd + 0x24u, ou[2]);
                    le_st32(bd + 0x00u, ou[4]); le_st32(bd + 0x04u, ou[5]); le_st32(bd + 0x08u, ou[6]);
                }

                float m34[12];
                {
                    t38_u32a *mu = (t38_u32a *)m34;
                    const uint8_t *sm_p = m + slot_mat;
                    for (uint32_t k = 0u; k < 12u; k++) mu[k] = le_ld32(sm_p + (k << 2));
                }
                float q_new[4];
                t38_mat34_to_quat_02a3bbb0(c, m34, q_new);
                {
                    const t38_u32a *qu = (const t38_u32a *)q_new;
                    uint8_t *sq_d = m + slot_q;
                    le_st32(sq_d + 0u, qu[0]); le_st32(sq_d + 4u, qu[1]);
                    le_st32(sq_d + 8u, qu[2]); le_st32(sq_d + 12u, qu[3]);
                }

                v_setf32_zero_hi(c, 0u, min_w);
                c->x[0] = (uint64_t)(bst + 0x0cu);
                c->x[1] = (uint64_t)(bst + 0x0cu);
                c->x[2] = (uint64_t)slot_q;
                t38_call_ext(c, hle_game_02a10870, 0x02a10870ull, 0x02f2afe0ull);

                {
                    float __attribute__((aligned(16))) qv[4];
                    t38_u32a *qu = (t38_u32a *)qv;
                    const uint8_t *qp = m + bst + 0x0cu;
                    qu[0] = le_ld32(qp + 0u); qu[1] = le_ld32(qp + 4u);
                    qu[2] = le_ld32(qp + 8u); qu[3] = le_ld32(qp + 12u);
                    float ql = arm_fsqrt_f32(c, (((qv[3] * qv[3]) + (qv[0] * qv[0])) + (qv[1] * qv[1])) + (qv[2] * qv[2]));
                    if (ql > 0.0f) {
                        float inv_ql = 1.0f / ql;
                        double v0, v1;
                        __asm__ volatile(
                            "psq_l    %[v0], 0(%[qp]), 0, 0\n\t"
                            "psq_l    %[v1], 8(%[qp]), 0, 0\n\t"
                            "ps_muls0 %[v0], %[v0], %[s]\n\t"
                            "ps_muls0 %[v1], %[v1], %[s]\n\t"
                            "psq_st   %[v0], 0(%[qp]), 0, 0\n\t"
                            "psq_st   %[v1], 8(%[qp]), 0, 0\n\t"
                            : [v0] "=&f"(v0), [v1] "=&f"(v1), "+m"(qv)
                            : [qp] "b"(qv), [s] "f"(inv_ql)
                        );
                        uint8_t *qd = m + bst + 0x0cu;
                        le_st32(qd + 0u, qu[0]); le_st32(qd + 4u, qu[1]);
                        le_st32(qd + 8u, qu[2]); le_st32(qd + 12u, qu[3]);
                    }
                }
#else
                // Lerp scale
                float sx = (inv_w * m_ldf32(m, bst + 0x1cu)) + (min_w * m_ldf32(m, slot_scl + 0u));
                float sy = (inv_w * m_ldf32(m, bst + 0x20u)) + (min_w * m_ldf32(m, slot_scl + 4u));
                float sz = (inv_w * m_ldf32(m, bst + 0x24u)) + (min_w * m_ldf32(m, slot_scl + 8u));
                m_stf32(m, bst + 0x1cu, sx);
                m_stf32(m, bst + 0x20u, sy);
                m_stf32(m, bst + 0x24u, sz);

                // Lerp translation
                float tx = (inv_w * m_ldf32(m, bst + 0x00u)) + (min_w * m_ldf32(m, slot_mat + 0x0cu));
                float ty = (inv_w * m_ldf32(m, bst + 0x04u)) + (min_w * m_ldf32(m, slot_mat + 0x1cu));
                float tz = (inv_w * m_ldf32(m, bst + 0x08u)) + (min_w * m_ldf32(m, slot_mat + 0x2cu));
                m_stf32(m, bst + 0x00u, tx);
                m_stf32(m, bst + 0x04u, ty);
                m_stf32(m, bst + 0x08u, tz);

                // Matrix -> Quat (0x02a3bbb0) -> Slerp (0x02a10870) -> Normalize
                float m34[12];
                for (uint32_t k = 0u; k < 12u; k++) {
                    m34[k] = m_ldf32(m, slot_mat + (k << 2));
                }
                float q_new[4];
                t38_mat34_to_quat_02a3bbb0(c, m34, q_new);
                m_stf32(m, slot_q + 0u,  q_new[0]);
                m_stf32(m, slot_q + 4u,  q_new[1]);
                m_stf32(m, slot_q + 8u,  q_new[2]);
                m_stf32(m, slot_q + 12u, q_new[3]);

                v_setf32_zero_hi(c, 0u, min_w);
                c->x[0] = (uint64_t)(bst + 0x0cu);
                c->x[1] = (uint64_t)(bst + 0x0cu);
                c->x[2] = (uint64_t)slot_q;
                t38_call_ext(c, hle_game_02a10870, 0x02a10870ull, 0x02f2afe0ull);

                float qx = m_ldf32(m, bst + 0x0cu), qy = m_ldf32(m, bst + 0x10u);
                float qz = m_ldf32(m, bst + 0x14u), qw = m_ldf32(m, bst + 0x18u);
                float ql = arm_fsqrt_f32(c, (((qw * qw) + (qx * qx)) + (qy * qy)) + (qz * qz));
                if (ql > 0.0f) {
                    float inv_ql = 1.0f / ql;
                    m_stf32(m, bst + 0x0cu, inv_ql * qx);
                    m_stf32(m, bst + 0x10u, inv_ql * qy);
                    m_stf32(m, bst + 0x14u, inv_ql * qz);
                    m_stf32(m, bst + 0x18u, inv_ql * qw);
                }
#endif
            } else {
                min_w = 1.0f;
            }

            // Rebuild mat34 from bst.q & bst.pos (0x02f2b094..0x02f2b134)
#ifdef __WIIU__
            {
                float __attribute__((aligned(16))) qv[4];
                float __attribute__((aligned(16))) prod[10]; // [xx,yy, zz,ww, xy,xz, yz,_, xw,yw, zw]
                float __attribute__((aligned(16))) rmat[12];
                t38_u32a *qu = (t38_u32a *)qv;
                const uint8_t *bp = m + bst;
                uint32_t tx_u = le_ld32(bp + 0x00u);
                uint32_t ty_u = le_ld32(bp + 0x04u);
                uint32_t tz_u = le_ld32(bp + 0x08u);
                qu[0] = le_ld32(bp + 0x0cu); qu[1] = le_ld32(bp + 0x10u);
                qu[2] = le_ld32(bp + 0x14u); qu[3] = le_ld32(bp + 0x18u);
                double q01, q23, d01, d23, t0, t1;
                __asm__ volatile(
                    "psq_l      %[q01], 0(%[qp]), 0, 0\n\t"
                    "psq_l      %[q23], 8(%[qp]), 0, 0\n\t"
                    "ps_add     %[d01], %[q01], %[q01]\n\t" // (x2, y2)
                    "ps_add     %[d23], %[q23], %[q23]\n\t" // (z2, w2)
                    "ps_mul     %[t0],  %[q01], %[d01]\n\t" // (xx, yy)
                    "ps_mul     %[t1],  %[q23], %[d23]\n\t" // (zz, ww)
                    "psq_st     %[t0],  0(%[pp]), 0, 0\n\t"
                    "psq_st     %[t1],  8(%[pp]), 0, 0\n\t"
                    "ps_merge10 %[t0],  %[q01], %[q23]\n\t" // (qy, qz)
                    "ps_muls0   %[t0],  %[t0],  %[d01]\n\t" // (xy, xz)
                    "ps_muls1   %[t1],  %[q01], %[d23]\n\t" // (xw, yw)
                    "psq_st     %[t0], 16(%[pp]), 0, 0\n\t"
                    "psq_st     %[t1], 24(%[pp]), 0, 0\n\t"
                    "ps_muls1   %[t0],  %[q23], %[d01]\n\t" // (yz, wy)
                    "ps_muls1   %[t1],  %[q23], %[d23]\n\t" // (zw, ww)
                    "ps_merge00 %[t0],  %[t0],  %[t1]\n\t"  // (yz, zw)
                    "psq_st     %[t0], 32(%[pp]), 0, 0\n\t"
                    : [q01] "=&f"(q01), [q23] "=&f"(q23),
                      [d01] "=&f"(d01), [d23] "=&f"(d23),
                      [t0] "=&f"(t0), [t1] "=&f"(t1),
                      "=m"(prod)
                    : [qp] "b"(qv), [pp] "b"(prod), "m"(qv)
                );
                float xx = prod[0], yy = prod[1], zz = prod[2];
                float xy = prod[4], xz = prod[5], xw = prod[6], yw = prod[7];
                float yz = prod[8], zw = prod[9];
                rmat[0]  = (1.0f - yy) - zz;
                rmat[1]  = xy - zw;
                rmat[2]  = xz + yw;
                rmat[4]  = xy + zw;
                rmat[5]  = (1.0f - xx) - zz;
                rmat[6]  = yz - xw;
                rmat[8]  = xz - yw;
                rmat[9]  = yz + xw;
                rmat[10] = (1.0f - xx) - yy;
                t38_u32a *ru = (t38_u32a *)rmat;
                ru[3] = tx_u; ru[7] = ty_u; ru[11] = tz_u;
                uint8_t *md = m + slot_mat;
                for (uint32_t k = 0u; k < 12u; k++) le_st32(md + (k << 2), ru[k]);
            }
#else
            float qx = m_ldf32(m, bst + 0x0cu), qy = m_ldf32(m, bst + 0x10u);
            float qz = m_ldf32(m, bst + 0x14u), qw = m_ldf32(m, bst + 0x18u);
            float x2 = qx + qx, y2 = qy + qy, z2 = qz + qz, w2 = qw + qw;
            float zz = qz * z2, yy = qy * y2, xx = qx * x2;
            float xy = qy * x2, xz = qz * x2, yz = y2 * qz;
            float zw = qz * w2, xw = qx * w2, yw = qy * w2;

            m_stf32(m, slot_mat + 0x00u, (1.0f - yy) - zz);
            m_stf32(m, slot_mat + 0x04u, xy - zw);
            m_stf32(m, slot_mat + 0x08u, xz + yw);
            m_st32(m,  slot_mat + 0x0cu, m_ld32(m, bst + 0x00u));

            m_stf32(m, slot_mat + 0x10u, xy + zw);
            m_stf32(m, slot_mat + 0x14u, (1.0f - xx) - zz);
            m_stf32(m, slot_mat + 0x18u, yz - xw);
            m_st32(m,  slot_mat + 0x1cu, m_ld32(m, bst + 0x04u));

            m_stf32(m, slot_mat + 0x20u, xz - yw);
            m_stf32(m, slot_mat + 0x24u, yz + xw);
            m_stf32(m, slot_mat + 0x28u, (1.0f - xx) - yy);
            m_st32(m,  slot_mat + 0x2cu, m_ld32(m, bst + 0x08u));
#endif

            uint64_t t_set = m_ld64(m, arg_va + 0x00u);
            uint64_t vfn88 = m_ld64(m, m_ldp32(m, (uint32_t)t_set) + 0x88u);
            c->x[0] = t_set;
            c->x[1] = (uint64_t)slot_mat;
            c->x[2] = (uint64_t)(bst + 0x1cu);
            c->x[3] = (uint64_t)mi;
            c->x[4] = (uint64_t)bi;
            t38_call(c, vfn88, 0x02f2b158ull);

            uint64_t notify = m_ld64(m, arg_va + 0x10u);
            if (notify != 0ull && (m_ld8(m, (uint32_t)notify + 0xdcu) & 1u) != 0u) {
                c->x[0] = notify;
                c->x[1] = (uint64_t)mi;
                c->x[2] = (uint64_t)bi;
                v_setf32_zero_hi(c, 0u, min_w);
                hle_game_02f44270(c);
            }
        }
    }
    if (all_done != 0u) {
        m_st8(m, bld_va + 0x18u, 0u);
    }
    c->sp = saved_sp;
}

// 44. 0x02f27d20 (61 insns): ASController::calcSkeletalBlend(as_ctrl)
ACNH_HOT void hle_game_02f27d20(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t ctrl_va = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x220ull);
    c->sp = (uint64_t)sp_va;

    uint32_t args_va  = sp_va + 0x08u;
    int32_t  n_layers = (int32_t)m_ld32(m, ctrl_va + 0x18u);
    m_st64(m, args_va + 0x10u, 0ull);
    m_st64(m, args_va + 0x00u, m_ld64(m, ctrl_va + 0x28u));
    m_st32(m, args_va + 0x08u, (uint32_t)n_layers);

    if (n_layers >= 1) {
        uint32_t larr = m_ldp32(m, ctrl_va + 0x20u);
        for (uint32_t i = 0u; i < (uint32_t)n_layers; i++) {
            uint32_t ent = larr + (i << 4);
            uint32_t off = (i < 0x20u) ? (i << 3) : 0u;
            m_st64(m, args_va + 0x18u  + off, m_ld64(m, ent + 0x08u));
            m_st64(m, args_va + 0x118u + off, m_ld64(m, ent + 0x00u) + 0x7cull);
        }
    }
    m_st64(m, args_va + 0x10u, m_ld64(m, ctrl_va + 0x40u));

    c->x[0] = m_ld64(m, ctrl_va + 0x30u);
    c->x[1] = (uint64_t)args_va;
    hle_game_02f2ada0(c);

    int32_t n2 = (int32_t)m_ld32(m, ctrl_va + 0x18u);
    for (int64_t i = 0; i < (int64_t)n2; i++) {
        uint32_t larr = m_ldp32(m, ctrl_va + 0x20u);
        uint32_t slot = ((uint64_t)i < (uint64_t)(uint32_t)n2) ? (larr + ((uint32_t)i << 4)) : larr;
        uint32_t lay  = m_ldp32(m, slot);
        m_st8(m, lay + 0x8cu, 0u); // inlined 0x02f26610
        n2 = (int32_t)m_ld32(m, ctrl_va + 0x18u);
    }
    c->sp = saved_sp;
}

// ============================================================================
// Group E: ModelComponent::calcPhase2 (0x01043e50) Callees (2 PCs)
// ============================================================================

// 47. 0x02f24270 (40 insns): ASLayer::calcWeight(layer) -> float s0
ACNH_HOT void hle_game_02f24270(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t lay_va = (uint32_t)c->x[0];
    uint32_t sub_va = m_ldp32(m, lay_va + 0x70u);
    int32_t  idx    = (int16_t)m_ld16(m, sub_va + 0x5au);

    if (idx < 0) {
        v_set_u32_zero_hi(c, 0u, 0u);
        return;
    }
    uint32_t slot_i = (((uint32_t)idx & 0xffffu) < 4u) ? (uint32_t)idx : 0u;
    uint64_t p_slot = m_ld64(m, sub_va + (slot_i << 3));
    uint64_t obj90  = m_ld64(m, sub_va + 0x90u);
    if (p_slot != obj90 || obj90 == 0ull) {
        v_set_u32_zero_hi(c, 0u, 0u);
        return;
    }

    // Inlined 0x02f388a0(sub_va, idx)
    uint32_t arg2_off = ((uint32_t)idx < 4u) ? (uint32_t)((int64_t)idx << 3) : 0u;
    uint64_t arg2     = m_ld64(m, sub_va + 0x28u + arg2_off);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;
    m_st64(m, sp_va + 0x00u, m_ld64(m, lay_va + 0x18u));
    m_st64(m, sp_va + 0x08u, (uint64_t)lay_va);

    uint64_t obj2  = m_ld64(m, m_ldp32(m, lay_va + 0x70u) + 0x90u);
    uint64_t vfn50 = m_ld64(m, m_ldp32(m, (uint32_t)obj2) + 0x50u);
    c->x[0] = obj2;
    c->x[1] = (uint64_t)sp_va;
    c->x[2] = arg2;
    t38_call(c, vfn50, 0x02f24300ull);
    c->sp = saved_sp;
}

// Fast-path SafeString::assureTerminationImpl_ (vtable[+0x18])
ACNH_ALWAYS_INLINE void t38_ss_assure_term(Cpu *c, uint64_t ss64, uint64_t ret_lr) {
    uint8_t *m   = c->mem;
    uint32_t ss  = (uint32_t)ss64;
    uint64_t vfn = m_ld64(m, m_ldp32(m, ss) + 0x18u);
    if (__builtin_expect(vfn == 0x010019c0ull, 1)) {
        return;
    }
    if (vfn == 0x02990780ull) {
        uint32_t buf = m_ldp32(m, ss + 0x08u);
        int32_t  cap = (int32_t)m_ld32(m, ss + 0x10u);
        m_st8(m, (uint32_t)(buf + cap - 1), 0u);
        return;
    }
    c->x[0] = ss64;
    t38_call(c, vfn, ret_lr);
}

// Exact sead::SafeString::calcLength unrolled-by-3 scan (limit 0x80000)
static ACNH_HOT uint32_t t38_sead_strlen3(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, s + i) == nul_ch) return i;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        if (m_ld8(m, s + i + 2u) == nul_ch) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// 48. 0x02660ff0 (331 insns): ASModel::calc(model, arg)
ACNH_HOT void hle_game_02660ff0(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t arg_va  = (uint32_t)c->x[1];
    if (m_ld8(m, self_va + 0xa6u) == 0u) return;
    if (m_ld8(m, self_va + 0xacu) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp_va;
    // sp_va+0x10: FixedSafeString<256> scratch (for rare out-of-range error formatting)

    uint8_t  nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t vtbl_b = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vtbl_f = m_ld64(m, 0x042d07a0u) + 0x10ull;

    // Pass 1: evaluate layer weights, tick frame counters, copy state names
    uint64_t as_ctrl64 = m_ld64(m, self_va + 0x70u);
    for (int64_t i = 0;; i++) {
        int32_t n_lay = (as_ctrl64 != 0ull) ? (int32_t)m_ld32(m, (uint32_t)as_ctrl64 + 0x18u) : 0;
        if (i >= (int64_t)n_lay) break;

        uint32_t ctrl = (uint32_t)as_ctrl64;
        float w = 0.0f;
        int32_t n_lay2 = (int32_t)m_ld32(m, ctrl + 0x18u);
        if (i < (int64_t)n_lay2) {
            uint32_t larr = m_ldp32(m, ctrl + 0x20u);
            uint32_t lsl  = ((uint64_t)i < (uint64_t)(uint32_t)n_lay2) ? (larr + ((uint32_t)i << 4)) : larr;
            c->x[0] = m_ld64(m, lsl);
            hle_game_02f24270(c);
            w = v_get_f32(c, 0u);
        } else {
            uint32_t sbuf = sp_va + 0x24u;
            m_st64(m, sp_va + 0x10u, vtbl_b);
            m_st64(m, sp_va + 0x18u, (uint64_t)sbuf);
            m_st32(m, sp_va + 0x20u, 0x100u);
            m_st8(m, sbuf + 0xffu, 0u); // inlined 0x02990780
            m_st8(m, sbuf, nul_ch);
            m_st64(m, sp_va + 0x10u, vtbl_f);
            uint32_t r = m_ldp32(m, m_ldp32(m, m_ldp32(m, ctrl + 0x50u) + 0x10u) + 0x08u);
            uint64_t name_va = (uint64_t)r + (int64_t)(int32_t)m_ld32(m, r + 0x24u)
                                           + (int64_t)(int32_t)m_ld32(m, r + 0x08u);
            c->x[0] = (uint64_t)(sp_va + 0x10u);
            c->x[1] = 0x039b23d4ull;
            c->x[2] = name_va;
            t38_call(c, 0x02990820ull, 0x02661108ull);
            w = 0.0f;
        }

        uint32_t scap  = m_ld32(m, self_va + 0x78u);
        uint32_t sarr  = m_ldp32(m, self_va + 0x80u);
        uint32_t slot  = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        m_stf32(m, slot + 0xc0u, w);

        if (m_ld32(m, slot + 0xc4u) != m_ld32(m, self_va + 0xa8u)) {
            m_st32(m, slot + 0xc8u, m_ld32(m, slot + 0xc8u) + 1u);
        }
        scap = m_ld32(m, self_va + 0x78u);
        sarr = m_ldp32(m, self_va + 0x80u);
        slot = (scap > (uint32_t)i) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        if (m_ld32(m, slot + 0xc8u) >= 0x002932e1u) {
            m_st32(m, slot + 0xc8u, 0x00278d00u);
        }

        scap = m_ld32(m, self_va + 0x78u);
        sarr = m_ldp32(m, self_va + 0x80u);
        slot = (scap > (uint32_t)i) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        uint64_t dst_cstr = m_ld64(m, slot + 0x08u);
        t38_ss_assure_term(c, (uint64_t)(slot + 0x60u), 0x026611b8ull);
        uint64_t src_cstr = m_ld64(m, slot + 0x68u);
        if (dst_cstr != src_cstr) {
            t38_ss_assure_term(c, (uint64_t)(slot + 0x60u), 0x026611d4ull);
            uint32_t scan_p = m_ldp32(m, slot + 0x68u);
            uint32_t slen   = t38_sead_strlen3(m, scan_p, nul_ch);
            int32_t  dcap   = (int32_t)m_ld32(m, slot + 0x10u);
            int32_t  clen   = ((int32_t)slen < dcap) ? (int32_t)slen : (dcap - 1);
            if (clen > 0) {
                memcpy(m + (uint32_t)dst_cstr, m + (uint32_t)src_cstr, (size_t)(uint32_t)clen);
            }
            m_st8(m, (uint32_t)dst_cstr + (uint32_t)clen, nul_ch);
        }
        m_st32(m, slot + 0x58u, m_ld32(m, slot + 0xb8u));

        scap = m_ld32(m, self_va + 0x78u);
        sarr = m_ldp32(m, self_va + 0x80u);
        slot = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        m_st64(m, slot + 0xd0u, 0ull);

        uint64_t ctrl_cur = m_ld64(m, self_va + 0x70u);
        uint32_t n_cur    = (ctrl_cur != 0ull) ? m_ld32(m, (uint32_t)ctrl_cur + 0x18u) : 0u;
        uint32_t idx2     = ((uint64_t)i < (uint64_t)n_cur) ? (uint32_t)i : 0u;
        scap = m_ld32(m, self_va + 0x78u);
        sarr = m_ldp32(m, self_va + 0x80u);
        uint32_t slot2 = (scap > idx2) ? (sarr + idx2 * 0xe8u) : sarr;
        if (m_ld8(m, m_ldp32(m, slot2 + 0x68u)) != nul_ch) {
            slot = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
            m_st64(m, slot + 0xd0u, m_ld64(m, slot + 0xd8u));
            scap = m_ld32(m, self_va + 0x78u);
            sarr = m_ldp32(m, self_va + 0x80u);
        }
        slot = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        if (m_ld64(m, slot + 0xd0u) == 0ull) {
            m_st64(m, slot + 0xd0u, 0x039d4e28ull);
        }
        as_ctrl64 = m_ld64(m, self_va + 0x70u);
    }

    // Step ASController if [arg + 0x98] != 0
    if (m_ld8(m, arg_va + 0x98u) != 0u) {
        float dt = m_ldf32(m, m_ldp32(m, 0x043136f8u));
        v_setf32_zero_hi(c, 0u, dt);
        c->x[0] = as_ctrl64;
        t38_call_ext(c, hle_game_02f27c00, 0x02f27c00ull, 0x02661318ull);
    }

    // Pass 2: refresh animation clip name pointers at [slot[i] + 0xd8] / [slot[i] + 0xe0]
    uint64_t empty_ss64 = m_ld64(m, 0x042d07a8u);
    as_ctrl64 = m_ld64(m, self_va + 0x70u);
    for (int64_t i = 0;; i++) {
        int32_t n_lay = (as_ctrl64 != 0ull) ? (int32_t)m_ld32(m, (uint32_t)as_ctrl64 + 0x18u) : 0;
        if (i >= (int64_t)n_lay) break;

        int32_t bone_i = 0;
        uint32_t out_of_range = 0u;
        if (as_ctrl64 != 0ull) {
            uint32_t ctrl  = (uint32_t)as_ctrl64;
            int32_t  n2    = (int32_t)m_ld32(m, ctrl + 0x18u);
            if (i < (int64_t)n2) {
                uint32_t larr = m_ldp32(m, ctrl + 0x20u);
                uint32_t lsl  = ((uint64_t)i < (uint64_t)(uint32_t)n2) ? (larr + ((uint32_t)i << 4)) : larr;
                bone_i = (int16_t)m_ld16(m, m_ldp32(m, lsl) + 0xb0u);
            } else {
                uint32_t sbuf = sp_va + 0x24u;
                m_st64(m, sp_va + 0x10u, vtbl_b);
                m_st64(m, sp_va + 0x18u, (uint64_t)sbuf);
                m_st32(m, sp_va + 0x20u, 0x100u);
                m_st8(m, sbuf + 0xffu, 0u);
                m_st8(m, sbuf, nul_ch);
                m_st64(m, sp_va + 0x10u, vtbl_f);
                uint32_t r = m_ldp32(m, m_ldp32(m, m_ldp32(m, ctrl + 0x50u) + 0x10u) + 0x08u);
                uint64_t name_va = (uint64_t)r + (int64_t)(int32_t)m_ld32(m, r + 0x24u)
                                               + (int64_t)(int32_t)m_ld32(m, r + 0x08u);
                c->x[0] = (uint64_t)(sp_va + 0x10u);
                c->x[1] = 0x039b23d4ull;
                c->x[2] = name_va;
                t38_call(c, 0x02990820ull, 0x02661450ull);
                out_of_range = 1u;
            }
        }

        if (out_of_range == 0u && bone_i >= 0) {
            uint32_t res  = m_ldp32(m, m_ldp32(m, self_va + 0x98u) + 0x50u);
            uint32_t rcap = m_ld32(m, res + 0x38u);
            uint32_t rarr = m_ldp32(m, res + 0x40u);
            uint32_t rent = (rcap > (uint32_t)bone_i)
                                ? (rarr + (uint32_t)((int64_t)bone_i * 0xb8LL))
                                : rarr;
            uint32_t key  = m_ld32(m, rent);
            uint64_t name_p = 0ull;
            if (key <= 0xfffeffffu && ((~key) & 0xffffu) != 0u) {
                int32_t  tidx = (int32_t)key >> 16;
                uint32_t tcap = m_ld32(m, res + 0x80u);
                uint32_t tarr = m_ldp32(m, res + 0x88u);
                uint32_t tent = (tcap > (uint32_t)tidx)
                                    ? (tarr + (uint32_t)((int64_t)tidx * 0x28LL))
                                    : tarr;
                uint64_t p1 = m_ld64(m, m_ldp32(m, tent));
                if (p1 != 0ull) {
                    name_p = m_ld64(m, (uint32_t)p1 + 0x08u) + 2ull;
                }
            }
            uint32_t scap = m_ld32(m, self_va + 0x78u);
            uint32_t sarr = m_ldp32(m, self_va + 0x80u);
            uint32_t slot = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
            m_st64(m, slot + 0xd8u, name_p);
            if (name_p != 0ull) {
                m_st64(m, slot + 0xe0u, name_p);
                as_ctrl64 = m_ld64(m, self_va + 0x70u);
                continue;
            }
        }

        // Fallback: store empty SafeString c_str at [slot[i] + 0xd8]
        t38_ss_assure_term(c, empty_ss64, 0x026614ccull);
        uint32_t scap = m_ld32(m, self_va + 0x78u);
        uint32_t sarr = m_ldp32(m, self_va + 0x80u);
        uint32_t slot = ((uint64_t)i < (uint64_t)scap) ? (sarr + (uint32_t)i * 0xe8u) : sarr;
        m_st64(m, slot + 0xd8u, m_ld64(m, (uint32_t)empty_ss64 + 0x08u));
        as_ctrl64 = m_ld64(m, self_va + 0x70u);
    }

    m_st32(m, self_va + 0xa8u, m_ld32(m, self_va + 0xa8u) + 1u);
    c->sp = saved_sp;
}

// ============================================================================
// Registration table (48 PCs across Groups A-E)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t38_phive_as_table[] = {
    // Group A: Core Phive Math & Stereographic Helpers (9 PCs)
    { 0x02f46bc0u, hle_game_02f46bc0, "game_02f46bc0_PhiveXf_inverse" },
    { 0x02f46ec0u, hle_game_02f46ec0, "game_02f46ec0_PhiveXf_transformPt" },
    { 0x02f539c0u, hle_game_02f539c0, "game_02f539c0_Phive_stereoAimDir" },
    { 0x02f59530u, hle_game_02f59530, "game_02f59530_Phive_aimQuat" },
    { 0x02f537b0u, hle_game_02f537b0, "game_02f537b0_Phive_stereoContainsA" },
    { 0x02f53bf0u, hle_game_02f53bf0, "game_02f53bf0_Phive_stereoContainsB" },
    { 0x02f59d10u, hle_game_02f59d10, "game_02f59d10_Phive_stereoClampWrap" },
    { 0x02f59710u, hle_game_02f59710, "game_02f59710_Phive_stereoClamp" },
    { 0x02f59d40u, hle_game_02f59d40, "game_02f59d40_Phive_stereoProjCircle" },
    // Group B: Phive SpringBone Solver & Model Helpers (13 PCs)
    { 0x02f56640u, hle_game_02f56640, "game_02f56640_PhiveModel_getWorldMtx" },
    { 0x02f56a30u, hle_game_02f56a30, "game_02f56a30_PhiveModel_getRestBoneXf" },
    { 0x02f4fa60u, hle_game_02f4fa60, "game_02f4fa60_SpringBone_calcBaseXf" },
    { 0x02f533e0u, hle_game_02f533e0, "game_02f533e0_SpringBone_calcRangeXf" },
    { 0x02f51f80u, hle_game_02f51f80, "game_02f51f80_SpringBone_calcRootXf" },
    { 0x02f51df0u, hle_game_02f51df0, "game_02f51df0_SpringBone_calcTgtAngles" },
    { 0x02f53060u, hle_game_02f53060, "game_02f53060_SpringBone_calcTwist" },
    { 0x02f4f840u, hle_game_02f4f840, "game_02f4f840_SpringBone_updInRange" },
    { 0x02f4e690u, hle_game_02f4e690, "game_02f4e690_SpringBone_switchSetting" },
    { 0x02f4f400u, hle_game_02f4f400, "game_02f4f400_SpringBone_calcReturn" },
    { 0x02f4eaa0u, hle_game_02f4eaa0, "game_02f4eaa0_SpringBone_calcActive" },
    { 0x02f4fbe0u, hle_game_02f4fbe0, "game_02f4fbe0_SpringBone_solveChain" },
    { 0x02f4a1a0u, hle_game_02f4a1a0, "game_02f4a1a0_PhiveConstr_evalDrvPos" },
    // Group C: LookAt COLD Callees & Helpers (7 PCs)
    { 0x02f565d0u, hle_game_02f565d0, "game_02f565d0_PhiveModel_findBoneIdx" },
    { 0x02f56fa0u, hle_game_02f56fa0, "game_02f56fa0_PhiveModel_blendBoneXf" },
    { 0x02f48a10u, hle_game_02f48a10, "game_02f48a10_LookAt_applyDirect" },
    { 0x02f48b50u, hle_game_02f48b50, "game_02f48b50_LookAt_applyBlend" },
    { 0x02f48d30u, hle_game_02f48d30, "game_02f48d30_LookAt_updateWeights" },
    { 0x02f48ed0u, hle_game_02f48ed0, "game_02f48ed0_LookAt_applyOverride" },
    { 0x02f58110u, hle_game_02f58110, "game_02f58110_PhiveSkel_resetBoneRest" },
    // Group D: ASModelCalcCallback & ASSkelBlender (17 PCs)
    { 0x02668b60u, hle_game_02668b60, "game_02668b60_ModelCalcCb_saveBoneXfs" },
    { 0x02668d20u, hle_game_02668d20, "game_02668d20_ModelCalcCb_restoreBoneXfs" },
    { 0x02668ee0u, hle_game_02668ee0, "game_02668ee0_ModelCalcCb_applyBoneCbs" },
    { 0x02669020u, hle_game_02669020, "game_02669020_ModelCalcCb_syncSavedBones" },
    { 0x02669200u, hle_game_02669200, "game_02669200_ModelCalcCb_calcMidBase" },
    { 0x02669240u, hle_game_02669240, "game_02669240_ModelCalcCb_calcPre" },
    { 0x026692a0u, hle_game_026692a0, "game_026692a0_ModelCalcCb_calcMid" },
    { 0x026693b0u, hle_game_026693b0, "game_026693b0_ModelCalcCb_calcPost" },
    { 0x02664e40u, hle_game_02664e40, "game_02664e40_ASModelCalcCb_calcMidImpl" },
    { 0x02664f90u, hle_game_02664f90, "game_02664f90_ASModelCalcCb_calcMidThunk" },
    { 0x02661520u, hle_game_02661520, "game_02661520_ASModel_applyBoneResetsThunk" },
    { 0x02661530u, hle_game_02661530, "game_02661530_ASModel_calcSkelBlendThunk" },
    { 0x02f27c80u, hle_game_02f27c80, "game_02f27c80_ASController_applyBoneResets" },
    { 0x02f255c0u, hle_game_02f255c0, "game_02f255c0_ASLayer_resetBoneIdentity" },
    { 0x02f27d20u, hle_game_02f27d20, "game_02f27d20_ASController_calcSkelBlend" },
    { 0x02f2ada0u, hle_game_02f2ada0, "game_02f2ada0_ASSkelBlender_blend" },
    { 0x02f44270u, hle_game_02f44270, "game_02f44270_ASBlender_notifyBoneWeight" },
    // Group E: ModelComponent::calcPhase2 Callees (2 PCs)
    { 0x02f24270u, hle_game_02f24270, "game_02f24270_ASLayer_calcWeight" },
    { 0x02660ff0u, hle_game_02660ff0, "game_02660ff0_ASModel_calc" },
};

const uint32_t g_game_hot_hle_t38_phive_as_count = (uint32_t)(
    sizeof(g_game_hot_hle_t38_phive_as_table) /
    sizeof(g_game_hot_hle_t38_phive_as_table[0]));

const GameHotHleEntry *game_hot_hle_t38_phive_as_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t38_phive_as_count;
    }
    return g_game_hot_hle_t38_phive_as_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t38_phive_as_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t38_phive_as_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t38_phive_as_table[i].guest_pc,
                     g_game_hot_hle_t38_phive_as_table[i].fn,
                     g_game_hot_hle_t38_phive_as_table[i].name);
    }
}
#endif
