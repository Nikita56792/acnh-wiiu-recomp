// Native C HLE implementations of Tier-18 (Wave 24) ACNH v1.0.0 Core 1 hotspots:
//   1. 0x02f449b0: Phive Skeleton Chain/IK/Spring Solver (1,813 insns in hot_0_t2 -Os, 1,079 FP ops)
//      - Inlines pure math leaves: 0x02f46990 (identity xf), 0x02f46b30 (quat mul),
//        0x02f46ec0 (xf * vec3), 0x02f470e0 + 0x02a10870 (xf slerp/lerp),
//        0x02f47170 + 0x02a3bbb0 (mat34 -> xf), 0x0298b440 (sead fast expf)
//      - Direct-inlines Phive skeleton helpers: 0x02f469c0, 0x02f46d20, 0x02f577f0,
//        0x02f57ac0, 0x02f57b20, 0x02f57ed0, 0x02f57fe0
//      - Elides debug-draw 0x02f46610 when debug flag bit 2 is clear (fallback via t18_call if set)
//      - Uses native sqrtf/__ieee754_sqrtf, acosf, sinf
//   2. 0x02f49150: Phive Skeleton Bone Constraint #2 (646 insns in COLD main_p8_011.c)
//      - Inlines 0x02f49c30 (148 insns) + 0x02f4bed0 (94-insn cubic Hermite spline) +
//        0x02f57d60 (w3=1) + 0x02f59530 + 0x02f539c0 (aim quat) + native sinf/acosf/tanf/sqrtf
//      - Only falls back via t18_call on driver cache misses (0x02f49e80 / 0x02f4a1a0)
//   3. 0x01c8e620: Actor 2D/3D Sight/Range Sensor (85 insns)
//      - Inlines 0x017d6d40, 0x0101c780 -> 0x0101c520 -> 0x0298b400, and 0x0101c640
//      - Clean XZ distance (sqrtf) + Y-band check + 2 vtable calls via t18_call
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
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
static inline float t18_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t18_sqrtf(float x) { return sqrtf(x); }
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, ARM64 FP, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t m_ldraw32(const uint8_t *m, uint32_t a) {
    return *(const acnh_u32u *)(m + a);
}
ACNH_ALWAYS_INLINE void m_straw32(uint8_t *m, uint32_t a, uint32_t v) {
    *(acnh_u32u *)(m + a) = v;
}

ACNH_ALWAYS_INLINE void copy_u32s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        m_straw32(m, dst + (i << 2), m_ldraw32(m, src + (i << 2)));
    }
}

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

ACNH_ALWAYS_INLINE float arm_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact ARM64 fmax(a, +0.0f): returns a if a > 0 or NaN, else +0.0f.
ACNH_ALWAYS_INLINE float arm_fmax_zero(float a) {
    if (a > 0.0f) return a;
    if (a != a) return a;
    return 0.0f;
}

// Exact ARM64 fmin(a, 1.0f): returns a if a < 1.0f or NaN, else 1.0f.
ACNH_ALWAYS_INLINE float arm_fmin_one(float a) {
    if (a < 1.0f) return a;
    if (a != a) return a;
    return 1.0f;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_i32(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZU (32-bit unsigned int, round toward zero, saturate, NaN/neg -> 0).
ACNH_ALWAYS_INLINE uint32_t arm_fcvtzu_u32(float f) {
    if (!(f > 0.0f)) return 0u;
    if (f >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)f;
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

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

static __attribute__((noinline)) void t18_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

static __attribute__((noinline)) float arm_fsqrt_nan_slow(Cpu *c, float x) {
    v_set_u32_zero_hi(c, 0u, f32_to_u32(x));
    t18_call(c, 0x0320e570ull, c->x[30]);
    return v_get_f32(c, 0u);
}

// Exact AArch64 FSQRT with cold NaN fallback to PLT sqrtf (0x0320e570).
ACNH_ALWAYS_INLINE float arm_fsqrt_f32(Cpu *c, float x) {
    float r = t18_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    return arm_fsqrt_nan_slow(c, x);
}

// ============================================================================
// Inlined Phive Skeleton Transform & Math Helpers (0-ULP bit-exact)
// ============================================================================

typedef struct __attribute__((aligned(16))) PhiveXf {
    union {
        struct { float qx, qy, qz, qw; };
        float q[4];
    };
    union {
        struct { float tx, ty, tz, _pad; };
        float t[4];
    };
} PhiveXf;

typedef uint32_t __attribute__((may_alias)) t18_u32a;

ACNH_ALWAYS_INLINE void xf_load(const uint8_t *m, uint32_t va, PhiveXf *out) {
    const uint8_t *s = m + va;
    t18_u32a *du = (t18_u32a *)out;
    for (uint32_t i = 0u; i < 7u; i++) {
        du[i] = le_ld32(s + (i << 2));
    }
    du[7] = 0u;
}

ACNH_ALWAYS_INLINE void xf_store(uint8_t *m, uint32_t va, const PhiveXf *in) {
    uint8_t *d = m + va;
    const t18_u32a *su = (const t18_u32a *)in;
    for (uint32_t i = 0u; i < 7u; i++) {
        le_st32(d + (i << 2), su[i]);
    }
}

// Inlined 0x02f46990: PhiveXf identity init from GOT [0x04326b10] & [0x042d06b0].
ACNH_ALWAYS_INLINE void xf_identity(const uint8_t *m, PhiveXf *out) {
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

#ifdef __WIIU__
// Shared strictly unfused 0-ULP Paired-Singles helper: out_t[0..2] = xf->t + rotate(xf->q, v[0..2])
// (<= 10 FPRs, GQR0 = 0, ZERO ps_madd*, aligned(16) native-BE buffers)
static inline void t18_ps_xf_rot_add(float out_t[4], const PhiveXf *xf, const float v[4]) {
    double q01, q23, v01, v23, u01, u23, t0, t1, t2, t3;
    __asm__ volatile(
        "psq_l      %[q01],  0(%[xf]), 0, 0\n\t"
        "psq_l      %[q23],  8(%[xf]), 0, 0\n\t"
        "psq_l      %[v01],  0(%[v]),  0, 0\n\t"
        "psq_l      %[v23],  8(%[v]),  0, 0\n\t"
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
        // Load xf->t into v01, v23
        "psq_l      %[v01], 16(%[xf]), 0, 0\n\t"
        "psq_l      %[v23], 24(%[xf]), 0, 0\n\t"
        // out_t[0..1]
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
        "psq_st     %[t0],   0(%[o]),  0, 0\n\t"
        // out_t[2]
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
        "psq_st     %[t0],   8(%[o]),  0, 0"
        : [q01] "=&f"(q01), [q23] "=&f"(q23), [v01] "=&f"(v01), [v23] "=&f"(v23),
          [u01] "=&f"(u01), [u23] "=&f"(u23),
          [t0] "=&f"(t0), [t1] "=&f"(t1), [t2] "=&f"(t2), [t3] "=&f"(t3),
          "=m"(*(float (*)[4])out_t)
        : [xf] "b"(xf), [v] "b"(v), [o] "b"(out_t),
          "m"(*xf), "m"(*(const float (*)[4])v));
}
#endif

// Inlined 0x02f46b30: Quaternion multiply out = a * b (exact ARM64 op order;
// strictly unfused Paired-Singles on Wii U for 0-ULP bit-exact parity, <= 10 FPRs, aliasing safe).
static __attribute__((noinline)) void t18_quat_mul(float out[4], const float a[4], const float b[4]) {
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
    float s6  = a[0], s7 = a[1], s0 = a[2], s1 = a[3];
    float s4  = b[0], s5 = b[1], s2 = b[2], s3 = b[3];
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

    float ow  = ((s16 - s17) - s18) - s19;
    float tz  = (t5 + t1) - t7;
    float tx  = ((s21 + s20) + s22) - s23;
    float ty  = (s4 * s0) + (t6 + (s24 - t2));
    float oz  = s25 + tz;

    out[0] = tx;
    out[1] = ty;
    out[2] = oz;
    out[3] = ow;
#endif
}

// Inlined 0x02f46ec0: Transform * Vec3 (exact ARM64 op order; strictly unfused PS on Wii U).
static __attribute__((noinline)) void t18_xf_vec3(float out[3], const PhiveXf *xf, float vx, float vy, float vz) {
#ifdef __WIIU__
    float __attribute__((aligned(16))) vbuf[4] = { vx, vy, vz, 0.0f };
    float __attribute__((aligned(16))) obuf[4];
    t18_ps_xf_rot_add(obuf, xf, vbuf);
    out[0] = obuf[0];
    out[1] = obuf[1];
    out[2] = obuf[2];
#else
    float s0 = xf->qx, s1 = xf->qy, s6 = xf->qz, s7 = xf->qw;
    float s4 = vx, s5 = vy, s2 = vz;

    float s16 = s6 * s5;
    float s3  = ((s1 * s2) - s16) + (s7 * s4);
    float t16 = ((s6 * s4) - (s2 * s0)) + (s5 * s7);
    float s17 = (s2 * s7) + ((s5 * s0) - (s1 * s4));
    float t4  = arm_fneg_f32(s4 * s0);
    float t2  = (t4 - (s1 * s5)) - (s2 * s6);

    float rx  = ((s1 * s17) + ((s7 * s3) - (s6 * t16))) - (s0 * t2);
    float ry  = (((s6 * s3) + (s7 * t16)) - (s0 * s17)) - (s1 * t2);
    float rz  = ((s7 * s17) + ((s0 * t16) - (s1 * s3))) - (s6 * t2);

    out[0] = xf->tx + rx;
    out[1] = xf->ty + ry;
    out[2] = xf->tz + rz;
#endif
}

// Inlined 0x02f469c0: Compose transform out = p * c (supports aliasing out == p or out == c;
// strictly unfused Paired-Singles on Wii U for 0-ULP parity).
static void t18_xf_compose(PhiveXf *out, const PhiveXf *p, const PhiveXf *c) {
    PhiveXf pa = *p;
    PhiveXf cb = *c;
#ifdef __WIIU__
    t18_ps_xf_rot_add(out->t, &pa, cb.t);
    out->_pad = 0.0f;
    t18_quat_mul(out->q, pa.q, cb.q);
#else
    // Translation: out.pos = p.pos + rotate(p.q, c.pos)
    float s0  = pa.qx, s1 = pa.qy, s5 = pa.qz, s6 = pa.qw;
    float s3  = cb.tx, s4 = cb.ty, s2 = cb.tz;
    float s16 = s1 * s2;
    float s18 = s6 * s3;
    float s17 = s5 * s4;
    float s19 = s2 * s0;
    float s20 = s5 * s3;
    float s21 = s4 * s6;
    float s22 = s4 * s0;
    float s23 = s1 * s3;
    float ns3 = arm_fneg_f32(s3 * s0);
    float ms4 = s1 * s4;
    float s24 = s2 * s6;
    s16 = (s16 - s17) + s18;
    s17 = s21 + (s20 - s19);
    float s25 = s2 * s5;
    s18 = s22 - s23;
    float t4  = s24 + s18;
    float t2  = (ns3 - ms4) - s25;

    float rx = ((s1 * t4) + ((s6 * s16) - (s5 * s17))) - (s0 * t2);
    float ry = (((s5 * s16) + (s6 * s17)) - (s0 * t4)) - (s1 * t2);
    float rz = ((s6 * t4) + ((s0 * s17) - (s1 * s16))) - (s5 * t2);

    out->tx = pa.tx + rx;
    out->ty = pa.ty + ry;
    out->tz = pa.tz + rz;
    out->_pad = 0.0f;

    // Quaternion: out.q = p.q * c.q
    float qa[4] = { pa.qx, pa.qy, pa.qz, pa.qw };
    float qb[4] = { cb.qx, cb.qy, cb.qz, cb.qw };
    float qo[4];
    t18_quat_mul(qo, qa, qb);
    out->qx = qo[0];
    out->qy = qo[1];
    out->qz = qo[2];
    out->qw = qo[3];
#endif
}

// Inlined 0x02f46d20: Relative transform out = inv(p) * c (strictly unfused PS on Wii U, <= 10 FPRs/block).
static void t18_xf_inv_compose(const uint8_t *m, PhiveXf *out, const PhiveXf *p, const PhiveXf *c) {
    PhiveXf pa = *p;
    PhiveXf cb = *c;
#ifdef __WIIU__
    float s4  = (((pa.qw * pa.qw) + (pa.qx * pa.qx)) + (pa.qy * pa.qy)) + (pa.qz * pa.qz);
    float eps = m_ldf32(m, 0x039d6484u);
    if (s4 > eps) {
        float inv = 1.0f / s4;
        double q01, q23;
        __asm__ volatile(
            "psq_l    %[q01], 0(%[pa]), 0, 0\n\t"
            "psq_l    %[q23], 8(%[pa]), 0, 0\n\t"
            "ps_muls0 %[q01], %[q01], %[inv]\n\t"
            "ps_muls0 %[q23], %[q23], %[inv]\n\t"
            "psq_st   %[q01], 0(%[pa]), 0, 0\n\t"
            "psq_st   %[q23], 8(%[pa]), 0, 0"
            : [q01] "=&f"(q01), [q23] "=&f"(q23), "+m"(pa)
            : [pa] "b"(&pa), [inv] "f"(inv));
    }
    // Block 1: out.q = conj(pa.q) * cb.q (10 FPRs, strictly unfused)
    {
        double p01, p23, c01, c23, nc01, nc23, o01, o23, t0, t1;
        __asm__ volatile(
            "psq_l      %[p01],  0(%[pa]), 0, 0\n\t"
            "psq_l      %[p23],  8(%[pa]), 0, 0\n\t"
            "psq_l      %[c01],  0(%[cb]), 0, 0\n\t"
            "psq_l      %[c23],  8(%[cb]), 0, 0\n\t"
            "ps_neg     %[nc01], %[c01]\n\t"
            "ps_neg     %[nc23], %[c23]\n\t"
            "ps_muls1   %[o01],  %[c01],  %[p23]\n\t"
            "ps_muls1   %[o23],  %[c23],  %[p23]\n\t"
            "ps_merge10 %[t0],   %[nc23], %[c23]\n\t"
            "ps_muls0   %[t1],   %[t0],   %[p01]\n\t"
            "ps_add     %[o01],  %[o01],  %[t1]\n\t"
            "ps_merge10 %[t1],   %[nc01], %[c01]\n\t"
            "ps_muls0   %[t1],   %[t1],   %[p01]\n\t"
            "ps_add     %[o23],  %[o23],  %[t1]\n\t"
            "ps_muls1   %[t1],   %[c23],  %[p01]\n\t"
            "ps_sub     %[o01],  %[o01],  %[t1]\n\t"
            "ps_muls1   %[t1],   %[c01],  %[p01]\n\t"
            "ps_add     %[o23],  %[o23],  %[t1]\n\t"
            "ps_merge10 %[t1],   %[c01],  %[nc01]\n\t"
            "ps_muls0   %[t1],   %[t1],   %[p23]\n\t"
            "ps_add     %[o01],  %[o01],  %[t1]\n\t"
            "ps_muls0   %[t1],   %[t0],   %[p23]\n\t"
            "ps_add     %[o23],  %[o23],  %[t1]\n\t"
            "psq_st     %[o01],  0(%[o]), 0, 0\n\t"
            "psq_st     %[o23],  8(%[o]), 0, 0"
            : [p01] "=&f"(p01), [p23] "=&f"(p23), [c01] "=&f"(c01), [c23] "=&f"(c23),
              [nc01] "=&f"(nc01), [nc23] "=&f"(nc23),
              [o01] "=&f"(o01), [o23] "=&f"(o23), [t0] "=&f"(t0), [t1] "=&f"(t1),
              "=m"(*out)
            : [pa] "b"(&pa), [cb] "b"(&cb), [o] "b"(out),
              "m"(pa), "m"(cb));
    }
    // Block 2: out.t = rotate(conj(pa.q), cb.t - pa.t) (10 FPRs, strictly unfused)
    {
        double p01, p23, d01, d23, u01, u23, w0, w1, w2, w3;
        __asm__ volatile(
            "psq_l      %[p01],   0(%[pa]), 0, 0\n\t"
            "psq_l      %[p23],   8(%[pa]), 0, 0\n\t"
            "psq_l      %[w0],   16(%[cb]), 0, 0\n\t"
            "psq_l      %[w1],   16(%[pa]), 0, 0\n\t"
            "ps_sub     %[d01],  %[w0],  %[w1]\n\t"
            "psq_l      %[w2],   24(%[cb]), 0, 0\n\t"
            "psq_l      %[w3],   24(%[pa]), 0, 0\n\t"
            "ps_sub     %[d23],  %[w2],  %[w3]\n\t"
            // u01 = (t7, t16)
            "ps_merge10 %[w0],   %[d01], %[d23]\n\t"
            "ps_merge00 %[w1],   %[p23], %[p01]\n\t"
            "ps_mul     %[w0],   %[w0],  %[w1]\n\t"
            "ps_merge00 %[w2],   %[d23], %[d01]\n\t"
            "ps_merge10 %[w3],   %[p01], %[p23]\n\t"
            "ps_mul     %[w2],   %[w2],  %[w3]\n\t"
            "ps_sub     %[u01],  %[w0],  %[w2]\n\t"
            "ps_muls1   %[w3],   %[d01], %[p23]\n\t"
            "ps_add     %[u01],  %[w3],  %[u01]\n\t"
            // u23 = (t5, t4)
            "ps_muls1   %[w0],   %[d01], %[p01]\n\t"
            "ps_neg     %[w1],   %[d01]\n\t"
            "ps_merge10 %[w1],   %[w1],  %[d01]\n\t"
            "ps_muls0   %[w1],   %[w1],  %[p01]\n\t"
            "ps_add     %[u23],  %[w0],  %[w1]\n\t"
            "ps_merge10 %[w2],   %[p23], %[p23]\n\t"
            "ps_muls0   %[w2],   %[w2],  %[d23]\n\t"
            "ps_add     %[u23],  %[u23], %[w2]\n\t"
            // out.tx, out.ty
            "ps_muls1   %[w0],   %[u01], %[p23]\n\t"
            "ps_neg     %[w1],   %[u01]\n\t"
            "ps_merge10 %[w1],   %[u01], %[w1]\n\t"
            "ps_muls0   %[w1],   %[w1],  %[p23]\n\t"
            "ps_add     %[w0],   %[w0],  %[w1]\n\t"
            "ps_neg     %[w2],   %[p01]\n\t"
            "ps_merge10 %[w2],   %[w2],  %[p01]\n\t"
            "ps_muls0   %[w2],   %[w2],  %[u23]\n\t"
            "ps_add     %[w0],   %[w0],  %[w2]\n\t"
            "ps_muls1   %[w3],   %[p01], %[u23]\n\t"
            "ps_add     %[w0],   %[w0],  %[w3]\n\t"
            "psq_st     %[w0],   16(%[o]), 0, 0\n\t"
            // out.tz
            "ps_muls1   %[w0],   %[u01], %[p01]\n\t"
            "ps_merge10 %[w1],   %[u01], %[u01]\n\t"
            "ps_muls0   %[w1],   %[w1],  %[p01]\n\t"
            "ps_sub     %[w0],   %[w0],  %[w1]\n\t"
            "ps_muls0   %[w2],   %[p23], %[u23]\n\t"
            "ps_merge11 %[w2],   %[w2],  %[w2]\n\t"
            "ps_add     %[w0],   %[w2],  %[w0]\n\t"
            "ps_muls1   %[w3],   %[p23], %[u23]\n\t"
            "ps_add     %[w0],   %[w0],  %[w3]\n\t"
            "psq_st     %[w0],   24(%[o]), 0, 0"
            : [p01] "=&f"(p01), [p23] "=&f"(p23), [d01] "=&f"(d01), [d23] "=&f"(d23),
              [u01] "=&f"(u01), [u23] "=&f"(u23),
              [w0] "=&f"(w0), [w1] "=&f"(w1), [w2] "=&f"(w2), [w3] "=&f"(w3),
              "+m"(*out)
            : [pa] "b"(&pa), [cb] "b"(&cb), [o] "b"(out),
              "m"(pa), "m"(cb));
    }
    out->_pad = 0.0f;
#else
    float s2 = pa.qx, s1 = pa.qy, s0 = pa.qz, s3 = pa.qw;
    float s4 = (((s3 * s3) + (s2 * s2)) + (s1 * s1)) + (s0 * s0);
    float eps = m_ldf32(m, 0x039d6484u);
    if (s4 > eps) {
        float inv = 1.0f / s4;
        s3 = s3 * inv;
        s2 = s2 * inv;
        s1 = s1 * inv;
        s0 = s0 * inv;
    }

    float s6  = cb.qx, s7 = cb.qy;
    float s20 = s3 * s7;
    float c4  = cb.qz, s5 = cb.qw;
    float s16 = (s3 * s5) + (s6 * s2);
    float s17 = (s20 + (c4 * s2)) - (s5 * s1);
    float s18 = ((s3 * s6) - (s5 * s2)) - (c4 * s1);
    float s19 = ((s3 * c4) - (s7 * s2)) + (s6 * s1);
    s16 = s16 + (s7 * s1);
    float ow  = s16 + (c4 * s0);
    float ox  = s18 + (s7 * s0);
    float oy  = s17 - (s6 * s0);
    float oz  = s19 - (s5 * s0);

    float d4 = cb.tx - pa.tx;
    float d5 = cb.ty - pa.ty;
    float d6 = cb.tz - pa.tz;

    float t7  = (s3 * d4) + ((d5 * s0) - (d6 * s1));
    float t16 = (s3 * d5) + ((d6 * s2) - (d4 * s0));
    float t5  = ((d4 * s1) - (d5 * s2)) + (s3 * d6);
    float t4  = ((d5 * s1) + (d4 * s2)) + (d6 * s0);

    out->qx = ox;
    out->qy = oy;
    out->qz = oz;
    out->qw = ow;
    out->tx = (((s3 * t7) + (t16 * s0)) - (t5 * s1)) + (t4 * s2);
    out->ty = (((s3 * t16) - (t7 * s0)) + (t5 * s2)) + (t4 * s1);
    out->tz = ((s3 * t5) + ((t7 * s1) - (t16 * s2))) + (t4 * s0);
    out->_pad = 0.0f;
#endif
}

// Inlined 0x02a3bbb0 (sead::Quatf::makeFromMatrix): 3x4 row-major -> (qx, qy, qz, qw).
static inline void t18_mat34_to_quat(Cpu *c, const float m34[12], float q[4]) {
    float m00 = m34[0], m01 = m34[1], m02 = m34[2];
    float m10 = m34[4], m11 = m34[5], m12 = m34[6];
    float m20 = m34[8], m21 = m34[9], m22 = m34[10];

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s3 = s2 - ((m11 + m22) * 0.5f);
    float s1 = s2 - ((m00 + m22) * 0.5f);
    float s0 = s2 - (s4 * 0.5f);

    if (!(s2 <= s3)) {
        if (!(s2 <= s1)) {
            if (!(s2 <= s0)) {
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
    if (!(s3 <= s1)) {
        if (!(s3 <= s0)) {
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
    if (!(s1 <= s0)) {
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

// Inlined 0x02a10870: Quaternion slerp out = slerp(a, b, t) (exact ARM64 op order).
static void t18_quat_slerp(const uint8_t *m, float out[4],
                           const float a[4], const float b[4], float t) {
    float dot = (((a[0] * b[0]) + (a[1] * b[1])) + (a[2] * b[2])) + (a[3] * b[3]);
    float s10;
    if (dot > 1.0f) {
        s10 = 1.0f;
    } else if (dot < -1.0f) {
        s10 = -1.0f;
    } else {
        s10 = dot;
    }
    float ac_arg = (s10 < 0.0f) ? arm_fneg_f32(s10) : s10;
    float theta  = acosf(ac_arg);
    float sn     = sinf(theta);
    float abs_sn = (sn < 0.0f) ? arm_fneg_f32(sn) : sn;
    float eps    = m_ldf32(m, 0x039d6484u);

    float w0, w1;
    if (abs_sn < eps) {
        w0 = 1.0f - t;
        w1 = t;
    } else {
        float t_theta = theta * t;
        float inv_sn  = 1.0f / sn;
        w0 = inv_sn * sinf(theta - t_theta);
        w1 = inv_sn * sinf(t_theta);
    }
    float sw1 = (s10 < 0.0f) ? arm_fneg_f32(w1) : w1;
    out[0] = (w0 * a[0]) + (sw1 * b[0]);
    out[1] = (w0 * a[1]) + (sw1 * b[1]);
    out[2] = (w0 * a[2]) + (sw1 * b[2]);
    out[3] = (w0 * a[3]) + (sw1 * b[3]);
}

// Inlined 0x02f470e0: Transform slerp (quat) + lerp (pos).
static inline void t18_xf_slerp_lerp(const uint8_t *m, PhiveXf *out,
                                     const PhiveXf *a, const PhiveXf *b, float t) {
    float qa[4] = { a->qx, a->qy, a->qz, a->qw };
    float qb[4] = { b->qx, b->qy, b->qz, b->qw };
    float qo[4];
    t18_quat_slerp(m, qo, qa, qb, t);
    out->qx = qo[0];
    out->qy = qo[1];
    out->qz = qo[2];
    out->qw = qo[3];
    out->tx = a->tx + ((b->tx - a->tx) * t);
    out->ty = a->ty + ((b->ty - a->ty) * t);
    out->tz = a->tz + ((b->tz - a->tz) * t);
}

// Inlined 0x0298b440: sead::Mathf::exp (27-insn LUT fast expf, 0-ULP bit-exact).
static inline float t18_fast_expf_0298b440(const uint8_t *m, float s0) {
    float    inv_ln2 = m_ldf32(m, 0x039d6318u);
    float    ln2     = m_ldf32(m, 0x039d631cu);
    float    scale   = m_ldf32(m, 0x039d6048u);
    int32_t  w8      = arm_fcvtzs_i32(s0 * inv_ln2);
    float    s4      = (float)w8 * ln2;
    float    x       = ((s0 - s4) + ln2) * scale;
    int32_t  w9      = arm_fcvtzs_i32(x);
    float    frac    = x - (float)(uint32_t)w9;
    uint32_t tbl     = m_ldp32(m, 0x04319680u);
    uint32_t ent     = tbl + ((uint32_t)w9 << 3);
    float    t0      = m_ldf32(m, ent + 0u);
    float    t1      = m_ldf32(m, ent + 4u);
    float    y       = t0 + (frac * t1);
    uint32_t bits    = (f32_to_u32(y) + ((uint32_t)w8 << 23)) & 0x7fffffffu;
    return u32_to_f32(bits);
}

// Phive skeleton array accessors (matching game_hot_hle.c Cluster 3).
ACNH_ALWAYS_INLINE uint32_t phive_flag_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x30u);
    uint32_t ptr = m_ldp32(m, skel + 0x38u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)idx) : ptr;
}

ACNH_ALWAYS_INLINE uint32_t phive_local_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x10u);
    uint32_t ptr = m_ldp32(m, skel + 0x18u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

ACNH_ALWAYS_INLINE uint32_t phive_model_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x20u);
    uint32_t ptr = m_ldp32(m, skel + 0x28u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

ACNH_ALWAYS_INLINE int32_t phive_parent_idx(const uint8_t *m, uint32_t skel_def, int32_t bone_idx) {
    uint32_t cap = m_ld32(m, skel_def + 0x18u);
    uint32_t ptr = m_ldp32(m, skel_def + 0x20u);
    uint32_t off = (cap > (uint32_t)bone_idx) ? ((uint32_t)bone_idx << 1) : 0u;
    return (int32_t)(int16_t)m_ld16(m, ptr + off);
}

// Inlined 0x02f57ac0 + 0x02f57b20: get model-space bone transform VA (updating dirty chain).
static __attribute__((noinline)) uint32_t phive_get_model_xf_slow(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    int32_t cur = bone_idx;
    int32_t last;
    for (;;) {
        uint32_t sdef = m_ldp32(m, skel + 8u);
        int32_t  par  = phive_parent_idx(m, sdef, cur);
        if (par == -1) {
            copy_u32s(m, phive_model_ptr(m, skel, cur), phive_local_ptr(m, skel, cur), 7u);
            uint32_t fp = phive_flag_ptr(m, skel, cur);
            m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~2u));
            last = cur;
            break;
        }
        uint32_t fp = phive_flag_ptr(m, skel, cur);
        m_st8(m, fp, (uint8_t)(m_ld8(m, fp) | 8u));
        cur = par;
        if ((m_ld8(m, phive_flag_ptr(m, skel, par)) & 2u) == 0u) {
            last = par;
            break;
        }
    }

    if (last < bone_idx) {
        for (int32_t bi = last + 1; ; bi++) {
            uint32_t fp = phive_flag_ptr(m, skel, bi);
            if ((m_ld8(m, fp) & 8u) != 0u) {
                int32_t par = phive_parent_idx(m, m_ldp32(m, skel + 8u), bi);
                PhiveXf pm, bl, out;
                xf_load(m, phive_model_ptr(m, skel, par), &pm);
                xf_load(m, phive_local_ptr(m, skel, bi),  &bl);
                t18_xf_compose(&out, &pm, &bl);
                xf_store(m, phive_model_ptr(m, skel, bi), &out);
                fp = phive_flag_ptr(m, skel, bi);
                m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~8u & ~2u));
            }
            if (bi == bone_idx) break;
        }
    }
    return phive_model_ptr(m, skel, bone_idx);
}

ACNH_ALWAYS_INLINE uint32_t phive_get_model_xf(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if (__builtin_expect((m_ld8(m, phive_flag_ptr(m, skel, bone_idx)) & 2u) == 0u, 1)) {
        return phive_model_ptr(m, skel, bone_idx);
    }
    return phive_get_model_xf_slow(m, skel, bone_idx);
}

// Inlined 0x02f577f0: get local-space bone transform VA (updating from model if dirty).
static __attribute__((noinline)) uint32_t phive_get_local_xf_slow(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    uint32_t mp  = phive_model_ptr(m, skel, bone_idx);
    int32_t  par = phive_parent_idx(m, m_ldp32(m, skel + 8u), bone_idx);
    uint32_t lp  = phive_local_ptr(m, skel, bone_idx);

    if (par == -1) {
        copy_u32s(m, lp, mp, 7u);
    } else {
        uint32_t old_tx = m_ld32(m, lp + 16u);
        uint32_t old_ty = m_ld32(m, lp + 20u);
        uint32_t old_tz = m_ld32(m, lp + 24u);

        uint32_t par_m = phive_get_model_xf(m, skel, par);
        PhiveXf  pm, cm, out;
        xf_load(m, par_m, &pm);
        xf_load(m, mp,    &cm);
        t18_xf_inv_compose(m, &out, &pm, &cm);

        uint32_t dst_l = phive_local_ptr(m, skel, bone_idx);
        xf_store(m, dst_l, &out);

        float fx  = out.tx - u32_to_f32(old_tx);
        float sum = ((fx < 0.0f) ? -fx : fx) + 0.0f;
        float fy  = out.ty - u32_to_f32(old_ty);
        sum = sum + ((fy < 0.0f) ? -fy : fy);
        float fz  = out.tz - u32_to_f32(old_tz);
        float l1  = sum + ((fz < 0.0f) ? -fz : fz);
        float thr = m_ldf32(m, 0x041a9980u) * m_ldf32(m, 0x039d6404u);
        if (l1 < thr) {
            uint32_t lp2 = phive_local_ptr(m, skel, bone_idx);
            m_st32(m, lp2 + 16u, old_tx);
            m_st32(m, lp2 + 20u, old_ty);
            m_st32(m, lp2 + 24u, old_tz);
        }
    }

    uint32_t fp = phive_flag_ptr(m, skel, bone_idx);
    m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~1u));
    return phive_local_ptr(m, skel, bone_idx);
}

ACNH_ALWAYS_INLINE uint32_t phive_get_local_xf(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if (__builtin_expect((m_ld8(m, phive_flag_ptr(m, skel, bone_idx)) & 1u) == 0u, 1)) {
        return phive_local_ptr(m, skel, bone_idx);
    }
    return phive_get_local_xf_slow(m, skel, bone_idx);
}

// Inlined 0x02f57ed0: propagate dirty-model flag to descendants of bone_idx.
static __attribute__((noinline)) void phive_mark_descendants_dirty(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    int32_t  bone_count = (int32_t)m_ld32(m, m_ldp32(m, skel + 8u) + 8u);
    uint32_t fp0        = phive_flag_ptr(m, skel, bone_idx);
    m_st8(m, fp0, (uint8_t)(m_ld8(m, fp0) | 4u));

    int32_t start = (int32_t)((uint32_t)bone_idx + 1u);
    if (start >= bone_count) return;

    for (int32_t bi = start; bi != bone_count; bi++) {
        int32_t par = phive_parent_idx(m, m_ldp32(m, skel + 8u), bi);
        if (par != -1 && (m_ld8(m, phive_flag_ptr(m, skel, par)) & 4u) != 0u) {
            phive_get_local_xf(m, skel, bi);
            uint32_t fp = phive_flag_ptr(m, skel, bi);
            m_st8(m, fp, (uint8_t)(m_ld8(m, fp) | 4u));
        }
    }

    for (int32_t bi = start; bi != bone_count; bi++) {
        uint32_t fp = phive_flag_ptr(m, skel, bi);
        if ((m_ld8(m, fp) & 4u) != 0u) {
            m_st8(m, fp, 2u);
            m_st8(m, skel + 0x40u, 0u);
        }
    }
}

// Inlined 0x02f57fe0: set local bone transform & mark descendants dirty.
static inline void phive_set_local_xf(uint8_t *m, uint32_t skel, int32_t bone_idx, const PhiveXf *xf) {
    phive_mark_descendants_dirty(m, skel, bone_idx);
    xf_store(m, phive_local_ptr(m, skel, bone_idx), xf);
    m_st8(m, phive_flag_ptr(m, skel, bone_idx), 2u);
    m_st8(m, skel + 0x40u, 0u);
}

// Inlined 0x02f57d60 (with w3 == 1): set model bone transform & mark descendants dirty.
static inline void phive_set_model_xf_propagate(uint8_t *m, uint32_t skel, int32_t bone_idx, const PhiveXf *xf) {
    phive_mark_descendants_dirty(m, skel, bone_idx);
    xf_store(m, phive_model_ptr(m, skel, bone_idx), xf);
    m_st8(m, phive_flag_ptr(m, skel, bone_idx), 1u);
    m_st8(m, skel + 0x41u, 0u);
}

// ============================================================================
// 1. 0x02f449b0: Phive Skeleton Chain/IK/Spring Solver
// ============================================================================

ACNH_HOT void hle_game_02f449b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t mtx_va   = (uint32_t)c->x[1];

    // 0x02f449e0..0x02f44a5c: early-out guards
    if ((m_ld16(m, self + 0x18u) & 1u) != 0u) return;
    if ((int16_t)m_ld16(m, self + 0x30u) == -1) return;
    int32_t bone32 = (int32_t)(int16_t)m_ld16(m, self + 0x32u);
    if (bone32 == -1) return;
    if (m_ld64(m, self + 0x28u) == 0ull) return;
    uint32_t skel = m_ldp32(m, self + 0x20u);
    if (skel == 0u || m_ld64(m, skel + 8u) == 0ull) return;

    // 0x02f44a60..0x02f44a74: world_xf ([x29 - 0xb8]) from input 3x4 matrix
    float m34[12];
    for (uint32_t i = 0u; i < 12u; i++) {
        m34[i] = m_ldf32(m, mtx_va + (i << 2));
    }
    PhiveXf world_xf;
    {
        float wq[4];
        t18_mat34_to_quat(c, m34, wq);
        world_xf.qx = wq[0];
        world_xf.qy = wq[1];
        world_xf.qz = wq[2];
        world_xf.qw = wq[3];
        world_xf.tx = m34[3];
        world_xf.ty = m34[7];
        world_xf.tz = m34[11];
    }

    // 0x02f44a78..0x02f44ae0: offset bone32's local translation by [self + 0x34..0x3c]
    PhiveXf tmp_xf;
    {
        uint32_t lp = phive_get_local_xf(m, skel, bone32);
        xf_load(m, lp, &tmp_xf);
        tmp_xf.tx = m_ldf32(m, self + 0x34u) + tmp_xf.tx;
        tmp_xf.ty = m_ldf32(m, self + 0x38u) + tmp_xf.ty;
        tmp_xf.tz = m_ldf32(m, self + 0x3cu) + tmp_xf.tz;
        phive_set_local_xf(m, skel, bone32, &tmp_xf);
    }

    // 0x02f44ae4..0x02f44b2c: tmp_xf = [self + 0x5c..0x74] with pos += [self + 0x34..0x3c]
    xf_load(m, self + 0x5cu, &tmp_xf);
    tmp_xf.tx = tmp_xf.tx + m_ldf32(m, self + 0x34u);
    tmp_xf.ty = tmp_xf.ty + m_ldf32(m, self + 0x38u);
    tmp_xf.tz = tmp_xf.tz + m_ldf32(m, self + 0x3cu);

    // 0x02f44b30..0x02f44cfc: reset branch vs normal frame
    float   prev_px, prev_py, prev_pz;
    float   prev_vx, prev_vy, prev_vz;
    int32_t count;

    uint16_t flags = m_ld16(m, self + 0x18u);
    if (__builtin_expect((flags & 2u) != 0u, 0)) {
        m_st16(m, self + 0x18u, (uint16_t)(flags & ~2u));
        PhiveXf xf88, xf68;
        xf_identity(m, &xf88);
        xf_identity(m, &xf68);

        count = (int32_t)m_ld32(m, self + 0x98u);
        if (count >= 1) {
            uint32_t zero_ptr = m_ldp32(m, 0x042d06b0u);
            for (int32_t i = 0; i < count; i++) {
                uint32_t arr  = m_ldp32(m, self + 0xa0u);
                uint32_t node = arr + (uint32_t)i * 0xe0u;
                if (i == 0) {
                    t18_xf_compose(&xf88, &world_xf, &tmp_xf);
                    int32_t  bidx = (int32_t)(int16_t)m_ld16(m, node + 0x1eu);
                    uint32_t mp   = phive_get_model_xf(m, skel, bidx);
                    PhiveXf  mxf;
                    xf_load(m, mp, &mxf);
                    t18_xf_compose(&xf68, &world_xf, &mxf);
                } else {
                    int16_t h1c = (int16_t)m_ld16(m, node + 0x1cu);
                    int16_t h1e = (int16_t)m_ld16(m, node + 0x1eu);
                    if (h1c != -1 && h1e != -1) {
                        PhiveXf nxf;
                        xf_load(m, node, &nxf);
                        t18_xf_compose(&xf88, &xf88, &nxf);
                        int32_t bidx;
                        if ((int16_t)m_ld16(m, node + 0x1cu) == -1 ||
                            m_ld16(m, node + 0x1eu) == 0xffffu) {
                            bidx = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, node + 0x20u) + 0x1eu);
                        } else {
                            bidx = (int32_t)(int16_t)m_ld16(m, node + 0x1eu);
                        }
                        uint32_t lp = phive_get_local_xf(m, skel, bidx);
                        PhiveXf  lxf;
                        xf_load(m, lp, &lxf);
                        t18_xf_compose(&xf68, &xf68, &lxf);
                    }
                }
                m_stf32(m, node + 0x68u, xf88.tx);
                m_stf32(m, node + 0x6cu, xf88.ty);
                m_stf32(m, node + 0x70u, xf88.tz);
                uint32_t z0 = m_ldraw32(m, zero_ptr + 0u);
                uint32_t z1 = m_ldraw32(m, zero_ptr + 4u);
                uint32_t z2 = m_ldraw32(m, zero_ptr + 8u);
                m_straw32(m, node + 0x74u, z0);
                m_straw32(m, node + 0x78u, z1);
                m_straw32(m, node + 0x7cu, z2);
                m_stf32(m, node + 0xa4u, xf68.tx);
                m_stf32(m, node + 0xa8u, xf68.ty);
                m_stf32(m, node + 0xacu, xf68.tz);
                m_straw32(m, node + 0xb0u, z0);
                m_straw32(m, node + 0xb4u, z1);
                m_straw32(m, node + 0xb8u, z2);
                count = (int32_t)m_ld32(m, self + 0x98u);
            }
        }
        m_st32(m, self + 0x7cu, 0u);
        xf_store(m, self + 0x40u, &world_xf);
        prev_px = world_xf.tx;
        prev_py = world_xf.ty;
        prev_pz = world_xf.tz;
        prev_vx = 0.0f;
        prev_vy = 0.0f;
        prev_vz = 0.0f;
        m_st64(m, self + 0x80u, 0ull);
        m_st32(m, self + 0x88u, 0u);
    } else {
        prev_px = m_ldf32(m, self + 0x50u);
        prev_py = m_ldf32(m, self + 0x54u);
        prev_pz = m_ldf32(m, self + 0x58u);
        prev_vx = m_ldf32(m, self + 0x80u);
        prev_vy = m_ldf32(m, self + 0x84u);
        prev_vz = m_ldf32(m, self + 0x88u);
        count   = (int32_t)m_ld32(m, self + 0x98u);
    }

    // 0x02f44d00..0x02f44da4: root velocity & directional impulses
    float fwd_x = m34[2],  pos_x = m34[3];
    float fwd_y = m34[6],  pos_y = m34[7];
    float fwd_z = m34[10], pos_z = m34[11];

    float neg_fwd_x = arm_fneg_f32(fwd_x);
    float neg_fwd_y = arm_fneg_f32(fwd_y);
    float neg_fwd_z = arm_fneg_f32(fwd_z);

    float ext_x = m_ldf32(m, self + 0x8cu);
    float ext_y = m_ldf32(m, self + 0x90u);
    float ext_z = m_ldf32(m, self + 0x94u);

    float vel_x = (pos_x - prev_px) - ext_x;
    float vel_y = (pos_y - prev_py) - ext_y;
    float vel_z = (pos_z - prev_pz) - ext_z;

    float fy_vy     = fwd_y * vel_y;
    float fx_vx     = fwd_x * vel_x;
    float fz_vz     = fwd_z * vel_z;
    float prev_dot  = ((fwd_x * prev_vx) + (fwd_y * prev_vy)) + (fwd_z * prev_vz);
    prev_dot        = arm_fmax_zero(prev_dot);
    float cur_dot   = arm_fmax_zero((fx_vx + fy_vy) + fz_vz);
    float sp_10     = arm_fmax_zero(prev_dot - cur_dot);
    float sp_0c     = arm_fmax_zero(((vel_x * neg_fwd_x) - fy_vy) - fz_vz);

    m_stf32(m, self + 0x80u, vel_x);
    m_stf32(m, self + 0x84u, vel_y);
    m_stf32(m, self + 0x88u, vel_z);

    // ------------------------------------------------------------------------
    // Pass 1 (0x02f44da8..0x02f451d4): Reference chain (+0x68..0x84) spring integration
    // ------------------------------------------------------------------------
    if (count >= 1) {
        float imp1_x = sp_10 * neg_fwd_x;
        float imp1_y = sp_10 * neg_fwd_y;
        float imp1_z = sp_10 * neg_fwd_z;
        float imp2_x = sp_0c * neg_fwd_x;
        float imp2_y = sp_0c * neg_fwd_y;
        float imp2_z = sp_0c * neg_fwd_z;

        uint32_t axis_ptr = m_ldp32(m, 0x042d4a50u);

        for (int32_t i = 0; i < count; i++) {
            uint32_t arr  = m_ldp32(m, self + 0xa0u);
            uint32_t node = arr + (uint32_t)i * 0xe0u;
            uint32_t par  = m_ldp32(m, node + 0x20u);

            float tgt_x, tgt_y, tgt_z;
            if (par == 0u) {
                float out3[3];
                t18_xf_vec3(out3, &world_xf, tmp_xf.tx, tmp_xf.ty, tmp_xf.tz);
                tgt_x = out3[0];
                tgt_y = out3[1];
                tgt_z = out3[2];
                par   = m_ldp32(m, node + 0x20u);
            } else {
                float ntx = m_ldf32(m, node + 0x10u);
                float nty = m_ldf32(m, node + 0x14u);
                float ntz = m_ldf32(m, node + 0x18u);
                float blen = arm_fsqrt_f32(c, ((ntx * ntx) + (nty * nty)) + (ntz * ntz));

                uint32_t gpar = m_ldp32(m, par + 0x20u);
                float off_x, off_y, off_z;
                if (gpar != 0u) {
                    off_x = m_ldf32(m, par + 0x68u) - m_ldf32(m, gpar + 0x68u);
                    off_y = m_ldf32(m, par + 0x6cu) - m_ldf32(m, gpar + 0x6cu);
                    off_z = m_ldf32(m, par + 0x70u) - m_ldf32(m, gpar + 0x70u);
                    float dlen = arm_fsqrt_f32(c, ((off_x * off_x) + (off_y * off_y)) + (off_z * off_z));
                    if (dlen > 0.0f) {
                        float k = blen / dlen;
                        off_x = off_x * k;
                        off_y = off_y * k;
                        off_z = off_z * k;
                    }
                } else {
                    float ax = m_ldf32(m, axis_ptr + 0u);
                    float ay = m_ldf32(m, axis_ptr + 4u);
                    float az = m_ldf32(m, axis_ptr + 8u);
                    float alen = arm_fsqrt_f32(c, ((ax * ax) + (ay * ay)) + (az * az));
                    float vx = arm_fneg_f32(ax);
                    float vy = arm_fneg_f32(ay);
                    float vz = arm_fneg_f32(az);
                    if (alen > 0.0f) {
                        float k = blen / alen;
                        vx = k * vx;
                        vy = k * vy;
                        vz = k * vz;
                    }
                    // Rotate (vx, vy, vz) by world_xf.q (exact lines 0x02f44f84..0x02f4502c)
                    float qx = world_xf.qx, qy = world_xf.qy, qz = world_xf.qz, qw = world_xf.qw;
                    float r5  = ((vz * qy) - (vy * qz)) + (vx * qw);
                    float r16 = ((vx * qz) - (vz * qx)) + (vy * qw);
                    float r17 = (vz * qw) + ((vy * qx) - (vx * qy));
                    float r1  = (arm_fneg_f32(vx * qx) - (vy * qy)) - (vz * qz);
                    off_x = ((qy * r17) + ((qw * r5) - (qz * r16))) - (qx * r1);
                    off_y = (((qz * r5) + (qw * r16)) - (qx * r17)) - (qy * r1);
                    off_z = ((qw * r17) + ((qx * r16) - (qy * r5))) - (qz * r1);
                }
                par = m_ldp32(m, node + 0x20u);
                tgt_x = off_x + m_ldf32(m, par + 0x68u);
                tgt_y = off_y + m_ldf32(m, par + 0x6cu);
                tgt_z = off_z + m_ldf32(m, par + 0x70u);
            }

            // Spring velocity integration (0x02f45050..0x02f450c8)
            float p68x  = m_ldf32(m, node + 0x68u);
            float p68y  = m_ldf32(m, node + 0x6cu);
            float p68z  = m_ldf32(m, node + 0x70u);
            float v74x  = m_ldf32(m, node + 0x74u);
            float v74y  = m_ldf32(m, node + 0x78u);
            float v74z  = m_ldf32(m, node + 0x7cu);
            float stiff = m_ldf32(m, node + 0x80u);
            float damp  = m_ldf32(m, node + 0x84u);
            float ex    = m_ldf32(m, self + 0x8cu);
            float ey    = m_ldf32(m, self + 0x90u);
            float ez    = m_ldf32(m, self + 0x94u);
            float omd   = 1.0f - damp;

            float nvx = (imp1_x + ((tgt_x - p68x) * stiff)) + (ex + ((v74x - ex) * omd));
            float nvy = (imp1_y + ((tgt_y - p68y) * stiff)) + (ey + ((v74y - ey) * omd));
            float nvz = (imp1_z + ((tgt_z - p68z) * stiff)) + (ez + ((v74z - ez) * omd));
            m_stf32(m, node + 0x74u, nvx);
            m_stf32(m, node + 0x78u, nvy);
            m_stf32(m, node + 0x7cu, nvz);

            if (par == 0u) {
                m_stf32(m, node + 0x68u, tgt_x);
                m_stf32(m, node + 0x6cu, tgt_y);
                m_stf32(m, node + 0x70u, tgt_z);
            } else {
                float ex2 = m_ldf32(m, self + 0x8cu);
                float ey2 = m_ldf32(m, self + 0x90u);
                float ez2 = m_ldf32(m, self + 0x94u);
                float nx  = p68x + ((imp2_x + nvx) + ex2);
                float ny  = p68y + ((imp2_y + nvy) + ey2);
                float nz  = p68z + ((imp2_z + nvz) + ez2);
                m_stf32(m, node + 0x68u, nx);
                m_stf32(m, node + 0x6cu, ny);
                m_stf32(m, node + 0x70u, nz);

                float dx = nx - m_ldf32(m, par + 0x68u);
                float dy = ny - m_ldf32(m, par + 0x6cu);
                float dz = nz - m_ldf32(m, par + 0x70u);
                float dlen = arm_fsqrt_f32(c, ((dx * dx) + (dy * dy)) + (dz * dz));
                if (dlen > 0.0f) {
                    float inv = 1.0f / dlen;
                    dx = dx * inv;
                    dy = dy * inv;
                    dz = dz * inv;
                }
                float btx = m_ldf32(m, node + 0x10u);
                float bty = m_ldf32(m, node + 0x14u);
                float btz = m_ldf32(m, node + 0x18u);
                float blen = arm_fsqrt_f32(c, ((btx * btx) + (bty * bty)) + (btz * btz));
                uint32_t par2 = m_ldp32(m, node + 0x20u);
                m_stf32(m, node + 0x68u, m_ldf32(m, par2 + 0x68u) + (dx * blen));
                m_stf32(m, node + 0x6cu, (dy * blen) + m_ldf32(m, par2 + 0x6cu));
                m_stf32(m, node + 0x70u, (dz * blen) + m_ldf32(m, par2 + 0x70u));
            }
            count = (int32_t)m_ld32(m, self + 0x98u);
        }
    }

    // ------------------------------------------------------------------------
    // Pass 2 (0x02f451d8..0x02f4595c): Reference bone rotations + angular sum
    // ------------------------------------------------------------------------
    PhiveXf xf68;
    xf_identity(m, &xf68);
    if ((int16_t)m_ld16(m, self + 0x78u) != -1) {
        int32_t b7a = (int32_t)(int16_t)m_ld16(m, self + 0x7au);
        if (b7a != -1) {
            uint32_t mp = phive_get_model_xf(m, skel, b7a);
            xf_load(m, mp, &xf68);
        }
    }

    float    angle_sum = 0.0f;
    uint32_t ucount    = m_ld32(m, self + 0x98u);
    if (ucount != 0u) {
        float    q_acc_x   = world_xf.qx;
        float    q_acc_y   = world_xf.qy;
        float    q_acc_z   = world_xf.qz;
        float    q_acc_w   = world_xf.qw;
        float    eps_188   = m_ldf32(m, 0x039d6188u);
        float    eps_484   = m_ldf32(m, 0x039d6484u);
        float    neg_eps   = m_ldf32(m, 0x039d60f4u);
        uint32_t axis_ptr  = m_ldp32(m, 0x042d4a50u);
        uint32_t idq_ptr   = m_ldp32(m, 0x04326b10u);
        uint32_t arr       = m_ldp32(m, self + 0xa0u);

        for (uint32_t i = 0u; i < ucount; i++) {
            uint32_t node  = arr + i * 0xe0u;
            uint32_t child = m_ldp32(m, node + 0x28u);

            float dir_x, dir_y, dir_z;
            if (child != 0u) {
                dir_x = m_ldf32(m, child + 0x68u) - m_ldf32(m, node + 0x68u);
                dir_y = m_ldf32(m, child + 0x6cu) - m_ldf32(m, node + 0x6cu);
                dir_z = m_ldf32(m, child + 0x70u) - m_ldf32(m, node + 0x70u);
            } else {
                uint32_t par = m_ldp32(m, node + 0x20u);
                float nx = m_ldf32(m, node + 0x68u);
                float ny = m_ldf32(m, node + 0x6cu);
                float nz = m_ldf32(m, node + 0x70u);
                float tx = nx - (m_ldf32(m, par + 0x68u) - nx);
                float ty = ny - (m_ldf32(m, par + 0x6cu) - ny);
                float tz = nz - (m_ldf32(m, par + 0x70u) - nz);
                dir_x = tx - nx;
                dir_y = ty - ny;
                dir_z = tz - nz;
            }
            float dlen = arm_fsqrt_f32(c, ((dir_x * dir_x) + (dir_y * dir_y)) + (dir_z * dir_z));
            if (dlen > 0.0f) {
                float inv = 1.0f / dlen;
                dir_x = dir_x * inv;
                dir_y = dir_y * inv;
                dir_z = dir_z * inv;
            }

            // 0x02f4533c..0x02f453e8: v = rotate(q_acc, -axis)
            float ax = m_ldf32(m, axis_ptr + 0u);
            float ay = m_ldf32(m, axis_ptr + 4u);
            float az = m_ldf32(m, axis_ptr + 8u);
            float r3 = ((q_acc_z * ay) - (q_acc_y * az)) - (q_acc_w * ax);
            float r4 = ((q_acc_x * az) - (q_acc_z * ax)) - (q_acc_w * ay);
            float r5 = ((q_acc_y * ax) - (q_acc_x * ay)) - (q_acc_w * az);
            float r2 = ((q_acc_y * ay) + (q_acc_x * ax)) + (q_acc_z * az);

            float vx = ((q_acc_y * r5) + ((q_acc_w * r3) - (q_acc_z * r4))) - (q_acc_x * r2);
            float vy = (((q_acc_z * r3) + (q_acc_w * r4)) - (q_acc_x * r5)) - (q_acc_y * r2);
            float vz = ((q_acc_w * r5) + ((q_acc_x * r4) - (q_acc_y * r3))) - (q_acc_z * r2);

            // 0x02f453ec..0x02f454e0: shortest-arc dq = (dqx, dqy, dqz, dqw) from v to dir
            float dp1 = (((dir_y * vy) + (dir_x * vx)) + (dir_z * vz)) + 1.0f;
            float dqx, dqy, dqz, dqw;
            if (dp1 > eps_188) {
                float cz = (dir_y * vx) - (dir_x * vy);
                float cx = (dir_z * vy) - (dir_y * vz);
                float cy = (dir_x * vz) - (dir_z * vx);
                float sr = arm_fsqrt_f32(c, dp1 + dp1);
                float inv = 1.0f / sr;
                dqw = sr * 0.5f;
                dqx = cx * inv;
                dqy = cy * inv;
                dqz = cz * inv;
            } else {
                if (vy > eps_188 || !(vy >= neg_eps)) {
                    float ratio = (vx * vx) / (vy * vy);
                    float inv_r = 1.0f / (ratio + 1.0f);
                    dqx = arm_fneg_f32(arm_fsqrt_f32(c, inv_r));
                    dqy = arm_fsqrt_f32(c, ratio * inv_r);
                    dqz = 0.0f;
                    dqw = 0.0f;
                } else {
                    dqx = 0.0f;
                    dqy = 1.0f;
                    dqz = 0.0f;
                    dqw = 0.0f;
                }
            }

            // 0x02f454e4..0x02f455dc: q_acc = normalize(dq * q_acc)
            {
                float old_x = q_acc_x, old_y = q_acc_y, old_z = q_acc_z, old_w = q_acc_w;
                float nw = (((old_w * dqw) - (old_x * dqx)) - (old_y * dqy)) - (old_z * dqz);
                float nx = (((old_w * dqx) + (old_x * dqw)) + (old_z * dqy)) - (old_y * dqz);
                float ny = (old_x * dqz) + ((old_w * dqy) + ((old_y * dqw) - (old_z * dqx)));
                float nz = (old_w * dqz) + (((old_y * dqx) + (old_z * dqw)) - (old_x * dqy));
                float nlen = arm_fsqrt_f32(c, (((nw * nw) + (nx * nx)) + (ny * ny)) + (nz * nz));
                if (nlen > 0.0f) {
                    float inv = 1.0f / nlen;
                    q_acc_w = inv * nw;
                    q_acc_x = inv * nx;
                    q_acc_y = inv * ny;
                    q_acc_z = inv * nz;
                } else {
                    q_acc_w = nw;
                    q_acc_x = nx;
                    q_acc_y = ny;
                    q_acc_z = nz;
                }
            }

            // 0x02f455dc..0x02f45814: local delta rotation q_delta = q_wb * (dq * (inv(q_wb) * idq))
            float __attribute__((aligned(16))) q_delta[4];
            {
                // q_wb = world_xf.q * xf68.q (s1=x, s2=y, s3=z, s0=w)
                float wx = world_xf.qx, wy = world_xf.qy, wz = world_xf.qz, ww = world_xf.qw;
                float bx = xf68.qx,     by = xf68.qy,     bz = xf68.qz,     bw = xf68.qw;
                float wb_w = (((ww * bw) - (wx * bx)) - (wy * by)) - (wz * bz);
                float wb_x = (((wx * bw) + (ww * bx)) + (wy * bz)) - (wz * by);
                float wb_y = (wz * bx) + ((wy * bw) + ((ww * by) - (wx * bz)));
                float wb_z = (wz * bw) + (((wx * by) + (ww * bz)) - (wy * bx));

                float wb_nsq = (wb_z * wb_z) + (((wb_w * wb_w) + (wb_x * wb_x)) + (wb_y * wb_y));
                float iw = wb_w, ix = wb_x, iy = wb_y, iz = wb_z;
                if (wb_nsq > eps_484) {
                    float inv = 1.0f / wb_nsq;
                    iw = wb_w * inv;
                    ix = wb_x * inv;
                    iy = wb_y * inv;
                    iz = wb_z * inv;
                }

                float id_x = m_ldf32(m, idq_ptr + 0x00u);
                float id_y = m_ldf32(m, idq_ptr + 0x04u);
                float id_z = m_ldf32(m, idq_ptr + 0x08u);
                float id_w = m_ldf32(m, idq_ptr + 0x0cu);

                // q1 = conj(i) * idq (s19=w, s22=x, s7=y, s4=z)
                float q1_w = (((iw * id_w) + (id_x * ix)) + (id_y * iy)) + (id_z * iz);
                float q1_x = (((iw * id_x) - (id_w * ix)) - (id_y * iz)) + (id_z * iy);
                float q1_y = ((iw * id_y) + ((id_x * iz) - (id_w * iy))) - (id_z * ix);
                float q1_z = (iw * id_z) + (((id_w * arm_fneg_f32(iz)) - (id_x * iy)) + (id_y * ix));

                // q2 = dq * q1 (s5=w, s6=x, s16=y, s4=z)
                float q2_w = (((dqw * q1_w) - (dqx * q1_x)) - (dqy * q1_y)) - (dqz * q1_z);
                float q2_x = (((dqw * q1_x) + (dqx * q1_w)) + (dqz * q1_y)) - (dqy * q1_z);
                float q2_y = (dqx * q1_z) + ((dqw * q1_y) + ((dqy * q1_w) - (dqz * q1_x)));
                float q2_z = (dqw * q1_z) + (((dqy * q1_x) + (dqz * q1_w)) - (dqx * q1_y));

                // q_delta = q_wb * q2 (s17=x, s18=y, s0=z, s7=w)
                float d_w = (((wb_w * q2_w) - (wb_x * q2_x)) - (wb_y * q2_y)) - (wb_z * q2_z);
                float d_x = (((wb_w * q2_x) + (wb_x * q2_w)) + (wb_z * q2_y)) - (wb_y * q2_z);
                float d_y = (wb_x * q2_z) + ((wb_w * q2_y) + ((wb_y * q2_w) - (wb_z * q2_x)));
                float d_z = (wb_w * q2_z) + (((wb_y * q2_x) + (wb_z * q2_w)) - (wb_x * q2_y));

                q_delta[0] = d_x;
                q_delta[1] = d_y;
                q_delta[2] = d_z;
                q_delta[3] = d_w;
            }

            // 0x02f45818..0x02f4595c: apply q_delta to local bone xf, update xf68 & node history
            int32_t bidx;
            if ((int16_t)m_ld16(m, node + 0x1cu) == -1 || m_ld16(m, node + 0x1eu) == 0xffffu) {
                bidx = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, node + 0x20u) + 0x1eu);
            } else {
                bidx = (int32_t)(int16_t)m_ld16(m, node + 0x1eu);
            }
            uint32_t lp = phive_get_local_xf(m, skel, bidx);
            PhiveXf  xf38;
            xf_load(m, lp, &xf38);
            {
                float __attribute__((aligned(16))) qin[4] = { xf38.qx, xf38.qy, xf38.qz, xf38.qw };
                float __attribute__((aligned(16))) qout[4];
                t18_quat_mul(qout, q_delta, qin);
                xf38.qx = qout[0];
                xf38.qy = qout[1];
                xf38.qz = qout[2];
                xf38.qw = qout[3];
            }
            xf_store(m, node + 0x88u, &xf38);
            t18_xf_compose(&xf68, &xf68, &xf38);

            copy_u32s(m, node + 0x4cu, node + 0x30u, 7u);
            xf_store(m, node + 0x30u, &xf68);

            float aw = (dqw < 0.0f) ? arm_fneg_f32(dqw) : dqw;
            float cw = (aw < 0.0f) ? 0.0f : arm_fmin_one(aw);
            float ang = acosf(cw);
            angle_sum = angle_sum + (ang + ang);
        }
    }

    // ------------------------------------------------------------------------
    // Pass 3 (0x02f45960..0x02f45df4): Secondary chain (+0xa4..0xc0) spring integration
    // ------------------------------------------------------------------------
    count = (int32_t)m_ld32(m, self + 0x98u);
    if (count >= 1) {
        float imp1_x = sp_10 * neg_fwd_x;
        float imp1_y = sp_10 * neg_fwd_y;
        float imp1_z = sp_10 * neg_fwd_z;
        float imp2_x = sp_0c * neg_fwd_x;
        float imp2_y = sp_0c * neg_fwd_y;
        float imp2_z = sp_0c * neg_fwd_z;

        for (int32_t i = 0; i < count; i++) {
            uint32_t arr  = m_ldp32(m, self + 0xa0u);
            uint32_t node = arr + (uint32_t)i * 0xe0u;
            uint32_t par  = m_ldp32(m, node + 0x20u);

            float tgt_x, tgt_y, tgt_z;
            if (par == 0u) {
                float out3[3];
                t18_xf_vec3(out3, &world_xf, tmp_xf.tx, tmp_xf.ty, tmp_xf.tz);
                tgt_x = out3[0];
                tgt_y = out3[1];
                tgt_z = out3[2];
                par   = m_ldp32(m, node + 0x20u);
            } else {
                float ntx = m_ldf32(m, node + 0x10u);
                float nty = m_ldf32(m, node + 0x14u);
                float ntz = m_ldf32(m, node + 0x18u);
                uint32_t gpar = m_ldp32(m, par + 0x20u);
                float off_x, off_y, off_z;
                if (gpar != 0u) {
                    float blen = arm_fsqrt_f32(c, ((ntx * ntx) + (nty * nty)) + (ntz * ntz));
                    off_x = m_ldf32(m, par + 0xa4u) - m_ldf32(m, gpar + 0xa4u);
                    off_y = m_ldf32(m, par + 0xa8u) - m_ldf32(m, gpar + 0xa8u);
                    off_z = m_ldf32(m, par + 0xacu) - m_ldf32(m, gpar + 0xacu);
                    float dlen = arm_fsqrt_f32(c, ((off_x * off_x) + (off_y * off_y)) + (off_z * off_z));
                    if (dlen > 0.0f) {
                        float k = blen / dlen;
                        off_x = off_x * k;
                        off_y = off_y * k;
                        off_z = off_z * k;
                    }
                } else {
                    // 0x02f45ab8..0x02f45be4: q_root = world_xf.q * self->q5c, rotate node.pos10
                    float wx = world_xf.qx, wy = world_xf.qy, wz = world_xf.qz, ww = world_xf.qw;
                    float sx = m_ldf32(m, self + 0x5cu), sy = m_ldf32(m, self + 0x60u);
                    float sz = m_ldf32(m, self + 0x64u), sw = m_ldf32(m, self + 0x68u);

                    float qw = (((ww * sw) - (wx * sx)) - (wy * sy)) - (wz * sz);
                    float qx = (((sw * wx) + (ww * sx)) + (wy * sz)) - (sy * wz);
                    float qy = (sx * wz) + ((sw * wy) + ((ww * sy) - (wx * sz)));
                    float qz = (sw * wz) + (((wx * sy) + (ww * sz)) - (sx * wy));

                    float r2 = (qw * ntx) + ((qy * ntz) - (qz * nty));
                    float r6 = (qw * nty) + ((qz * ntx) - (qx * ntz));
                    float r7 = (qw * ntz) + ((qx * nty) - (qy * ntx));
                    float r1 = (arm_fneg_f32(qx * ntx) - (qy * nty)) - (qz * ntz);

                    off_x = ((qy * r7) + ((qw * r2) - (qz * r6))) - (qx * r1);
                    off_y = (((qz * r2) + (qw * r6)) - (qx * r7)) - (qy * r1);
                    off_z = ((qw * r7) + ((qx * r6) - (qy * r2))) - (qz * r1);
                }
                par   = m_ldp32(m, node + 0x20u);
                tgt_x = off_x + m_ldf32(m, par + 0xa4u);
                tgt_y = off_y + m_ldf32(m, par + 0xa8u);
                tgt_z = off_z + m_ldf32(m, par + 0xacu);
            }

            // Spring velocity integration (0x02f45c08..0x02f45c7c)
            float pa4x  = m_ldf32(m, node + 0xa4u);
            float pa4y  = m_ldf32(m, node + 0xa8u);
            float pa4z  = m_ldf32(m, node + 0xacu);
            float vb0x  = m_ldf32(m, node + 0xb0u);
            float vb0y  = m_ldf32(m, node + 0xb4u);
            float vb0z  = m_ldf32(m, node + 0xb8u);
            float stiff = m_ldf32(m, node + 0xbcu);
            float damp  = m_ldf32(m, node + 0xc0u);
            float ex    = m_ldf32(m, self + 0x8cu);
            float ey    = m_ldf32(m, self + 0x90u);
            float ez    = m_ldf32(m, self + 0x94u);
            float omd   = 1.0f - damp;

            float nvx = (imp1_x + ((tgt_x - pa4x) * stiff)) + (ex + ((vb0x - ex) * omd));
            float nvy = (imp1_y + ((tgt_y - pa4y) * stiff)) + (ey + ((vb0y - ey) * omd));
            float nvz = (imp1_z + ((tgt_z - pa4z) * stiff)) + (ez + ((vb0z - ez) * omd));
            m_stf32(m, node + 0xb0u, nvx);
            m_stf32(m, node + 0xb4u, nvy);
            m_stf32(m, node + 0xb8u, nvz);

            float nx, ny, nz;
            if (par == 0u) {
                int32_t  b7a = (int32_t)(int16_t)m_ld16(m, self + 0x7au);
                uint32_t mp  = phive_get_model_xf(m, skel, b7a);
                PhiveXf  mxf, xf88;
                xf_load(m, mp, &mxf);
                t18_xf_compose(&xf88, &world_xf, &mxf);
                float out3[3];
                t18_xf_vec3(out3, &xf88,
                            m_ldf32(m, node + 0x98u),
                            m_ldf32(m, node + 0x9cu),
                            m_ldf32(m, node + 0xa0u));
                nx = out3[0];
                ny = out3[1];
                nz = out3[2];
                m_stf32(m, node + 0xa4u, nx);
                m_stf32(m, node + 0xa8u, ny);
                m_stf32(m, node + 0xacu, nz);
                par = m_ldp32(m, node + 0x20u);
            } else {
                float ex2 = m_ldf32(m, self + 0x8cu);
                float ey2 = m_ldf32(m, self + 0x90u);
                float ez2 = m_ldf32(m, self + 0x94u);
                nx = pa4x + ((imp2_x + nvx) + ex2);
                ny = pa4y + ((imp2_y + nvy) + ey2);
                nz = pa4z + ((imp2_z + nvz) + ez2);
                m_stf32(m, node + 0xa4u, nx);
                m_stf32(m, node + 0xa8u, ny);
                m_stf32(m, node + 0xacu, nz);
            }

            if (par != 0u) {
                float dx = nx - m_ldf32(m, par + 0xa4u);
                float dy = ny - m_ldf32(m, par + 0xa8u);
                float dz = nz - m_ldf32(m, par + 0xacu);
                float dlen = arm_fsqrt_f32(c, ((dx * dx) + (dy * dy)) + (dz * dz));
                if (dlen > 0.0f) {
                    float inv = 1.0f / dlen;
                    dx = dx * inv;
                    dy = dy * inv;
                    dz = dz * inv;
                }
                float btx = m_ldf32(m, node + 0x10u);
                float bty = m_ldf32(m, node + 0x14u);
                float btz = m_ldf32(m, node + 0x18u);
                float blen = arm_fsqrt_f32(c, ((btx * btx) + (bty * bty)) + (btz * btz));
                uint32_t par2 = m_ldp32(m, node + 0x20u);
                m_stf32(m, node + 0xa4u, m_ldf32(m, par2 + 0xa4u) + (dx * blen));
                m_stf32(m, node + 0xa8u, (dy * blen) + m_ldf32(m, par2 + 0xa8u));
                m_stf32(m, node + 0xacu, (dz * blen) + m_ldf32(m, par2 + 0xacu));
            }
            count = (int32_t)m_ld32(m, self + 0x98u);
        }
    }

    // ------------------------------------------------------------------------
    // Pass 4 (0x02f45e00..0x02f46370): Secondary bone rotations (+0xc4..0xdc)
    // ------------------------------------------------------------------------
    PhiveXf xf88 = world_xf;
    if ((int16_t)m_ld16(m, self + 0x78u) != -1) {
        int32_t b7a = (int32_t)(int16_t)m_ld16(m, self + 0x7au);
        if (b7a != -1) {
            uint32_t mp = phive_get_model_xf(m, skel, b7a);
            PhiveXf  mxf;
            xf_load(m, mp, &mxf);
            t18_xf_compose(&xf88, &world_xf, &mxf);
        }
    }

    ucount = m_ld32(m, self + 0x98u);
    if (ucount != 0u) {
        uint32_t arr      = m_ldp32(m, self + 0xa0u);
        uint32_t def_ptr  = m_ldp32(m, 0x042d5cb8u);
        float    eps_188  = m_ldf32(m, 0x039d6188u);
        float    neg_eps  = m_ldf32(m, 0x039d60f4u);

        for (uint32_t i = 0u; i < ucount; i++) {
            uint32_t node  = arr + i * 0xe0u;
            uint32_t child = m_ldp32(m, node + 0x28u);

            float bax = m_ldf32(m, def_ptr + 0u);
            float bay = m_ldf32(m, def_ptr + 4u);
            float baz = m_ldf32(m, def_ptr + 8u);
            float tx, ty, tz;

            if (child != 0u) {
                float cx = m_ldf32(m, child + 0x10u);
                float cy = m_ldf32(m, child + 0x14u);
                float cz = m_ldf32(m, child + 0x18u);
                tx = m_ldf32(m, child + 0xa4u);
                ty = m_ldf32(m, child + 0xa8u);
                tz = m_ldf32(m, child + 0xacu);
                float clen = arm_fsqrt_f32(c, ((cx * cx) + (cy * cy)) + (cz * cz));
                if (clen > 0.0f) {
                    float inv = 1.0f / clen;
                    bax = inv * cx;
                    bay = inv * cy;
                    baz = inv * cz;
                }
            } else {
                uint32_t par = m_ldp32(m, node + 0x20u);
                float nx = m_ldf32(m, node + 0xa4u);
                float ny = m_ldf32(m, node + 0xa8u);
                float nz = m_ldf32(m, node + 0xacu);
                tx = nx - (m_ldf32(m, par + 0xa4u) - nx);
                ty = ny - (m_ldf32(m, par + 0xa8u) - ny);
                tz = nz - (m_ldf32(m, par + 0xacu) - nz);
            }

            // 0x02f45f4c..0x02f46014: inv-rotate (t - node.pos_a4) by xf88.q
            float dx = tx - m_ldf32(m, node + 0xa4u);
            float dy = ty - m_ldf32(m, node + 0xa8u);
            float dz = tz - m_ldf32(m, node + 0xacu);

            float qx = xf88.qx, qy = xf88.qy, qz = xf88.qz, qw = xf88.qw;
            float r5  = ((dy * qz) - (qy * dz)) + (dx * qw);
            float r16 = (dy * qw) + ((dz * qx) - (dx * qz));
            float r17 = (dz * qw) + ((dx * qy) - (dy * qx));
            float r0  = ((dy * qy) + (dx * qx)) + (dz * qz);

            float l1 = (qx * r0) + (((qw * r5) + (qz * r16)) - (qy * r17));
            float l2 = (qy * r0) + ((qx * r17) + ((qw * r16) - (qz * r5)));
            float l0 = (qz * r0) + ((qw * r17) + ((qy * r5) - (qx * r16)));

            // 0x02f46018..0x02f460fc: inv-rotate (l1, l2, l0) by node->q00
            float nqx = m_ldf32(m, node + 0x00u), nqy = m_ldf32(m, node + 0x04u);
            float nqz = m_ldf32(m, node + 0x08u), nqw = m_ldf32(m, node + 0x0cu);
            float u5  = (nqw * l1) + ((nqz * l2) - (nqy * l0));
            float u16 = (nqw * l2) + ((nqx * l0) - (nqz * l1));
            float u17 = (nqw * l0) + ((nqy * l1) - (nqx * l2));
            float u0  = (nqz * l0) + ((nqy * l2) + (nqx * l1));

            float vx = (nqx * u0) + (((nqw * u5) + (nqz * u16)) - (nqy * u17));
            float vy = (nqy * u0) + ((nqx * u17) + ((nqw * u16) - (nqz * u5)));
            float vz = (nqz * u0) + ((nqw * u17) + ((nqy * u5) - (nqx * u16)));

            float vlen = arm_fsqrt_f32(c, (vz * vz) + ((vx * vx) + (vy * vy)));
            if (vlen > 0.0f) {
                float inv = 1.0f / vlen;
                vx = inv * vx;
                vy = inv * vy;
                vz = inv * vz;
            }

            // 0x02f460fc..0x02f46204: shortest-arc dq from bone_axis (bax,bay,baz) to (vx,vy,vz)
            float dp1 = (((bay * vy) + (bax * vx)) + (baz * vz)) + 1.0f;
            float __attribute__((aligned(16))) dq[4];
            if (dp1 > eps_188) {
                float cz = (bax * vy) - (bay * vx);
                float cy = (baz * vx) - (bax * vz);
                float cx = (bay * vz) - (baz * vy);
                float sr = arm_fsqrt_f32(c, dp1 + dp1);
                float inv = 1.0f / sr;
                dq[0] = cx * inv;
                dq[1] = cy * inv;
                dq[2] = cz * inv;
                dq[3] = sr * 0.5f;
            } else {
                if (bay > eps_188 || !(bay >= neg_eps)) {
                    float ratio = (bax * bax) / (bay * bay);
                    float inv_r = 1.0f / (ratio + 1.0f);
                    dq[0] = arm_fneg_f32(arm_fsqrt_f32(c, inv_r));
                    dq[1] = arm_fsqrt_f32(c, ratio * inv_r);
                    dq[2] = 0.0f;
                    dq[3] = 0.0f;
                } else {
                    dq[0] = 0.0f;
                    dq[1] = 1.0f;
                    dq[2] = 0.0f;
                    dq[3] = 0.0f;
                }
            }

            // 0x02f46204..0x02f46360: xf68_2, quat_mul(node->q00, dq), store +0xc4, compose+norm xf88
            PhiveXf xf_loc;
            if (m_ld64(m, node + 0x20u) != 0ull) {
                xf_load(m, node + 0x00u, &xf_loc);
            } else {
                xf_load(m, node + 0x88u, &xf_loc);
            }
            {
                float __attribute__((aligned(16))) nq[4] = { nqx, nqy, nqz, nqw };
                float __attribute__((aligned(16))) qo[4];
                t18_quat_mul(qo, nq, dq);
                xf_loc.qx = qo[0];
                xf_loc.qy = qo[1];
                xf_loc.qz = qo[2];
                xf_loc.qw = qo[3];
            }
            xf_store(m, node + 0xc4u, &xf_loc);
            t18_xf_compose(&xf88, &xf88, &xf_loc);

            float qlen = arm_fsqrt_f32(c, (((xf88.qw * xf88.qw) + (xf88.qx * xf88.qx)) +
                                           (xf88.qy * xf88.qy)) + (xf88.qz * xf88.qz));
            if (qlen > 0.0f) {
                float inv = 1.0f / qlen;
                xf88.qx = inv * xf88.qx;
                xf88.qy = inv * xf88.qy;
                xf88.qz = inv * xf88.qz;
                xf88.qw = inv * xf88.qw;
            }
        }
    }

    // ------------------------------------------------------------------------
    // Pass 5 (0x02f46374..0x02f46600): Blend factor + slerp writeback + vel blend
    // ------------------------------------------------------------------------
    uint32_t cfg   = m_ldp32(m, self + 0x28u);
    float    min_a = m_ldf32(m, cfg + 0x310u);
    float    max_a = m_ldf32(m, cfg + 0x330u);
    float    t_raw = (angle_sum - min_a) / (max_a - min_a);
    float    t_val = (t_raw < 0.0f) ? 0.0f : arm_fmin_one(t_raw);

    float cur_b = m_ldf32(m, self + 0x7cu);
    if (cur_b > t_val) {
        float frames = (float)(int32_t)m_ld32(m, cfg + 0x2f0u); // scvtf s3, s3
        float dec    = cur_b + (-1.0f / frames);
        t_val = (dec < t_val) ? t_val : dec;
    }
    m_stf32(m, self + 0x7cu, t_val);

    float weight;
    if (t_val >= 1.0f) {
        weight = 1.0f;
    } else if (!(t_val > 0.0f)) {
        weight = 0.0f;
    } else {
        float e = t18_fast_expf_0298b440(m, t_val * -7.0f);
        float w = 1.0f - e;
        weight  = (w < 0.0f) ? 0.0f : arm_fmin_one(w);
    }

    ucount = m_ld32(m, self + 0x98u);
    if (ucount != 0u) {
        uint32_t arr = m_ldp32(m, self + 0xa0u);
        PhiveXf  prev_world_xf;
        xf_load(m, self + 0x40u, &prev_world_xf);

        for (uint32_t i = 0u; i < ucount; i++) {
            uint32_t node = arr + i * 0xe0u;
            int16_t  h1c  = (int16_t)m_ld16(m, node + 0x1cu);
            int16_t  h1e  = (int16_t)m_ld16(m, node + 0x1eu);

            if (h1c != -1 && h1e != -1) {
                PhiveXf xa, xb, xout;
                xf_load(m, node + 0x88u, &xa);
                xf_load(m, node + 0xc4u, &xb);
                t18_xf_slerp_lerp(m, &xout, &xa, &xb, weight);
                phive_set_local_xf(m, skel, (int32_t)h1e, &xout);
            }

            float pos_new[3];
            if ((int16_t)m_ld16(m, node + 0x1cu) != -1 && (int16_t)m_ld16(m, node + 0x1eu) != -1) {
                uint32_t mp = phive_get_model_xf(m, skel, (int32_t)(int16_t)m_ld16(m, node + 0x1eu));
                t18_xf_vec3(pos_new, &world_xf,
                            m_ldf32(m, mp + 0x10u),
                            m_ldf32(m, mp + 0x14u),
                            m_ldf32(m, mp + 0x18u));
            } else {
                int32_t  pbidx = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, node + 0x20u) + 0x1eu);
                uint32_t mp    = phive_get_model_xf(m, skel, pbidx);
                PhiveXf  mxf;
                xf_load(m, mp, &mxf);
                uint32_t lp    = phive_get_local_xf(m, skel, pbidx);
                float    v38[3];
                t18_xf_vec3(v38, &mxf,
                            m_ldf32(m, lp + 0x10u),
                            m_ldf32(m, lp + 0x14u),
                            m_ldf32(m, lp + 0x18u));
                t18_xf_vec3(pos_new, &world_xf, v38[0], v38[1], v38[2]);
            }

            float v88[3], v38[3];
            t18_xf_vec3(v88, &world_xf,
                        m_ldf32(m, node + 0x40u),
                        m_ldf32(m, node + 0x44u),
                        m_ldf32(m, node + 0x48u));
            t18_xf_vec3(v38, &prev_world_xf,
                        m_ldf32(m, node + 0x5cu),
                        m_ldf32(m, node + 0x60u),
                        m_ldf32(m, node + 0x64u));

            float dvx   = v88[0] - v38[0];
            float dvy   = v88[1] - v38[1];
            float dvz   = v88[2] - v38[2];
            float blend = m_ldf32(m, self + 0x7cu);

            float old_vx = m_ldf32(m, node + 0xb0u);
            float old_vy = m_ldf32(m, node + 0xb4u);
            float old_vz = m_ldf32(m, node + 0xb8u);

            m_stf32(m, node + 0xb0u, dvx + (blend * (old_vx - dvx)));
            m_stf32(m, node + 0xb4u, dvy + (blend * (old_vy - dvy)));
            m_stf32(m, node + 0xb8u, dvz + (blend * (old_vz - dvz)));

            m_stf32(m, node + 0xa4u, pos_new[0]);
            m_stf32(m, node + 0xa8u, pos_new[1]);
            m_stf32(m, node + 0xacu, pos_new[2]);
        }
    }

    // 0x02f465bc: debug draw 0x02f46610 (only if [self+0x10] != 0 && (flags & 4) != 0)
    if (__builtin_expect(m_ld64(m, self + 0x10u) != 0ull &&
                         (m_ld16(m, self + 0x18u) & 4u) != 0u, 0)) {
        uint64_t saved_sp = c->sp;
        uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
        c->sp = (uint64_t)sp_va;
        xf_store(m, sp_va, &world_xf);
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)sp_va;
        t18_call(c, 0x02f46610ull, 0x02f465c8ull);
        c->sp = saved_sp;
    }

    // 0x02f465c8..0x02f46600: save world_xf -> [self + 0x40..0x58]
    xf_store(m, self + 0x40u, &world_xf);
}

// ============================================================================
// 2. 0x02f49150: Phive Skeleton Bone Constraint #2
//    Inlines 0x02f49c30 (148 insns) + 0x02f4bed0 (94-insn Hermite spline) +
//    0x02f57d60 (w3=1) + 0x02f59530 + 0x02f539c0 (aim quat) + native trig/sqrtf
// ============================================================================

// Inlined 0x02f4bed0: cubic Hermite spline evaluator (94-insn pure leaf).
static inline float t18_eval_hermite_02f4bed0(const uint8_t *m, uint32_t res, int32_t curve_idx, float x) {
    uint32_t cap  = m_ld32(m, res + 0x178u);
    uint32_t ptr  = m_ldp32(m, res + 0x180u);
    uint32_t desc = (cap > (uint32_t)curve_idx)
                        ? (ptr + (uint32_t)((int64_t)curve_idx * 0xa0LL))
                        : ptr;

    uint32_t keys = m_ldp32(m, desc + 0x98u);
    float    t0   = m_ldf32(m, keys + 0x18u);
    float    res_val;

    if (t0 >= x) {
        float d  = t0 - x;
        float v0 = m_ldf32(m, keys + 0x1cu);
        float s0 = m_ldf32(m, keys + 0x20u);
        res_val = v0 - (d * s0);
    } else {
        int32_t  n_keys = (int32_t)m_ld32(m, desc + 0x88u);
        uint32_t kcap   = m_ld32(m, desc + 0x90u);
        int32_t  last_i = n_keys - 1;
        uint32_t klast  = (kcap > (uint32_t)last_i)
                              ? (keys + (uint32_t)((int64_t)last_i * 0x28LL))
                              : keys;
        float t_last = m_ldf32(m, klast + 0x18u);
        if (t_last < x) {
            float d  = t_last - x;
            float vl = m_ldf32(m, klast + 0x1cu);
            float sl = m_ldf32(m, klast + 0x20u);
            res_val = vl - (d * sl);
        } else {
            res_val = 0.0f;
            if (n_keys >= 2) {
                for (int32_t k = 0; k + 1 < n_keys; k++) {
                    uint32_t next_i = (uint32_t)(k + 1);
                    uint32_t knext  = (next_i < kcap) ? (keys + next_i * 0x28u) : keys;
                    float    tk1    = m_ldf32(m, knext + 0x18u);
                    if (tk1 >= x) {
                        uint32_t kcur = (kcap > (uint32_t)k) ? (keys + (uint32_t)k * 0x28u) : keys;
                        float    tk0  = m_ldf32(m, kcur + 0x18u);
                        if (tk0 == tk1) {
                            res_val = m_ldf32(m, knext + 0x1cu);
                        } else {
                            float dt = tk1 - tk0;
                            float u  = (x - tk0) / dt;
                            float u2_2 = u * (u + u);       // 2*u^2
                            float u2_3 = u * (u * 3.0f);    // 3*u^2
                            float h00  = ((u * u2_2) - u2_3) + 1.0f;
                            float h01  = u2_3 + (u * (u * (u * -2.0f)));
                            float u2   = u * u;
                            float u3   = u * u2;
                            float h10  = dt * (u + (u3 - u2_2));
                            float h11  = dt * (u3 - u2);
                            float p0   = m_ldf32(m, kcur  + 0x1cu);
                            float m0   = m_ldf32(m, kcur  + 0x24u);
                            float p1   = m_ldf32(m, knext + 0x1cu);
                            float m1   = m_ldf32(m, knext + 0x20u);
                            res_val = (((h00 * p0) + (h01 * p1)) + (h10 * m0)) + (h11 * m1);
                        }
                        break;
                    }
                }
            }
        }
    }

    if ((f32_to_u32(res_val) & 0x7fffffffu) > 0x7f800000u) {
        return 0.0f;
    }
    return res_val;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Weak fallback overridden by strong hle_game_02f49e80 in game_hot_hle_t20_cloth2.c
__attribute__((weak)) void hle_game_02f49e80(Cpu *c) {
    t18_call(c, 0x02f49e80ull, 0x02f49cbcull);
}
// Weak fallback overridden by strong hle_game_02f4a1a0 in game_hot_hle_t38_phive_as.c
__attribute__((weak)) void hle_game_02f4a1a0(Cpu *c) {
    t18_call(c, 0x02f4a1a0ull, 0x02f49d9cull);
}
#endif

// Inlined 0x02f49c30 (148 insns): evaluate bone-driver curve value (with cache bit check).
static float t18_eval_driver_02f49c30(Cpu *c, uint32_t self, int32_t curve_idx) {
    const uint8_t *m   = c->mem;
    uint32_t res       = m_ldp32(m, self + 0x10u);
    uint32_t cap       = m_ld32(m, res + 0x178u);
    uint32_t ptr       = m_ldp32(m, res + 0x180u);
    uint32_t desc      = (cap > (uint32_t)curve_idx)
                             ? (ptr + (uint32_t)((int64_t)curve_idx * 0xa0LL))
                             : ptr;
    int32_t  drv_idx   = (int32_t)m_ld32(m, desc + 0x48u);
    uint32_t ch_type   = m_ld32(m, desc + 0x68u);

    if (ch_type > 5u) return 0.0f;

    uint32_t fcap = m_ld32(m, self + 0x50u);
    uint32_t fptr = m_ldp32(m, self + 0x58u);
    uint32_t fva  = (fcap > (uint32_t)drv_idx) ? (fptr + (uint32_t)drv_idx) : fptr;
    uint8_t  fb   = m_ld8(m, fva);

    static const uint64_t k_lr_lut[6] = {
        0x02f49cbcull, 0x02f49d08ull, 0x02f49d50ull,
        0x02f49d9cull, 0x02f49de8ull, 0x02f49e34ull
    };
    if (ch_type <= 2u) {
        if ((fb & 1u) == 0u) {
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)(uint32_t)drv_idx;
#ifndef GAME_HOT_HLE_STANDALONE
            (void)k_lr_lut;
            hle_game_02f49e80(c);
#else
            t18_call(c, 0x02f49e80ull, k_lr_lut[ch_type]);
#endif
            res = m_ldp32(m, self + 0x10u);
        }
    } else {
        if ((fb & 2u) == 0u) {
            c->x[0] = (uint64_t)self;
            c->x[1] = (uint64_t)(uint32_t)drv_idx;
#ifndef GAME_HOT_HLE_STANDALONE
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = k_lr_lut[ch_type];
                hle_game_02f4a1a0(c);
                c->x[30] = saved_lr;
            }
#else
            t18_call(c, 0x02f4a1a0ull, k_lr_lut[ch_type]);
#endif
            res = m_ldp32(m, self + 0x10u);
        }
    }

    static const uint8_t k_off_lut[6] = { 0x08u, 0x00u, 0x04u, 0x0cu, 0x10u, 0x14u };
    uint32_t ccap = m_ld32(m, self + 0x40u);
    uint32_t cptr = m_ldp32(m, self + 0x48u);
    uint32_t cva  = (ccap > (uint32_t)drv_idx)
                        ? (cptr + (uint32_t)((int64_t)drv_idx * 0x1cLL))
                        : cptr;
    float val = m_ldf32(m, cva + (uint32_t)k_off_lut[ch_type]);
    return t18_eval_hermite_02f4bed0(m, res, curve_idx, val);
}

// Exported 0x02f49c30 (148 insns): evaluate bone-driver curve value (0-ULP bit-exact).
ACNH_HOT void hle_game_02f49c30(Cpu *c) {
    float r = t18_eval_driver_02f49c30(c, (uint32_t)c->x[0], (int32_t)(uint32_t)c->x[1]);
    v_set_u32_zero_hi(c, 0u, f32_to_u32(r));
}

// Helper for the repeated 2-driver sum + clamp channel pattern in 0x02f49150 (×6 channels).
static __attribute__((noinline)) float t18_eval_channel_clamped(Cpu *c, uint32_t self, int32_t ch_idx) {
    const uint8_t *m = c->mem;
    uint32_t res = m_ldp32(m, self + 0x10u);
    uint32_t cap = m_ld32(m, res + 0x1f0u);
    uint32_t ptr = m_ldp32(m, res + 0x1f8u);
    uint32_t ch  = (cap > (uint32_t)ch_idx)
                       ? (ptr + (uint32_t)((int64_t)ch_idx * 0xb0LL))
                       : ptr;

    int32_t i0 = (int32_t)m_ld32(m, ch + 0x48u);
    int32_t i1 = (int32_t)m_ld32(m, ch + 0x68u);

    float sum = (i0 < 0) ? 0.0f : (t18_eval_driver_02f49c30(c, self, i0) + 0.0f);
    if (i1 >= 0) {
        sum = sum + t18_eval_driver_02f49c30(c, self, i1);
    }

    res = m_ldp32(m, self + 0x10u);
    cap = m_ld32(m, res + 0x1f0u);
    ptr = m_ldp32(m, res + 0x1f8u);
    ch  = (cap > (uint32_t)ch_idx)
              ? (ptr + (uint32_t)((int64_t)ch_idx * 0xb0LL))
              : ptr;
    float hi  = m_ldf32(m, ch + 0xa8u);
    float lo  = m_ldf32(m, ch + 0x88u);
    float tmp = (sum > hi) ? hi : sum;
    return (sum < lo) ? lo : tmp;
}

// Inlined 0x02f539c0: stereographic swing-direction builder (uses native tanf + sqrtf).
static int32_t t18_aim_vec_02f539c0(Cpu *c, float out_v[3], const float ang[2],
                                    uint32_t x20_va, uint32_t x22_va, uint32_t x21_va) {
    const uint8_t *m = c->mem;
    float t0 = tanf(ang[0] * 0.5f);
    float t1 = tanf(ang[1] * 0.5f);

    float lim    = m_ldf32(m, 0x039d5e58u); // 1e7f
    float abs_t0 = (t0 < 0.0f) ? arm_fneg_f32(t0) : t0;
    float abs_t1 = (t1 < 0.0f) ? arm_fneg_f32(t1) : t1;

    float vx, vy, vz;
    float a0x = m_ldf32(m, x20_va + 0u);
    float a0y = m_ldf32(m, x20_va + 4u);
    float a0z = m_ldf32(m, x20_va + 8u);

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
        float b0x = m_ldf32(m, x22_va + 0u);
        float b0y = m_ldf32(m, x22_va + 4u);
        float b0z = m_ldf32(m, x22_va + 8u);
        float c0x = m_ldf32(m, x21_va + 0u);
        float c0y = m_ldf32(m, x21_va + 4u);
        float c0z = m_ldf32(m, x21_va + 8u);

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
        return 0;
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
        return 0;
    }
    out_v[0] = vx;
    out_v[1] = vy;
    out_v[2] = vz;
    return 1;
}

// Inlined 0x02f59530: swing-twist aim quaternion builder (exact ARM64 op order).
static int32_t t18_aim_quat_02f59530(Cpu *c, float q_out[4], const float ang[3],
                                     uint32_t x20_va, uint32_t x22_va, uint32_t x21_va) {
    const uint8_t *m = c->mem;
    float aim[3];
    t18_aim_vec_02f539c0(c, aim, ang, x20_va, x22_va, x21_va);

    float s5 = m_ldf32(m, x20_va + 0u);
    float s2 = m_ldf32(m, x20_va + 4u);
    float s1 = m_ldf32(m, x20_va + 8u);
    float s7 = aim[0], s3 = aim[1], s4 = aim[2];

    float dp1 = ((((s2 * s3) + (s7 * s5)) + (s4 * s1)) + 1.0f);
    float eps = m_ldf32(m, 0x039d6188u);
    if (!(dp1 > eps)) {
        q_out[0] = 0.0f;
        q_out[1] = 0.0f;
        q_out[2] = 0.0f;
        q_out[3] = 1.0f;
        return 0;
    }

    float s8  = (s3 * s5) - (s2 * s7);
    float s9  = (s1 * s7) - (s4 * s5);
    float s10 = (s2 * s4) - (s1 * s3);

    float sr  = arm_fsqrt_f32(c, dp1 + dp1);
    float sw  = sr * 0.5f;
    float inv = 1.0f / sr;

    // sead sin/cos table lookup for twist angle ang[2] * 0.5 (0x02f595f4..0x02f5964c)
    float    idx_f = ang[2] * m_ldf32(m, 0x039d6184u); // rad * (2^31 / pi)
    int64_t  idx64 = arm_fcvtzs_i64(idx_f);
    uint32_t frac_u = ((uint32_t)idx64 >> 1) & 0x00ffffffu;
    uint32_t tab_i  = (uint32_t)(((uint64_t)idx64 >> 25) & 0x7full);
    float    frac   = (float)frac_u * m_ldf32(m, 0x039d5c7cu);
    uint32_t sc_tbl = m_ldp32(m, 0x042d1428u) + (tab_i << 4);
    float    sn     = m_ldf32(m, sc_tbl + 0x00u) + (m_ldf32(m, sc_tbl + 0x04u) * frac);
    float    cs     = m_ldf32(m, sc_tbl + 0x08u) + (m_ldf32(m, sc_tbl + 0x0cu) * frac);

    float t4  = m_ldf32(m, x20_va + 0u) * sn;
    float t5  = m_ldf32(m, x20_va + 4u) * sn;
    float t6  = m_ldf32(m, x20_va + 8u) * sn;
    float qx  = s10 * inv;
    float qy  = s9  * inv;
    float qz  = s8  * inv;

    float ow = (((sw * cs) - (qx * t4)) - (qy * t5)) - (qz * t6);
    float ox = ((qy * t6) + ((qx * cs) + (sw * t4))) - (qz * t5);
    float oy = (qz * t4) + ((qy * cs) + ((sw * t5) - (qx * t6)));
    float oz = (qz * cs) + (((qx * t5) + (sw * t6)) - (qy * t4));

    q_out[0] = ox;
    q_out[1] = oy;
    q_out[2] = oz;
    q_out[3] = ow;
    return 1;
}

ACNH_HOT void hle_game_02f49150(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t self      = (uint32_t)c->x[0];
    uint32_t desc      = (uint32_t)c->x[1];
    uint32_t flags_va  = (uint32_t)c->x[2];
    float    weight    = v_get_f32(c, 0u);

    // 0x02f4917c..0x02f491a8: target bone index lookup & guard
    int32_t  bmap_idx = (int32_t)m_ld32(m, desc + 0x48u);
    uint32_t bmap_cap = m_ld32(m, self + 0x20u);
    uint32_t bmap_ptr = m_ldp32(m, self + 0x28u);
    uint32_t pair_va  = (bmap_cap > (uint32_t)bmap_idx)
                            ? (bmap_ptr + (uint32_t)((int64_t)bmap_idx << 2))
                            : bmap_ptr;
    if ((int16_t)m_ld16(m, pair_va) == -1) return;
    int32_t target_bone = (int32_t)(int16_t)m_ld16(m, pair_va + 2u);
    if (target_bone == -1) return;

    // ------------------------------------------------------------------------
    // Block 1 (0x02f491c4..0x02f49560): Position Constraint (bit 2 of *flags_va)
    // ------------------------------------------------------------------------
    int32_t pos_idx = (int32_t)m_ld32(m, desc + 0x88u);
    if (pos_idx >= 0 && (m_ld8(m, flags_va) & 4u) != 0u) {
        uint32_t res  = m_ldp32(m, self + 0x10u);
        uint32_t cap  = m_ld32(m, res + 0x358u);
        uint32_t ptr  = m_ldp32(m, res + 0x360u);
        uint32_t pcon = (cap > (uint32_t)pos_idx)
                            ? (ptr + (uint32_t)((int64_t)pos_idx * 0x290LL))
                            : ptr;

        int32_t  space = (int32_t)m_ld32(m, pcon + 0xe8u);
        uint32_t skel  = m_ldp32(m, self + 8u);
        PhiveXf  xf;

        if (space == -2) {
            xf_load(m, phive_get_local_xf(m, skel, target_bone), &xf);
        } else if (space == -1) {
            xf_load(m, phive_get_model_xf(m, skel, target_bone), &xf);
        } else {
            uint32_t rcap = m_ld32(m, self + 0x20u);
            uint32_t rptr = m_ldp32(m, self + 0x28u);
            uint32_t rva  = (rcap > (uint32_t)space)
                                ? (rptr + (uint32_t)((int64_t)space << 2))
                                : rptr;
            if ((int16_t)m_ld16(m, rva) == -1) return;
            int32_t ref_bone = (int32_t)(int16_t)m_ld16(m, rva + 2u);
            if (ref_bone == -1) return;

            uint32_t mp_ref = phive_get_model_xf(m, skel, ref_bone);
            uint32_t mp_tgt = phive_get_model_xf(m, skel, target_bone);
            PhiveXf  xr, xt;
            xf_load(m, mp_ref, &xr);
            xf_load(m, mp_tgt, &xt);
            t18_xf_inv_compose(m, &xf, &xr, &xt);
        }

        float base_x = m_ldf32(m, pcon + 0x48u);
        float base_y = m_ldf32(m, pcon + 0x4cu);
        float base_z = m_ldf32(m, pcon + 0x50u);

        int32_t ch_x = (int32_t)m_ld32(m, pcon + 0x228u);
        float   dx   = (ch_x == -1) ? m_ldf32(m, pcon + 0x168u) : t18_eval_channel_clamped(c, self, ch_x);
        int32_t ch_y = (int32_t)m_ld32(m, pcon + 0x248u);
        float   dy   = (ch_y == -1) ? m_ldf32(m, pcon + 0x188u) : t18_eval_channel_clamped(c, self, ch_y);
        int32_t ch_z = (int32_t)m_ld32(m, pcon + 0x268u);
        float   dz   = (ch_z == -1) ? m_ldf32(m, pcon + 0x1a8u) : t18_eval_channel_clamped(c, self, ch_z);

        float px = dx + base_x;
        float py = dy + base_y;
        float pz = dz + base_z;
        if (weight == 1.0f) {
            xf.tx = px;
            xf.ty = py;
            xf.tz = pz;
        } else {
            xf.tx = xf.tx + ((px - xf.tx) * weight);
            xf.ty = xf.ty + ((py - xf.ty) * weight);
            xf.tz = xf.tz + ((pz - xf.tz) * weight);
        }

        skel = m_ldp32(m, self + 8u);
        int32_t tb = (int32_t)(int16_t)m_ld16(m, pair_va + 2u);
        if (space == -2) {
            phive_set_local_xf(m, skel, tb, &xf);
        } else {
            if (space != -1) {
                uint32_t rcap = m_ld32(m, self + 0x20u);
                uint32_t rptr = m_ldp32(m, self + 0x28u);
                uint32_t rva  = (rcap > (uint32_t)space)
                                    ? (rptr + (uint32_t)((int64_t)space << 2))
                                    : rptr;
                int32_t  ref_bone = (int32_t)(int16_t)m_ld16(m, rva + 2u);
                uint32_t mp_ref   = phive_get_model_xf(m, skel, ref_bone);
                PhiveXf  xr;
                xf_load(m, mp_ref, &xr);
                t18_xf_compose(&xf, &xr, &xf);
            }
            phive_set_model_xf_propagate(m, skel, tb, &xf);
        }
    }

    // ------------------------------------------------------------------------
    // Block 2 (0x02f49560..0x02f49b64): Rotation Constraint (bit 3 of *flags_va)
    // ------------------------------------------------------------------------
    int32_t rot_idx = (int32_t)m_ld32(m, desc + 0xc8u);
    if (rot_idx < 0 || (m_ld8(m, flags_va) & 8u) == 0u) return;

    uint32_t res  = m_ldp32(m, self + 0x10u);
    uint32_t cap  = m_ld32(m, res + 0x358u);
    uint32_t ptr  = m_ldp32(m, res + 0x360u);
    uint32_t rcon = (cap > (uint32_t)rot_idx)
                        ? (ptr + (uint32_t)((int64_t)rot_idx * 0x290LL))
                        : ptr;

    int32_t  space = (int32_t)m_ld32(m, rcon + 0xe8u);
    uint32_t skel  = m_ldp32(m, self + 8u);
    int32_t  tb    = (int32_t)(int16_t)m_ld16(m, pair_va + 2u);
    PhiveXf  xf;

    if (space == -2) {
        xf_load(m, phive_get_local_xf(m, skel, tb), &xf);
    } else if (space == -1) {
        xf_load(m, phive_get_model_xf(m, skel, tb), &xf);
    } else {
        uint32_t rcap = m_ld32(m, self + 0x20u);
        uint32_t rptr = m_ldp32(m, self + 0x28u);
        uint32_t rva  = (rcap > (uint32_t)space)
                            ? (rptr + (uint32_t)((int64_t)space << 2))
                            : rptr;
        if ((int16_t)m_ld16(m, rva) == -1) return;
        int32_t ref_bone = (int32_t)(int16_t)m_ld16(m, rva + 2u);
        if (ref_bone == -1) return;

        uint32_t mp_ref = phive_get_model_xf(m, skel, ref_bone);
        uint32_t mp_tgt = phive_get_model_xf(m, skel, tb);
        PhiveXf  xr, xt;
        xf_load(m, mp_ref, &xr);
        xf_load(m, mp_tgt, &xt);
        t18_xf_inv_compose(m, &xf, &xr, &xt);
    }

    // Channel order: +0x1c8 -> ang[2], +0x1e8 -> ang[0], +0x208 -> ang[1]
    float   ang[3];
    int32_t ch2 = (int32_t)m_ld32(m, rcon + 0x1c8u);
    ang[2] = (ch2 == -1) ? m_ldf32(m, rcon + 0x108u) : t18_eval_channel_clamped(c, self, ch2);
    int32_t ch0 = (int32_t)m_ld32(m, rcon + 0x1e8u);
    ang[0] = (ch0 == -1) ? m_ldf32(m, rcon + 0x128u) : t18_eval_channel_clamped(c, self, ch0);
    int32_t ch1 = (int32_t)m_ld32(m, rcon + 0x208u);
    ang[1] = (ch1 == -1) ? m_ldf32(m, rcon + 0x148u) : t18_eval_channel_clamped(c, self, ch1);

    float q_aim[4];
    if (t18_aim_quat_02f59530(c, q_aim, ang, rcon + 0x98u, rcon + 0xc0u, rcon + 0x280u)) {
        // 0x02f4985c..0x02f498f8: q_res = q_base70 * q_aim
        float bx = m_ldf32(m, rcon + 0x70u), by = m_ldf32(m, rcon + 0x74u);
        float bz = m_ldf32(m, rcon + 0x78u), bw = m_ldf32(m, rcon + 0x7cu);
        float ax = q_aim[0], ay = q_aim[1], az = q_aim[2], aw = q_aim[3];

        float qw = (((bw * aw) - (bx * ax)) - (by * ay)) - (bz * az);
        float qx = (((aw * bx) + (bw * ax)) + (by * az)) - (ay * bz);
        float qy = (ax * bz) + ((aw * by) + ((bw * ay) - (bx * az)));
        float qz = (aw * bz) + (((bx * ay) + (bw * az)) - (ax * by));

        float nlen = arm_fsqrt_f32(c, (qz * qz) + (((qw * qw) + (qx * qx)) + (qy * qy)));
        if (nlen > 0.0f) {
            float inv = 1.0f / nlen;
            qx = inv * qx;
            qy = inv * qy;
            qz = inv * qz;
            qw = inv * qw;
        }

        if (weight == 1.0f) {
            xf.qx = qx;
            xf.qy = qy;
            xf.qz = qz;
            xf.qw = qw;
        } else {
            float qa[4] = { xf.qx, xf.qy, xf.qz, xf.qw };
            float qb[4] = { qx, qy, qz, qw };
            float qo[4];
            t18_quat_slerp(m, qo, qa, qb, weight);
            xf.qx = qo[0];
            xf.qy = qo[1];
            xf.qz = qo[2];
            xf.qw = qo[3];
        }
    }

    skel = m_ldp32(m, self + 8u);
    tb   = (int32_t)(int16_t)m_ld16(m, pair_va + 2u);
    if (space == -2) {
        phive_set_local_xf(m, skel, tb, &xf);
    } else {
        if (space != -1) {
            uint32_t rcap = m_ld32(m, self + 0x20u);
            uint32_t rptr = m_ldp32(m, self + 0x28u);
            uint32_t rva  = (rcap > (uint32_t)space)
                                ? (rptr + (uint32_t)((int64_t)space << 2))
                                : rptr;
            int32_t  ref_bone = (int32_t)(int16_t)m_ld16(m, rva + 2u);
            uint32_t mp_ref   = phive_get_model_xf(m, skel, ref_bone);
            PhiveXf  xr;
            xf_load(m, mp_ref, &xr);
            t18_xf_compose(&xf, &xr, &xf);
        }
        phive_set_model_xf_propagate(m, skel, tb, &xf);
    }
}

// ============================================================================
// 3. 0x01c8e620: Actor 2D/3D Sight/Range Sensor
//    Inlines 0x017d6d40, 0x0101c780 -> 0x0101c520 -> 0x0298b400, and 0x0101c640
// ============================================================================

// Inlined 0x0298b400: sead::Mathf::atanIdx (15-insn LUT).
static __attribute__((noinline)) uint32_t t18_sead_atan_idx_0298b400(const uint8_t *m, float s0) {
    float    c128 = m_ldf32(m, 0x039d613cu); // 128.0f
    int32_t  idx  = arm_fcvtzs_i32(s0 * c128);
    uint32_t tbl  = m_ldp32(m, 0x04319678u);
    uint32_t ent  = tbl + (uint32_t)((int64_t)idx << 3);
    uint32_t base = m_ld32(m, ent + 0u);
    float    slp  = m_ldf32(m, ent + 4u);
    float    frac = (s0 * c128) - (float)idx;
    return base + arm_fcvtzu_u32(frac * slp);
}

// Inlined 0x0101c520: sead::Mathf::atan2Idx(s0=dx, s1=dz).
static uint32_t t18_atan2_idx_0101c520(const uint8_t *m, float s0, float s1) {
    if (s0 == 0.0f && s1 == 0.0f) return 0u;
    if (s1 >= 0.0f) {
        if (s0 < 0.0f) {
            float ns0 = arm_fneg_f32(s0);
            if (!(ns0 > s1)) { // b.ls -> ns0 <= s1 || NaN
                return (uint32_t)(-(int32_t)t18_sead_atan_idx_0298b400(m, ns0 / s1));
            }
            return t18_sead_atan_idx_0298b400(m, s1 / ns0) + 0xc0000000u;
        }
        if (s1 >= s0) {
            return t18_sead_atan_idx_0298b400(m, s0 / s1);
        }
        return 0x40000000u - t18_sead_atan_idx_0298b400(m, s1 / s0);
    } else {
        if (s0 < 0.0f) {
            if (!(s1 > s0)) { // b.ls -> s1 <= s0 || NaN
                return t18_sead_atan_idx_0298b400(m, s0 / s1) ^ 0x80000000u;
            }
            return 0xc0000000u - t18_sead_atan_idx_0298b400(m, s1 / s0);
        }
        float ns1 = arm_fneg_f32(s1);
        if (ns1 >= s0) {
            return 0x80000000u - t18_sead_atan_idx_0298b400(m, s0 / ns1);
        }
        return t18_sead_atan_idx_0298b400(m, ns1 / s0) + 0x40000000u;
    }
}

// Inlined 0x0101c640: shortest unsigned angle difference in [0, 0x80000000].
ACNH_ALWAYS_INLINE uint32_t t18_angle_diff_0101c640(uint32_t a, uint32_t b) {
    if (a == b) return 0u;
    uint32_t d = (b < a) ? (a - b) : (b - a);
    if (d >= 0x80000001u) d = (uint32_t)(-(int32_t)d);
    return d;
}

ACNH_HOT void hle_game_01c8e620(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t self   = (uint32_t)c->x[0];
    uint64_t tgt64  = c->x[1];
    uint32_t tgt    = (uint32_t)tgt64;
    uint32_t out_va = (uint32_t)c->x[2];

    uint32_t sub = m_ldp32(m, self + 8u);
    uint32_t p48 = m_ldp32(m, sub + 0x48u);
    if (p48 == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t x22 = m_ldp32(m, p48 + 0x68u);
    if (x22 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    // Inlined 0x017d6d40(sub, w1=0xa, w2=1): offset = 0xc20 + 0xa * 0xc = 0xc98
    float ox = m_ldf32(m, sub + 0xc98u) * m_ldf32(m, x22 + 0x2a0u);
    float oy = m_ldf32(m, sub + 0xc9cu) * m_ldf32(m, x22 + 0x2a4u);
    float oz = m_ldf32(m, sub + 0xca0u) * m_ldf32(m, x22 + 0x2a8u);

    float pos_x = ox + m_ldf32(m, x22 + 0x278u);
    float pos_y = oy + m_ldf32(m, x22 + 0x27cu);
    float pos_z = oz + m_ldf32(m, x22 + 0x280u);

    float tgt_x = m_ldf32(m, tgt + 0u);
    float tgt_y = m_ldf32(m, tgt + 4u);
    float tgt_z = m_ldf32(m, tgt + 8u);

    float dx   = tgt_x - pos_x;
    float dz   = tgt_z - pos_z;
    float dist = arm_fsqrt_f32(c, (dx * dx) + (dz * dz));

    if (out_va != 0u) {
        m_stf32(m, out_va, dist);
    }

    // 2 virtual checks on (self + 0x2a0)
    uint32_t obj2a0 = self + 0x2a0u;
    uint64_t vfn1   = m_ld64(m, m_ldp32(m, obj2a0) + 0x10u);
    c->x[0] = (uint64_t)obj2a0;
    t18_call(c, vfn1, 0x01c8e6d4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t vfn2 = m_ld64(m, m_ldp32(m, obj2a0));
        c->x[0] = (uint64_t)obj2a0;
        c->x[1] = tgt64;
        t18_call(c, vfn2, 0x01c8e6ecull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = 0ull;
            return;
        }
    }

    // Range & Y-band check: dist < [self+0x29c] && -15.0f <= (tgt_y - pos_y) <= 40.0f
    float max_r = m_ldf32(m, self + 0x29cu);
    float dy    = tgt_y - pos_y;
    if (!(dist < max_r) || !(dy >= -15.0f)) {
        c->x[0] = 0ull;
        return;
    }
    float max_y = m_ldf32(m, 0x039d6324u); // 40.0f
    if (!(dy <= max_y)) {
        c->x[0] = 0ull;
        return;
    }

    // Inlined 0x0101c780 + 0x0101c640: angular cone check (re-read tgt x/z in case vcall mutated)
    float adx = m_ldf32(m, tgt + 0u) - pos_x;
    float adz = m_ldf32(m, tgt + 8u) - pos_z;
    uint32_t ang  = t18_atan2_idx_0101c520(m, adx, adz);
    uint32_t yaw  = m_ld32(m, x22 + 0x2b4u);
    uint32_t diff = t18_angle_diff_0101c640(ang, yaw);
    uint32_t cone = m_ld32(m, self + 0x298u);
    c->x[0] = (diff < cone) ? 1ull : 0ull;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t18_phive_table[] = {
    { 0x02f449b0u, hle_game_02f449b0, "game_02f449b0_phive_chain_spring_solver" },
    { 0x02f49150u, hle_game_02f49150, "game_02f49150_phive_bone_constraint_2" },
    { 0x02f49c30u, hle_game_02f49c30, "game_02f49c30_phive_eval_driver_curve" },
    { 0x01c8e620u, hle_game_01c8e620, "game_01c8e620_actor_sight_sensor" },
};

const uint32_t g_game_hot_hle_t18_phive_count = (uint32_t)(
    sizeof(g_game_hot_hle_t18_phive_table) / sizeof(g_game_hot_hle_t18_phive_table[0]));

const GameHotHleEntry *game_hot_hle_t18_phive_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t18_phive_count;
    }
    return g_game_hot_hle_t18_phive_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t18_phive_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t18_phive_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t18_phive_table[i].guest_pc,
                     g_game_hot_hle_t18_phive_table[i].fn,
                     g_game_hot_hle_t18_phive_table[i].name);
    }
}
#endif
