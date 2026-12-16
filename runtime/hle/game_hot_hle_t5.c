// Native C HLE implementations of Tier-5 ACNH v1.0.0 heavy-compute gameplay hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla/fmls instructions explicitly use fmaf() (and Espresso PPC750CL Paired Singles on __WIIU__).
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t5.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "rt.h"
// Wave O Eng 5: direct weak fallbacks for t40_render_jq.c VFX HLEs (0 undef weak relocs)
__attribute__((weak)) void hle_game_028dfc50(Cpu *c) {
    c->pc = 0x028dfc50ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_028d75e0(Cpu *c) {
    c->pc = 0x028d75e0ull;
    rt_dispatch(c);
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe & ARM64-exact scalar helpers (32-bit compact guest VA)
// ============================================================================

static inline uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
static inline uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
static inline uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
static inline uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64_off(m, a); }
static inline uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32_off(m, a); }
static inline float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }

static inline void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
static inline void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
static inline void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
static inline void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

static inline uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static inline float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static inline void m_ld_f4(const uint8_t *m, uint32_t a, float out[4]) {
    out[0] = m_ldf32(m, a + 0u);
    out[1] = m_ldf32(m, a + 4u);
    out[2] = m_ldf32(m, a + 8u);
    out[3] = m_ldf32(m, a + 12u);
}

static inline void m_st_f4(uint8_t *m, uint32_t a, const float v[4]) {
    m_stf32(m, a + 0u,  v[0]);
    m_stf32(m, a + 4u,  v[1]);
    m_stf32(m, a + 8u,  v[2]);
    m_stf32(m, a + 12u, v[3]);
}

static inline void m_copy_u64s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        m_st64(m, dst + (i << 3), m_ld64(m, src + (i << 3)));
    }
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 floor idiom: fcvtzs -> scvtf -> subtract 1 if (x != (float)i && x < 0.0f)
static inline int32_t arm_floor_f32_i32(float x) {
    int32_t  i  = arm_fcvtzs_f32(x);
    float    fi = (float)i;
    uint32_t adj = ((x != fi) && (x < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)i - adj);
}

// Exact AArch64 FMAX (propagates NaN, +0.0 > -0.0)
static inline float arm_fmax_f32(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a > b) return a;
    if (b > a) return b;
    return (f32_to_u32(a) == 0u) ? a : b;
}

// Exact AArch64 FMIN (propagates NaN, -0.0 < +0.0)
static inline float arm_fmin_f32(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a < b) return a;
    if (b < a) return b;
    return (f32_to_u32(a) == 0x80000000u) ? a : b;
}

static inline float arm_sqrtf_fallback(Cpu *c, float x) {
    float r = sqrtf(x);
    if (isnan(r)) {
        v_set32(&c->v[0], f32_to_u32(x));
        guest_call(c, 0x0320e570ull); // sqrtf PLT
        r = v_getf32(&c->v[0], 0);
    }
    return r;
}

// Exact AArch64 FRECPE (float32, RN default) + FRECPS (2.0 - a*b with inf*0 -> 2.0)
static const uint8_t t5_recip_tab[256] = {
    255, 253, 251, 249, 247, 245, 243, 241, 240, 238, 236, 234, 232, 230, 229, 227,
    225, 223, 221, 220, 218, 216, 215, 213, 211, 210, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 194, 192, 191, 189, 188, 186, 185, 183, 182, 180, 179, 177, 176,
    174, 173, 172, 170, 169, 167, 166, 165, 163, 162, 161, 159, 158, 157, 156, 154,
    153, 152, 150, 149, 148, 147, 145, 144, 143, 142, 141, 139, 138, 137, 136, 135,
    134, 132, 131, 130, 129, 128, 127, 126, 124, 123, 122, 121, 120, 119, 118, 117,
    116, 115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101,
    100, 99, 98, 97, 96, 95, 94, 93, 92, 91, 90, 89, 88, 88, 87, 86,
    85, 84, 83, 82, 81, 81, 80, 79, 78, 77, 76, 75, 75, 74, 73, 72,
    71, 70, 70, 69, 68, 67, 66, 66, 65, 64, 63, 63, 62, 61, 60, 59,
    59, 58, 57, 56, 56, 55, 54, 53, 53, 52, 51, 51, 50, 49, 48, 48,
    47, 46, 46, 45, 44, 44, 43, 42, 42, 41, 40, 40, 39, 38, 38, 37,
    36, 36, 35, 34, 34, 33, 32, 32, 31, 30, 30, 29, 29, 28, 27, 27,
    26, 26, 25, 24, 24, 23, 23, 22, 21, 21, 20, 20, 19, 18, 18, 17,
    17, 16, 16, 15, 15, 14, 13, 13, 12, 12, 11, 11, 10, 10, 9, 9,
    8, 7, 7, 6, 6, 5, 5, 4, 4, 3, 3, 2, 2, 1, 1, 0,
};

static inline float arm_frecpe_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u); // NaN -> quiet NaN
    if (mag == 0x7f800000u) return u32_to_f32(s);              // Inf -> signed 0
    if (mag == 0u) return u32_to_f32(s | 0x7f800000u);         // 0 -> signed Inf
    if (mag < (1u << 21)) return u32_to_f32(s | 0x7f800000u);  // overflow to Inf (RN)
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        if (!(frac >> 22)) { e = -1; frac = (frac << 2) & 0x7fffffu; }
        else               {         frac = (frac << 1) & 0x7fffffu; }
    }
    int32_t  re  = 253 - e;
    uint32_t est = (uint32_t)t5_recip_tab[frac >> 15];
    uint32_t f   = est << 15;
    if (re == 0)       { f = (f >> 1) | (1u << 22); }
    else if (re == -1) { f = (f >> 2) | (1u << 21); re = 0; }
    return u32_to_f32(s | ((uint32_t)re << 23) | f);
}

static inline float arm_frecps_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 2.0f;
    }
    return fmaf(-a, b, 2.0f);
}

// ============================================================================
// 4-lane float32 SIMD helpers (Espresso PPC750CL Paired Singles on __WIIU__)
// ============================================================================

typedef float __attribute__((aligned(8))) Vec4f[4];

static inline void v4_mul_s(float r[4], const float a[4], float s) {
#ifdef __WIIU__
    double va0, va1, vr0, vr1;
    __asm__ volatile(
        "psq_l    %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l    %[va1], 8(%[a]), 0, 0\n\t"
        "ps_muls0 %[vr0], %[va0], %[s]\n\t"
        "ps_muls0 %[vr1], %[va1], %[s]\n\t"
        "psq_st   %[vr0], 0(%[r]), 0, 0\n\t"
        "psq_st   %[vr1], 8(%[r]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vr0] "=&f"(vr0), [vr1] "=&f"(vr1),
          "=m"(*(float (*)[4])r)
        : [a] "b"(a), [s] "f"(s), [r] "b"(r), "m"(*(const float (*)[4])a));
#else
    r[0] = a[0] * s;
    r[1] = a[1] * s;
    r[2] = a[2] * s;
    r[3] = a[3] * s;
#endif
}

static inline void v4_mla_s(float acc[4], const float a[4], float s) {
#ifdef __WIIU__
    double va0, va1, vc0, vc1, vr0, vr1;
    __asm__ volatile(
        "psq_l     %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l     %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l     %[vc0], 0(%[acc]), 0, 0\n\t"
        "psq_l     %[vc1], 8(%[acc]), 0, 0\n\t"
        "ps_madds0 %[vr0], %[va0], %[s], %[vc0]\n\t"
        "ps_madds0 %[vr1], %[va1], %[s], %[vc1]\n\t"
        "psq_st    %[vr0], 0(%[acc]), 0, 0\n\t"
        "psq_st    %[vr1], 8(%[acc]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vc0] "=&f"(vc0), [vc1] "=&f"(vc1),
          [vr0] "=&f"(vr0), [vr1] "=&f"(vr1), "+m"(*(float (*)[4])acc)
        : [a] "b"(a), [s] "f"(s), [acc] "b"(acc), "m"(*(const float (*)[4])a));
#else
    acc[0] = fmaf(a[0], s, acc[0]);
    acc[1] = fmaf(a[1], s, acc[1]);
    acc[2] = fmaf(a[2], s, acc[2]);
    acc[3] = fmaf(a[3], s, acc[3]);
#endif
}

static inline void v4_add(float r[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vr0, vr1;
    __asm__ volatile(
        "psq_l  %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l  %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l  %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l  %[vb1], 8(%[b]), 0, 0\n\t"
        "ps_add %[vr0], %[va0], %[vb0]\n\t"
        "ps_add %[vr1], %[va1], %[vb1]\n\t"
        "psq_st %[vr0], 0(%[r]), 0, 0\n\t"
        "psq_st %[vr1], 8(%[r]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vb0] "=&f"(vb0), [vb1] "=&f"(vb1),
          [vr0] "=&f"(vr0), [vr1] "=&f"(vr1), "=m"(*(float (*)[4])r)
        : [a] "b"(a), [b] "b"(b), [r] "b"(r),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    r[0] = a[0] + b[0];
    r[1] = a[1] + b[1];
    r[2] = a[2] + b[2];
    r[3] = a[3] + b[3];
#endif
}

static inline void v4_mul(float r[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vr0, vr1;
    __asm__ volatile(
        "psq_l  %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l  %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l  %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l  %[vb1], 8(%[b]), 0, 0\n\t"
        "ps_mul %[vr0], %[va0], %[vb0]\n\t"
        "ps_mul %[vr1], %[va1], %[vb1]\n\t"
        "psq_st %[vr0], 0(%[r]), 0, 0\n\t"
        "psq_st %[vr1], 8(%[r]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vb0] "=&f"(vb0), [vb1] "=&f"(vb1),
          [vr0] "=&f"(vr0), [vr1] "=&f"(vr1), "=m"(*(float (*)[4])r)
        : [a] "b"(a), [b] "b"(b), [r] "b"(r),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    r[0] = a[0] * b[0];
    r[1] = a[1] * b[1];
    r[2] = a[2] * b[2];
    r[3] = a[3] * b[3];
#endif
}

static inline void v4_mla(float acc[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vc0, vc1, vr0, vr1;
    __asm__ volatile(
        "psq_l   %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l   %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l   %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l   %[vb1], 8(%[b]), 0, 0\n\t"
        "psq_l   %[vc0], 0(%[acc]), 0, 0\n\t"
        "psq_l   %[vc1], 8(%[acc]), 0, 0\n\t"
        "ps_madd %[vr0], %[va0], %[vb0], %[vc0]\n\t"
        "ps_madd %[vr1], %[va1], %[vb1], %[vc1]\n\t"
        "psq_st  %[vr0], 0(%[acc]), 0, 0\n\t"
        "psq_st  %[vr1], 8(%[acc]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vb0] "=&f"(vb0), [vb1] "=&f"(vb1),
          [vc0] "=&f"(vc0), [vc1] "=&f"(vc1), [vr0] "=&f"(vr0), [vr1] "=&f"(vr1),
          "+m"(*(float (*)[4])acc)
        : [a] "b"(a), [b] "b"(b), [acc] "b"(acc),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    acc[0] = fmaf(a[0], b[0], acc[0]);
    acc[1] = fmaf(a[1], b[1], acc[1]);
    acc[2] = fmaf(a[2], b[2], acc[2]);
    acc[3] = fmaf(a[3], b[3], acc[3]);
#endif
}

static inline void v4_mls(float acc[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vc0, vc1, vr0, vr1;
    __asm__ volatile(
        "psq_l   %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l   %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l   %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l   %[vb1], 8(%[b]), 0, 0\n\t"
        "psq_l   %[vc0], 0(%[acc]), 0, 0\n\t"
        "psq_l   %[vc1], 8(%[acc]), 0, 0\n\t"
        "ps_neg  %[va0], %[va0]\n\t"
        "ps_neg  %[va1], %[va1]\n\t"
        "ps_madd %[vr0], %[va0], %[vb0], %[vc0]\n\t"
        "ps_madd %[vr1], %[va1], %[vb1], %[vc1]\n\t"
        "psq_st  %[vr0], 0(%[acc]), 0, 0\n\t"
        "psq_st  %[vr1], 8(%[acc]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vb0] "=&f"(vb0), [vb1] "=&f"(vb1),
          [vc0] "=&f"(vc0), [vc1] "=&f"(vc1), [vr0] "=&f"(vr0), [vr1] "=&f"(vr1),
          "+m"(*(float (*)[4])acc)
        : [a] "b"(a), [b] "b"(b), [acc] "b"(acc),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    acc[0] = fmaf(-a[0], b[0], acc[0]);
    acc[1] = fmaf(-a[1], b[1], acc[1]);
    acc[2] = fmaf(-a[2], b[2], acc[2]);
    acc[3] = fmaf(-a[3], b[3], acc[3]);
#endif
}

// Multiply 4x4 column-major matrix (c0..c3) by vector v: c0*v[0] + c1*v[1] + c2*v[2] + c3*v[3]
static inline void v4_mat4_vec(float out[4], const float c0[4], const float c1[4],
                               const float c2[4], const float c3[4], const float v[4]) {
    v4_mul_s(out, c0, v[0]);
    v4_mla_s(out, c1, v[1]);
    v4_mla_s(out, c2, v[2]);
    v4_mla_s(out, c3, v[3]);
}

// ============================================================================
// 1. 0x02963080 (#6 hottest): g3d::SkeletonObj::CalculateMtxBlock (102 insns)
// ============================================================================

ACNH_HOT void hle_game_02963080(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  w20 = (int32_t)c->x[1];

    if (m_ld64(m, x19 + 0x48u) == 0ull) return;

    uint32_t res = m_ldp32(m, x19);
    uint32_t x21 = m_ldp32(m, res + 0x18u);
    uint32_t x22 = m_ldp32(m, res + 0x20u);

    int64_t  buf_off = (int64_t)w20 * 0x48LL;
    uint32_t buf_obj = m_ldp32(m, x19 + 0x40u) + (uint32_t)buf_off;

    // Inlined 0x028fa070: nvnBufferMap via global ptr @ 0x04317b10
    uint64_t map_fn = m_ld64(m, m_ldp32(m, 0x04317b10u));
    c->x[0] = m_ld64(m, buf_obj + 8u);
    guest_call(c, map_fn);
    uint32_t dst_base = (uint32_t)c->x[0];

    res = m_ldp32(m, x19);
    uint32_t smooth_cnt = m_ld16(m, res + 0x3au);
    uint32_t done_cnt   = 0u;
    uint32_t w11        = 0u;

    if (smooth_cnt != 0u) {
        uint32_t dst = dst_base;
        uint32_t inv = x22;
        for (uint32_t i = 0u; i < smooth_cnt; i++, dst += 0x30u, inv += 0x30u) {
            int32_t  bidx = (int32_t)(int16_t)m_ld16(m, x21 + (i << 1));
            uint32_t wm   = m_ldp32(m, x19 + 0x20u) + (uint32_t)(bidx << 6);

            Vec4f q0, q1, q2, q3, q4, q5, q6;
            m_ld_f4(m, inv + 0x00u, q0);
            m_ld_f4(m, inv + 0x10u, q1);
            m_ld_f4(m, inv + 0x20u, q2);
            m_ld_f4(m, wm  + 0x00u, q3);
            m_ld_f4(m, wm  + 0x10u, q4);
            m_ld_f4(m, wm  + 0x20u, q5);
            m_ld_f4(m, wm  + 0x30u, q6);

            Vec4f v7, v16, v17, v0;
            v4_mul_s(v7,  q3, q0[0]); v4_mla_s(v7,  q4, q1[0]); v4_mla_s(v7,  q5, q2[0]);
            v4_mul_s(v16, q3, q0[1]); v4_mla_s(v16, q4, q1[1]); v4_mla_s(v16, q5, q2[1]);
            v4_mul_s(v17, q3, q0[2]); v4_mla_s(v17, q4, q1[2]); v4_mla_s(v17, q5, q2[2]);
            v4_mul_s(v0,  q3, q0[3]); v4_mla_s(v0,  q4, q1[3]); v4_mla_s(v0,  q5, q2[3]);
            v4_add(v0, q6, v0);

            // Transpose 4x3 (rows 0..2 of cols v7, v16, v17, v0)
            m_stf32(m, dst + 0x00u, v7[0]);  m_stf32(m, dst + 0x04u, v16[0]); m_stf32(m, dst + 0x08u, v17[0]); m_stf32(m, dst + 0x0cu, v0[0]);
            m_stf32(m, dst + 0x10u, v7[1]);  m_stf32(m, dst + 0x14u, v16[1]); m_stf32(m, dst + 0x18u, v17[1]); m_stf32(m, dst + 0x1cu, v0[1]);
            m_stf32(m, dst + 0x20u, v7[2]);  m_stf32(m, dst + 0x24u, v16[2]); m_stf32(m, dst + 0x28u, v17[2]); m_stf32(m, dst + 0x2cu, v0[2]);
        }
        done_cnt = smooth_cnt;
        res      = m_ldp32(m, x19);
        w11      = m_ld16(m, res + 0x3au);
    }

    uint32_t rigid_cnt = m_ld16(m, res + 0x3cu);
    uint32_t total     = w11 + rigid_cnt;
    if (done_cnt < total) {
        uint32_t dst = dst_base + done_cnt * 0x30u;
        for (uint32_t i = done_cnt; i < total; i++, dst += 0x30u) {
            int32_t  bidx = (int32_t)(int16_t)m_ld16(m, x21 + (i << 1));
            uint32_t wm   = m_ldp32(m, x19 + 0x20u) + (uint32_t)(bidx << 6);

            uint32_t r0c0 = m_ld32(m, wm + 0x00u), r1c0 = m_ld32(m, wm + 0x04u), r2c0 = m_ld32(m, wm + 0x08u);
            uint32_t r0c1 = m_ld32(m, wm + 0x10u), r1c1 = m_ld32(m, wm + 0x14u), r2c1 = m_ld32(m, wm + 0x18u);
            uint32_t r0c2 = m_ld32(m, wm + 0x20u), r1c2 = m_ld32(m, wm + 0x24u), r2c2 = m_ld32(m, wm + 0x28u);
            uint32_t r0c3 = m_ld32(m, wm + 0x30u), r1c3 = m_ld32(m, wm + 0x34u), r2c3 = m_ld32(m, wm + 0x38u);

            m_st32(m, dst + 0x00u, r0c0); m_st32(m, dst + 0x04u, r0c1); m_st32(m, dst + 0x08u, r0c2); m_st32(m, dst + 0x0cu, r0c3);
            m_st32(m, dst + 0x10u, r1c0); m_st32(m, dst + 0x14u, r1c1); m_st32(m, dst + 0x18u, r1c2); m_st32(m, dst + 0x1cu, r1c3);
            m_st32(m, dst + 0x20u, r2c0); m_st32(m, dst + 0x24u, r2c1); m_st32(m, dst + 0x28u, r2c2); m_st32(m, dst + 0x2cu, r2c3);
        }
    }

    // Inlined 0x028fa0a0: nvnBufferFlushMappedRange (conditional on flag bit 1)
    uint32_t buf_arr  = m_ldp32(m, x19 + 0x40u);
    uint64_t flush_sz = m_ld64(m, x19 + 0x48u);
    uint32_t buf_end  = buf_arr + (uint32_t)buf_off;
    if ((m_ld8(m, buf_end + 1u) & 2u) != 0u) {
        uint64_t flush_fn = m_ld64(m, m_ldp32(m, 0x04317b18u));
        c->x[0] = m_ld64(m, buf_end + 8u);
        c->x[1] = 0ull;
        c->x[2] = flush_sz;
        guest_call(c, flush_fn);
    }
    // Tail call 0x028fa090 is a single `ret` (no-op).
}

// ============================================================================
// 2. 0x02aa72f0 (#40): Occlusion polygon plane clipper (pure leaf!)
//    Inlines 0x029aa3b0 (43 insns, pure leaf line-segment-vs-plane intersection).
// ============================================================================

static inline uint32_t helper_029aa3b0_seg_plane(
    float a0, float a1, float a2,
    float b0, float b1, float b2,
    float nx, float ny, float nz, float d,
    float *out_t)
{
    float dx  = b0 - a0;
    float dy  = b1 - a1;
    float dz  = b2 - a2;

    float num = (((a0 * nx) + (a1 * ny)) + (a2 * nz)) - d;
    float den = ((dx * nx) + (dy * ny)) + (dz * nz);

    if (den == 0.0f) {
        if (num == 0.0f) {
            *out_t = 0.0f;
            return 3u;
        }
        return 0u;
    }

    float t = (-num) / den;
    if (t >= 0.0f && t <= 1.0f) {
        *out_t = t;
        return 1u;
    }
    return 0u;
}

static inline void helper_poly_push_vec3(uint8_t *m, uint32_t poly, float x, float y, float z) {
    int32_t  idx  = (int32_t)m_ld32(m, poly + 0x10u);
    uint32_t cap  = m_ld32(m, poly);
    uint32_t base = m_ldp32(m, poly + 8u);
    m_st32(m, poly + 0x10u, (uint32_t)(idx + 1));
    uint32_t dst  = (cap > (uint32_t)idx) ? (base + (uint32_t)((int64_t)idx * 12LL)) : base;
    m_stf32(m, dst + 0u, x);
    m_stf32(m, dst + 4u, y);
    m_stf32(m, dst + 8u, z);
}

ACNH_HOT void hle_game_02aa72f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[1]; // out_poly
    uint32_t x21 = (uint32_t)c->x[2]; // out_isect
    uint32_t x20 = (uint32_t)c->x[3]; // in_poly
    uint32_t x19 = (uint32_t)c->x[4]; // plane

    int32_t cnt = (int32_t)m_ld32(m, x20 + 0x10u);
    if (cnt < 1) return;

    uint32_t in_ptr = m_ldp32(m, x20 + 8u);
    float nx = m_ldf32(m, x19 + 0u);
    float ny = m_ldf32(m, x19 + 4u);
    float nz = m_ldf32(m, x19 + 8u);
    float pd = m_ldf32(m, x19 + 12u);

    float v0x = m_ldf32(m, in_ptr + 0u);
    float v0y = m_ldf32(m, in_ptr + 4u);
    float v0z = m_ldf32(m, in_ptr + 8u);
    float s0  = (((nx * v0x) + (ny * v0y)) + (nz * v0z)) - pd;

    uint32_t x23 = 0u;
    int64_t  x25 = 1;
    for (;;) {
        int32_t  w25  = (int32_t)x25;
        int32_t  q    = w25 / cnt;
        uint32_t rem  = (uint32_t)(w25 - q * cnt);
        uint32_t cap  = m_ld32(m, x20);
        uint32_t p_pr = ((uint64_t)(x25 - 1) < (uint64_t)cap) ? (in_ptr + x23) : in_ptr;
        uint32_t p_cu = (cap > rem) ? (in_ptr + rem * 12u) : in_ptr;

        float cx = m_ldf32(m, p_cu + 0u);
        float cy = m_ldf32(m, p_cu + 4u);
        float cz = m_ldf32(m, p_cu + 8u);
        float s8 = (((nx * cx) + (ny * cy)) + (nz * cz)) - pd;

        int push_curr = 0;
        if (s0 > 0.0f && s8 > 0.0f) {
            // Both outside
        } else if (s0 <= 0.0f && s8 <= 0.0f) {
            // Both inside
            push_curr = 1;
        } else if (s0 > 0.0f && s8 <= 0.0f) {
            // Entering plane
            float ax = m_ldf32(m, p_pr + 0u);
            float ay = m_ldf32(m, p_pr + 4u);
            float az = m_ldf32(m, p_pr + 8u);
            float t  = 0.0f;
            if (helper_029aa3b0_seg_plane(ax, ay, az, cx, cy, cz, nx, ny, nz, pd, &t) == 1u) {
                float bx = m_ldf32(m, p_cu + 0u);
                float by = m_ldf32(m, p_cu + 4u);
                float bz = m_ldf32(m, p_cu + 8u);
                float pa = m_ldf32(m, p_pr + 0u);
                float pb = m_ldf32(m, p_pr + 4u);
                float pc = m_ldf32(m, p_pr + 8u);
                float ix = pa + ((bx - pa) * t);
                float iy = pb + ((by - pb) * t);
                float iz = pc + ((bz - pc) * t);
                helper_poly_push_vec3(m, x22, ix, iy, iz);
                helper_poly_push_vec3(m, x21, ix, iy, iz);
            }
            push_curr = 1;
        } else if (s0 <= 0.0f && s8 > 0.0f) {
            // Exiting plane
            float ax = m_ldf32(m, p_pr + 0u);
            float ay = m_ldf32(m, p_pr + 4u);
            float az = m_ldf32(m, p_pr + 8u);
            float t  = 0.0f;
            if (helper_029aa3b0_seg_plane(ax, ay, az, cx, cy, cz, nx, ny, nz, pd, &t) == 1u) {
                float bx = m_ldf32(m, p_cu + 0u);
                float by = m_ldf32(m, p_cu + 4u);
                float bz = m_ldf32(m, p_cu + 8u);
                float pa = m_ldf32(m, p_pr + 0u);
                float pb = m_ldf32(m, p_pr + 4u);
                float pc = m_ldf32(m, p_pr + 8u);
                float ix = pa + ((bx - pa) * t);
                float iy = pb + ((by - pb) * t);
                float iz = pc + ((bz - pc) * t);
                helper_poly_push_vec3(m, x22, ix, iy, iz);
                helper_poly_push_vec3(m, x21, ix, iy, iz);
            }
        }

        if (push_curr) {
            int32_t  idx  = (int32_t)m_ld32(m, x22 + 0x10u);
            uint32_t ocap = m_ld32(m, x22);
            uint32_t obas = m_ldp32(m, x22 + 8u);
            m_st32(m, x22 + 0x10u, (uint32_t)(idx + 1));
            uint32_t dst  = (ocap > (uint32_t)idx) ? (obas + (uint32_t)((int64_t)idx * 12LL)) : obas;
            m_st32(m, dst + 0u, m_ld32(m, p_cu + 0u));
            m_st32(m, dst + 4u, m_ld32(m, p_cu + 4u));
            m_st32(m, dst + 8u, m_ld32(m, p_cu + 8u));
        }

        cnt = (int32_t)m_ld32(m, x20 + 0x10u);
        if (x25 >= (int64_t)cnt) break;

        nx     = m_ldf32(m, x19 + 0u);
        ny     = m_ldf32(m, x19 + 4u);
        nz     = m_ldf32(m, x19 + 8u);
        pd     = m_ldf32(m, x19 + 12u);
        in_ptr = m_ldp32(m, x20 + 8u);
        x25++;
        x23 += 12u;
        s0   = s8;
    }
}

// ============================================================================
// 3. 0x01202000 (#2 hottest): BCSV table search loop (201 insns -> pure leaf!)
//    Inlines 0x01202330, 0x02665e80, 0x02665e60, 0x02665e50, 0x02666670,
//    0x02665e30, 0x02665e40, 0x02665df0.
// ============================================================================

static inline uint32_t bcsv_get_file(const uint8_t *m, uint32_t tbl_obj) {
    uint32_t holder = m_ldp32(m, tbl_obj + 0xb0u);
    return holder ? m_ldp32(m, holder + 8u) : 0u;
}

static inline uint64_t bcsv_get_row_01202330(const uint8_t *m, uint32_t tbl_obj, uint32_t idx) {
    int32_t cnt = (int32_t)m_ld32(m, tbl_obj + 0x1c0u);
    if (cnt >= 1) {
        if ((uint32_t)cnt <= idx) return 0ull;
        uint32_t cap = m_ld32(m, tbl_obj + 0x1b0u);
        uint32_t ptr = m_ldp32(m, tbl_obj + 0x1b8u);
        uint32_t slot = (cap > idx) ? idx : 0u;
        return m_ld64(m, ptr + (slot << 3));
    }
    uint32_t bcsv = bcsv_get_file(m, tbl_obj);
    if (bcsv == 0u) return 0ull;
    uint32_t mask_cnt = m_ld32(m, tbl_obj + 0xc8u);
    if (mask_cnt > idx) {
        uint32_t mask_arr = m_ldp32(m, tbl_obj + 0xd0u);
        if (m_ld8(m, mask_arr + (uint32_t)(int32_t)idx) == 0u) return 0ull;
    }
    if (m_ld32(m, bcsv) <= idx) return 0ull;
    uint32_t row_sz = m_ld32(m, bcsv + 4u);
    if (row_sz == 0u) return 0ull;
    uint32_t col_cnt = m_ld16(m, bcsv + 8u);
    if (col_cnt == 0u) return 0ull;
    uint32_t hdr_sz = (m_ld8(m, bcsv + 0xau) != 0u) ? 0x1cu : 0xcu;
    uint32_t off    = row_sz * idx + (col_cnt << 3) + hdr_sz;
    return (uint64_t)bcsv + (uint64_t)off;
}

static inline uint8_t bcsv_read_cached_u8(uint8_t *m, uint64_t row64,
                                          uint32_t g_inited, uint32_t g_offs,
                                          uint32_t slot, uint32_t hash) {
    uint32_t row = (uint32_t)row64;
    for (;;) {
        if (m_ld32(m, row) == 0u) return 1u;

        if (m_ld8(m, g_inited) == 0u) {
            m_st8(m, g_inited, 1u);
            memset(m + g_offs, 0xff, 0x50u);
        } else {
            int32_t off = (int32_t)m_ld32(m, g_offs + (slot << 2));
            if (off >= 0) {
                uint64_t addr = row64 + (uint64_t)(int64_t)off;
                if (addr == 0ull) return 1u;
                return m_ld8(m, (uint32_t)addr);
            }
            if (off != -1) return 1u;
        }

        uint32_t rel = m_ld32(m, row);
        if (rel == 0u) return 1u;
        uint32_t hdr = row - rel;
        if (hdr == 0u) return 1u;

        uint32_t col_arr = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0xcu : 0x1cu);
        uint32_t col_cnt = m_ld16(m, hdr + 8u);
        m_st32(m, g_offs + (slot << 2), 0xfffffffeu); // -2 = not found
        if (col_cnt == 0u) return 1u;

        int found = 0;
        for (uint32_t k = 0u; k < col_cnt; k++) {
            if (m_ld32(m, col_arr + (k << 3)) == hash) {
                uint32_t co = m_ld32(m, col_arr + (k << 3) + 4u);
                if (co == 0xffffffffu) co = 0u;
                m_st32(m, g_offs + (slot << 2), co);
                found = 1;
                break;
            }
        }
        if (!found) return 1u;
    }
}

ACNH_HOT void hle_game_01202000(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t w1      = (uint32_t)c->x[1];
    uint32_t w2      = (uint32_t)c->x[2];
    uint32_t tbl_obj = self + 0x64ff0u;

    int32_t row_cnt = (int32_t)m_ld32(m, self + 0x651b0u);
    if (row_cnt <= 0) {
        uint32_t bcsv = bcsv_get_file(m, tbl_obj);
        if (bcsv == 0u) {
            c->x[0] = 0ull;
            return;
        }
        row_cnt = (int32_t)m_ld32(m, bcsv);
        if (row_cnt < 1) {
            c->x[0] = 0ull;
            return;
        }
    }

    int32_t  target   = (int32_t)(int16_t)((w2 & 0xffu) | (w1 << 8));
    uint32_t g_inited = m_ldp32(m, 0x042d7c08u);
    uint32_t g_offs   = m_ldp32(m, 0x042d7c10u);

    for (int32_t idx = 0; idx < row_cnt; idx++) {
        uint64_t row64 = bcsv_get_row_01202330(m, tbl_obj, (uint32_t)idx);
        if (row64 == 0ull) continue;

        uint32_t hi, lo;
        if (m_ld32(m, (uint32_t)row64) == 0u) {
            hi = 1u;
            lo = 1u;
        } else {
            hi = (uint32_t)bcsv_read_cached_u8(m, row64, g_inited, g_offs, 0u, 0x287db05du);
            lo = (uint32_t)bcsv_read_cached_u8(m, row64, g_inited, g_offs, 1u, 0xd5692bffu);
        }

        int32_t row_val = (int32_t)(int16_t)((hi << 8) | lo);
        if (target <= row_val) {
            c->x[0] = row64;
            return;
        }
    }

    c->x[0] = 0ull;
}

// ============================================================================
// 4. 0x0171abb0 (#1 hottest!): Field wind/foliage math + 2x NEON 3x3 inverse
// ============================================================================

static inline void load_particle_rot_cols(const uint8_t *m, uint32_t emitter, int64_t idx,
                                          float c0[4], float c1[4], float c2[4]) {
    uint32_t cfg  = m_ldp32(m, emitter + 0xa0u);
    uint8_t  mode = m_ld8(m, cfg + 0x793u);
    if (mode == 0u) {
        m_ld_f4(m, emitter + 0x3d0u, c0);
        m_ld_f4(m, emitter + 0x3e0u, c1);
        m_ld_f4(m, emitter + 0x3f0u, c2);
    } else {
        uint32_t off = (uint32_t)(idx << 4);
        uint32_t p0  = m_ldp32(m, emitter + 0x210u) + off;
        uint32_t p1  = m_ldp32(m, emitter + 0x218u) + off;
        uint32_t p2  = m_ldp32(m, emitter + 0x220u) + off;
        c0[0] = m_ldf32(m, p0 + 0u); c0[1] = m_ldf32(m, p1 + 0u); c0[2] = m_ldf32(m, p2 + 0u); c0[3] = 0.0f;
        c1[0] = m_ldf32(m, p0 + 4u); c1[1] = m_ldf32(m, p1 + 4u); c1[2] = m_ldf32(m, p2 + 4u); c1[3] = 0.0f;
        c2[0] = m_ldf32(m, p0 + 8u); c2[1] = m_ldf32(m, p1 + 8u); c2[2] = m_ldf32(m, p2 + 8u); c2[3] = 0.0f;
    }
}

// Exact 0-ULP replica of the NEON 3x3 matrix inverse + vector transform in 0x0171abb0
static inline ACNH_HOT void neon_mat33_inv_mul_vec3(const float c0[4], const float c1[4], const float c2[4],
                                           const float vin[4], float out[4]) {
    // Determinant via YZXW and ZXYW swizzles
    Vec4f c1_yzx = { c1[1], c1[2], c1[0], c1[3] };
    Vec4f c1_zxy = { c1[2], c1[0], c1[1], c1[3] };
    Vec4f c2_yzx = { c2[1], c2[2], c2[0], c2[3] };
    Vec4f c2_zxy = { c2[2], c2[0], c2[1], c2[3] };

    Vec4f t0, t1;
    v4_mul(t0, c0, c1_yzx); v4_mul(t0, t0, c2_zxy);
    v4_mul(t1, c0, c1_zxy); v4_mul(t1, t1, c2_yzx);
    float d0 = t0[0] - t1[0];
    float d1 = t0[1] - t1[1];
    float d2 = t0[2] - t1[2];
    float d3 = t0[3] - t1[3];
    float det = (d0 + d1) + (d2 + d3);

    float inv = arm_frecpe_f32(det);
    inv = inv * arm_frecps_f32(inv, det);
    inv = inv * arm_frecps_f32(inv, det);
    uint32_t mask = (det == 0.0f) ? 0u : 0xffffffffu;

    // Transpose [c0, c1, c2] into rows [r0, r1, r2] (lane 3 = 0)
    Vec4f r0_yzx = { c1[0], c2[0], c0[0], 0.0f };
    Vec4f r0_zxy = { c2[0], c0[0], c1[0], 0.0f };
    Vec4f r1_yzx = { c1[1], c2[1], c0[1], 0.0f };
    Vec4f r1_zxy = { c2[1], c0[1], c1[1], 0.0f };
    Vec4f r2_yzx = { c1[2], c2[2], c0[2], 0.0f };
    Vec4f r2_zxy = { c2[2], c0[2], c1[2], 0.0f };

    Vec4f ic0, ic1, ic2;
    v4_mul(ic0, r1_yzx, r2_zxy); v4_mls(ic0, r2_yzx, r1_zxy); v4_mul_s(ic0, ic0, inv);
    v4_mul(ic1, r2_yzx, r0_zxy); v4_mls(ic1, r0_yzx, r2_zxy); v4_mul_s(ic1, ic1, inv);
    v4_mul(ic2, r1_zxy, r0_yzx); v4_mls(ic2, r1_yzx, r0_zxy); v4_mul_s(ic2, ic2, inv);

    // Exact inverse translation: ic3 = fmls(fmls(ic0 * (-0.0f), ic1, 0), ic2, 0)
    Vec4f nzero = { u32_to_f32(0x80000000u), u32_to_f32(0x80000000u), u32_to_f32(0x80000000u), u32_to_f32(0x80000000u) };
    Vec4f zero  = { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4f ic3;
    v4_mul(ic3, ic0, nzero);
    v4_mls(ic3, ic1, zero);
    v4_mls(ic3, ic2, zero);

    for (uint32_t k = 0u; k < 4u; k++) {
        ic0[k] = u32_to_f32(f32_to_u32(ic0[k]) & mask);
        ic1[k] = u32_to_f32(f32_to_u32(ic1[k]) & mask);
        ic2[k] = u32_to_f32(f32_to_u32(ic2[k]) & mask);
        ic3[k] = u32_to_f32(f32_to_u32(ic3[k]) & mask);
    }

    Vec4f acc;
    v4_mul_s(acc, ic0, vin[0]);
    v4_mla_s(acc, ic1, vin[1]);
    v4_mla_s(acc, ic2, vin[2]);
    v4_add(out, acc, ic3);
}

ACNH_HOT void hle_game_0171abb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint32_t g8 = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (m_ld64(m, g8 + 0xc8u) == 0ull) return;
    uint32_t emitter = m_ldp32(m, x19 + 0x10u);
    if (emitter == 0u) return;

#ifndef GAME_HOT_HLE_STANDALONE
    // Phase 3 checkerboard 15 Hz wind/foliage flow stagger under dense Island load
    // (persistent particle velocity/rotation/pos buffers stay intact on skipped frames).
    uint32_t p_idx = m_ld32(m, x19 + 0x20u);
    if (acnh_perf_should_stagger_foliage(((uint64_t)emitter) ^ ((uint64_t)p_idx << 6))) {
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x130ull);
    c->sp             = (uint64_t)sp_va;

    int64_t  idx     = (int64_t)(int32_t)m_ld32(m, x19 + 0x20u);
    uint32_t off16   = (uint32_t)(idx << 4);
    uint32_t pos_ptr = m_ldp32(m, emitter + 0x1d0u) + off16;
    uint32_t x21     = m_ldp32(m, m_ldp32(m, emitter + 0x240u) + 0x318u);

    float px = m_ldf32(m, pos_ptr + 0u);
    float py = m_ldf32(m, pos_ptr + 4u);
    float pz = m_ldf32(m, pos_ptr + 8u);

    Vec4f mc0, mc1, mc2, mc3;
    uint8_t mode = m_ld8(m, m_ldp32(m, emitter + 0xa0u) + 0x793u);
    if (mode == 0u) {
        m_ld_f4(m, emitter + 0x3d0u, mc0);
        m_ld_f4(m, emitter + 0x3e0u, mc1);
        m_ld_f4(m, emitter + 0x3f0u, mc2);
        m_ld_f4(m, emitter + 0x400u, mc3);
    } else if (mode == 2u) {
        uint32_t p0 = m_ldp32(m, emitter + 0x210u) + off16;
        uint32_t p1 = m_ldp32(m, emitter + 0x218u) + off16;
        uint32_t p2 = m_ldp32(m, emitter + 0x220u) + off16;
        mc0[0] = m_ldf32(m, p0 + 0u); mc0[1] = m_ldf32(m, p1 + 0u); mc0[2] = m_ldf32(m, p2 + 0u); mc0[3] = 0.0f;
        mc1[0] = m_ldf32(m, p0 + 4u); mc1[1] = m_ldf32(m, p1 + 4u); mc1[2] = m_ldf32(m, p2 + 4u); mc1[3] = 0.0f;
        mc2[0] = m_ldf32(m, p0 + 8u); mc2[1] = m_ldf32(m, p1 + 8u); mc2[2] = m_ldf32(m, p2 + 8u); mc2[3] = 0.0f;
        m_ld_f4(m, emitter + 0x400u, mc3);
        mc3[3] = 0.0f;
    } else {
        uint32_t p0 = m_ldp32(m, emitter + 0x210u) + off16;
        uint32_t p1 = m_ldp32(m, emitter + 0x218u) + off16;
        uint32_t p2 = m_ldp32(m, emitter + 0x220u) + off16;
        mc0[0] = m_ldf32(m, p0 + 0u);  mc0[1] = m_ldf32(m, p1 + 0u);  mc0[2] = m_ldf32(m, p2 + 0u);  mc0[3] = 0.0f;
        mc1[0] = m_ldf32(m, p0 + 4u);  mc1[1] = m_ldf32(m, p1 + 4u);  mc1[2] = m_ldf32(m, p2 + 4u);  mc1[3] = 0.0f;
        mc2[0] = m_ldf32(m, p0 + 8u);  mc2[1] = m_ldf32(m, p1 + 8u);  mc2[2] = m_ldf32(m, p2 + 8u);  mc2[3] = 0.0f;
        mc3[0] = m_ldf32(m, p0 + 12u); mc3[1] = m_ldf32(m, p1 + 12u); mc3[2] = m_ldf32(m, p2 + 12u); mc3[3] = 0.0f;
    }

    Vec4f wpos;
    v4_mul_s(wpos, mc0, px);
    v4_mla_s(wpos, mc1, py);
    v4_mla_s(wpos, mc2, pz);
    v4_add(wpos, mc3, wpos);

    // Store world pos at [sp + 0x90..0x98]
    m_stf32(m, sp_va + 0x90u, wpos[0]);
    m_stf32(m, sp_va + 0x94u, wpos[1]);
    m_stf32(m, sp_va + 0x98u, wpos[2]);

    // Field flow query (0x0171dcd0 -> already T1 HLE!)
    c->x[0] = (uint64_t)(sp_va + 0x80u);
    c->x[1] = (uint64_t)(sp_va + 0x90u);
    c->x[2] = 0ull;
    guest_call(c, 0x0171dcd0ull);

    float s8_scale = m_ldf32(m, x21 + 0u);
    float s13_rate = m_ldf32(m, x21 + 4u);

    c->x[0] = (uint64_t)(sp_va + 0x78u);
    guest_call(c, 0x01713bc0ull);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    c->x[1] = (uint64_t)(sp_va + 0x90u);
    guest_call(c, 0x0152b280ull);

    uint64_t dflt_val = m_ld64(m, m_ldp32(m, 0x042e71b8u));
    m_st64(m, sp_va + 0x60u, dflt_val);

    c->x[0] = (uint64_t)(sp_va + 0x78u);
    c->x[1] = (uint64_t)(sp_va + 0x60u);
    c->x[2] = (uint64_t)(sp_va + 0x68u);
    c->x[3] = 0ull;
    guest_call(c, 0x01713e20ull); // T1 HLE

    c->x[0] = (uint64_t)(sp_va + 0x78u);
    c->x[1] = (uint64_t)(sp_va + 0x60u);
    c->x[2] = 0ull;
    guest_call(c, 0x01714060ull);
    uint32_t kind = (uint32_t)c->x[0];

    uint32_t w20;
    if (kind == 0u) {
        w20 = 0u;
    } else if (kind == 4u) {
        w20 = 1u;
    } else {
        // [x29 - 0x70] = [sp + 0xb0], [x29 - 0x80] = [sp + 0xa0], [sp + 0x50]
        m_st64(m, sp_va + 0xb0u, 2ull);
        m_st64(m, sp_va + 0xa0u, 0x20ull);
        m_st64(m, sp_va + 0x50u, 0x1000ull);

        c->x[0] = (uint64_t)(sp_va + 0x68u);
        c->x[1] = (uint64_t)(sp_va + 0xb0u);
        guest_call(c, 0x0118b030ull);
        if ((c->x[0] & 1ull) != 0ull) {
            w20 = 1u;
        } else {
            c->x[0] = (uint64_t)(sp_va + 0x68u);
            c->x[1] = (uint64_t)(sp_va + 0xa0u);
            guest_call(c, 0x0118b030ull);
            if ((c->x[0] & 1ull) != 0ull) {
                w20 = 1u;
            } else {
                c->x[0] = (uint64_t)(sp_va + 0x68u);
                c->x[1] = (uint64_t)(sp_va + 0x50u);
                guest_call(c, 0x0118b030ull);
                w20 = (uint32_t)c->x[0];
            }
        }
    }

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    float fx = m_ldf32(m, sp_va + 0x80u);
    float fy = m_ldf32(m, sp_va + 0x84u);
    float fz = m_ldf32(m, sp_va + 0x88u);

    int flow_is_zero = (fx == m_ldf32(m, zero_vec + 0u)) &&
                       (fy == m_ldf32(m, zero_vec + 4u)) &&
                       (fz == m_ldf32(m, zero_vec + 8u));

    if (!flow_is_zero) {
        float vx = s8_scale * fx;
        float vy = s8_scale * fy;
        float vz = s8_scale * fz;

        float len_sq = ((vx * vx) + (vy * vy)) + (vz * vz);
        float len    = arm_sqrtf_fallback(c, len_sq);
        if (len > 1.0f) {
            float len2 = arm_sqrtf_fallback(c, len_sq);
            if (len2 > 0.0f) {
                float inv_l = 1.0f / len2;
                vx = vx * inv_l;
                vy = vy * inv_l;
                vz = vz * inv_l;
            }
        }

        // Block 1: transform scaled flow vector by inverse of particle 3x3 rotation matrix
        uint32_t em1  = m_ldp32(m, x19 + 0x10u);
        int64_t  idx1 = (int64_t)(int32_t)m_ld32(m, x19 + 0x20u);
        Vec4f c0, c1, c2, vin = { vx, vy, vz, 0.0f }, vout;
        load_particle_rot_cols(m, em1, idx1, c0, c1, c2);
        neon_mat33_inv_mul_vec3(c0, c1, c2, vin, vout);

        uint32_t vel_dst = m_ldp32(m, em1 + 0x1d8u) + (uint32_t)(idx1 << 4);
        m_stf32(m, vel_dst + 0u, vout[0]);
        m_stf32(m, vel_dst + 4u, vout[1]);
        m_stf32(m, vel_dst + 8u, vout[2]);

        // Compute yaw angle towards flow vector
        uint32_t em2  = m_ldp32(m, x19 + 0x10u);
        int64_t  idx2 = (int64_t)(int32_t)m_ld32(m, x19 + 0x20u);
        Vec4f r0, r1, r2;
        load_particle_rot_cols(m, em2, idx2, r0, r1, r2);

        float deg180 = m_ldf32(m, 0x039d6180u); // 180.0f
        float pi_f   = m_ldf32(m, 0x039d5b98u); // pi
        float s15    = (s13_rate / deg180) * pi_f;

        float s1 = r0[0];
        float s2 = r1[1];
        float s3 = r2[0];
        if (s2 != 0.0f) {
            s1 = s1 / s2;
            s3 = s3 / s2;
        }
        float c_acos = arm_fmin_f32(s1, 1.0f);
        if (s1 < -1.0f) c_acos = -1.0f;
        float c_sgn  = arm_fmin_f32(s3, 1.0f);
        if (s3 < -1.0f) c_sgn = -1.0f;

        v_set32(&c->v[0], f32_to_u32(c_acos));
        guest_call(c, 0x0320e8a0ull); // acosf PLT
        float ac = v_getf32(&c->v[0], 0);

        float two_pi     = m_ldf32(m, 0x039d5db8u);
        float inv_two_pi = m_ldf32(m, 0x039d6278u);
        float s11        = (c_sgn < 0.0f) ? (two_pi - ac) : ac;

        uint32_t rot_ptr = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 0x1f8u) +
                           (uint32_t)((int64_t)(int32_t)m_ld32(m, x19 + 0x20u) << 4);
        float cur_y = m_ldf32(m, rot_ptr + 4u);

        float wrap1 = cur_y - ((float)arm_floor_f32_i32(inv_two_pi * cur_y) * two_pi);
        float s12   = (wrap1 < two_pi && wrap1 > 0.0f) ? wrap1 : 0.0f;

        float ang;
        if (vx == 0.0f) {
            uint32_t gt0 = (vz > 0.0f) ? 1u : 0u;
            ang = m_ldf32(m, 0x039d4f98u + (gt0 << 2));
        } else {
            v_set32(&c->v[0], f32_to_u32(vz / vx));
            guest_call(c, 0x0320e5f0ull); // atanf PLT
            ang = v_getf32(&c->v[0], 0);
        }
        uint32_t vx_gt0 = (vx > 0.0f) ? 1u : 0u;
        float    bias   = m_ldf32(m, 0x039d4e78u + (vx_gt0 << 2));
        float    raw_a  = (-(bias + ang)) - s11;

        float wrap2 = raw_a - ((float)arm_floor_f32_i32(raw_a * inv_two_pi) * two_pi);
        float s8_a  = (wrap2 < two_pi && wrap2 > 0.0f) ? wrap2 : 0.0f;

        float diff = fabsf(s8_a - s12);
        float new_y = s8_a;
        if (!(diff < s15)) {
            float neg_two_pi = m_ldf32(m, 0x039d638cu);
            float wrap_d = fabsf(diff + neg_two_pi);
            if (!(wrap_d < s15)) {
                if (s8_a < s12) {
                    new_y = (diff <= pi_f) ? (s12 - s15) : (s15 + s12);
                } else {
                    new_y = (diff <= pi_f) ? (s15 + s12) : (s12 - s15);
                }
            }
        }

        // Call 0x028cdfb0(x19, 0, 0x10) -> UV scroll ptr
        c->x[0] = (uint64_t)x19;
        c->x[1] = 0ull;
        c->x[2] = 0x10ull;
        guest_call(c, 0x028cdfb0ull);
        uint32_t uv_ptr = (uint32_t)c->x[0];
        if (uv_ptr != 0u) {
            if ((m_ld8(m, x21 + 8u) & 2u) == 0u) {
                m_st64(m, uv_ptr + 0u, 0ull);
                m_st32(m, uv_ptr + 8u, 0u);
            } else {
                float dt   = m_ldf32(m, 0x039d5f20u); // 1/30
                float dir  = (s8_a < pi_f) ? 1.0f : -1.0f;
                float u0   = m_ldf32(m, uv_ptr + 0u) + (dir * (m_ldf32(m, x21 + 0x0cu) * dt));
                float u1   = m_ldf32(m, uv_ptr + 4u) + (dir * (m_ldf32(m, x21 + 0x10u) * dt));
                float u2   = m_ldf32(m, uv_ptr + 8u) + (dir * (m_ldf32(m, x21 + 0x14u) * dt));

                if (u0 <= -1.0f)      u0 = u0 + 2.0f;
                else if (u0 >= 1.0f)  u0 = u0 + (-2.0f);

                if (u1 <= -1.0f)      u1 = u1 + 2.0f;
                else if (u1 >= 1.0f)  u1 = u1 + (-2.0f);

                if (u2 <= -1.0f)      u2 = u2 + 2.0f;
                else if (u2 >= 1.0f)  u2 = u2 + (-2.0f);

                m_stf32(m, uv_ptr + 0u, u0);
                m_stf32(m, uv_ptr + 4u, u1);
                m_stf32(m, uv_ptr + 8u, u2);
            }
        }

        // Write updated rotation [0, new_y, 0]
        uint32_t rdst = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 0x1f8u) +
                        (uint32_t)((int64_t)(int32_t)m_ld32(m, x19 + 0x20u) << 4);
        m_st32(m,  rdst + 0u, 0u);
        m_stf32(m, rdst + 4u, new_y);
        m_st32(m,  rdst + 8u, 0u);

        if ((w20 & 1u) == 0u) {
            // Block 2: zero-out velocity via inverse 3x3 rotation matrix
            uint32_t em3  = m_ldp32(m, x19 + 0x10u);
            int64_t  idx3 = (int64_t)(int32_t)m_ld32(m, x19 + 0x20u);
            Vec4f zc0, zc1, zc2, zvin = { 0.0f, 0.0f, 0.0f, 0.0f }, zvout;
            load_particle_rot_cols(m, em3, idx3, zc0, zc1, zc2);
            neon_mat33_inv_mul_vec3(zc0, zc1, zc2, zvin, zvout);

            uint32_t zdst = m_ldp32(m, em3 + 0x1d8u) + (uint32_t)(idx3 << 4);
            m_stf32(m, zdst + 0u, zvout[0]);
            m_stf32(m, zdst + 4u, zvout[1]);
            m_stf32(m, zdst + 8u, zvout[2]);
            c->sp = saved_sp;
            return;
        }
    }

    // Height snap path (when bit 0 of *(x21 + 8) is set AND (w20 & 1) == 1)
    if ((m_ld32(m, x21 + 8u) & 1u) != 0u && ((w20 ^ 1u) & 1u) == 0u) {
        // Inlined 0x0152b5a0(sp+0x68, sp+0x50): grid -> world (5*x + 2.5, 5*z + 2.5)
        float gx = (float)(int32_t)m_ld32(m, sp_va + 0x70u);
        float gz = (float)(int32_t)m_ld32(m, sp_va + 0x74u);
        m_stf32(m, sp_va + 0x50u, (gx * 5.0f) + 2.5f);
        m_stf32(m, sp_va + 0x58u, (gz * 5.0f) + 2.5f);

        c->x[0] = (uint64_t)(sp_va + 0x50u);
        c->x[1] = 0ull;
        guest_call(c, 0x017263f0ull);
        float h = v_getf32(&c->v[0], 0);
        m_stf32(m, sp_va + 0x54u, h);

        // [x29 - 0x80] = [sp + 0xa0], [x29 - 0x70] = [sp + 0xb0]
        m_st32(m,  sp_va + 0xa0u, m_ld32(m, sp_va + 0x90u));
        m_stf32(m, sp_va + 0xa4u, h);
        m_st32(m,  sp_va + 0xa8u, m_ld32(m, sp_va + 0x98u));
        m_st32(m,  sp_va + 0xacu, 0u);

        c->x[0] = m_ld64(m, x19 + 0x10u);
        c->x[1] = (uint64_t)(sp_va + 0xb0u);
        c->x[2] = (uint64_t)(sp_va + 0xa0u);
        c->x[3] = (uint64_t)m_ld32(m, x19 + 0x20u);
        guest_call(c, 0x0171bdd0ull);

        uint32_t pdst = m_ldp32(m, m_ldp32(m, x19 + 0x10u) + 0x1d0u) +
                        (uint32_t)((int64_t)(int32_t)m_ld32(m, x19 + 0x20u) << 4);
        m_st32(m, pdst + 0u, m_ld32(m, sp_va + 0xb0u));
        m_st32(m, pdst + 4u, m_ld32(m, sp_va + 0xb4u));
        m_st32(m, pdst + 8u, m_ld32(m, sp_va + 0xb8u));
    }

    // 0x0152b3e0 is a single `ret` (no-op).
    c->sp = saved_sp;
}

// ============================================================================
// 5. 0x02aa4a40 (#36): LiSPSM / software occlusion 4x4 matrix builder
//    (916 insns, 574 SIMD/FP ops, Paired Singles accelerated!)
// ============================================================================

ACNH_HOT void hle_game_02aa4a40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x23 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];
    uint32_t x21 = (uint32_t)c->x[4];

    float s11_in = v_getf32(&c->v[0], 0);
    float s10_in = v_getf32(&c->v[1], 0);

    uint64_t saved_sp = c->sp;
    // Frame matches ARM64: sp_va = saved_sp - 0x330, x29 = sp_va + 0x320
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x330ull);
    uint32_t fp_va    = sp_va + 0x320u;
    c->sp             = (uint64_t)sp_va;

    // Copy cam_mat34 (x21, 0x30 bytes) -> [sp + 0x120] and call 0x02a9fca0(fp - 0xf0, sp + 0x120)
    m_copy_u64s(m, sp_va + 0x120u, x21, 6u);
    c->x[0] = (uint64_t)(fp_va - 0xf0u);
    c->x[1] = (uint64_t)(sp_va + 0x120u);
    guest_call(c, 0x02a9fca0ull);

    float s13 = m_ldf32(m, fp_va - 0xf0u);
    float s15 = m_ldf32(m, fp_va - 0xecu);
    float s14 = m_ldf32(m, fp_va - 0xe8u);

    Vec4f p0, p1, p2, p3, v0_row, v1_row, v2_row;
    m_ld_f4(m, x23 + 0x00u, p0);
    m_ld_f4(m, x23 + 0x10u, p1);
    m_ld_f4(m, x23 + 0x20u, p2);
    m_ld_f4(m, x23 + 0x30u, p3);
    m_ld_f4(m, x22 + 0x00u, v0_row);
    m_ld_f4(m, x22 + 0x10u, v1_row);
    m_ld_f4(m, x22 + 0x20u, v2_row);

    // Copy cam_mat34 -> [fp - 0xb0] and call 0x02aa7160(x20 + 0x78, fp - 0xb0)
    uint32_t x24 = x20 + 0x78u;
    m_copy_u64s(m, fp_va - 0xb0u, x21, 6u);
    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)(fp_va - 0xb0u);
    guest_call(c, 0x02aa7160ull);

    float r_s0 = v_getf32(&c->v[0], 0);
    float r_s1 = v_getf32(&c->v[1], 0);
    float r_s2 = v_getf32(&c->v[2], 0);

    // Call 0x01058f00(sp + 0x120, x21) -> Mat34 inverse (already T2 HLE!)
    c->x[0] = (uint64_t)(sp_va + 0x120u);
    c->x[1] = (uint64_t)x21;
    guest_call(c, 0x01058f00ull);

    float inv_cam[12];
    for (uint32_t i = 0u; i < 12u; i++) {
        inv_cam[i] = m_ldf32(m, sp_va + 0x120u + (i << 2));
    }

    // Transform [s13, s15, s14, 1] by view_mat34 (x22) -> [tx, ty, tz]
    float tx = v0_row[3] + (((s13 * v0_row[0]) + (s15 * v0_row[1])) + (s14 * v0_row[2]));
    float ty = v1_row[3] + (((s13 * v1_row[0]) + (s15 * v1_row[1])) + (s14 * v1_row[2]));
    float tz = v2_row[3] + (((s13 * v2_row[0]) + (s15 * v2_row[1])) + (s14 * v2_row[2]));

    // Project [tx, ty, tz, 1] by proj_mat44 (x23)
    float pw = p3[3] + (((tx * p3[0]) + (ty * p3[1])) + (tz * p3[2]));
    float ndc_x = (p0[3] / pw) + (((tx * (p0[0] / pw)) + (ty * (p0[1] / pw))) + (tz * (p0[2] / pw)));
    float ndc_y = (p1[3] / pw) + (((tx * (p1[0] / pw)) + (ty * (p1[1] / pw))) + (tz * (p1[2] / pw)));
    float ndc_z = (p2[3] / pw) + (((tx * (p2[0] / pw)) + (ty * (p2[1] / pw))) + (tz * (p2[2] / pw)));

    float w_id = (((ndc_x * 0.0f) + (ndc_y * 0.0f)) + (ndc_z * 0.0f)) + 1.0f;
    float s2_i = 1.0f / w_id;
    float s1_i = 0.0f / w_id;
    float s0_t = ndc_z * s1_i;

    float s8_dir = s1_i + (s0_t + ((ndc_x * s2_i) + (ndc_y * s1_i)));
    float s9_dir = s1_i + (s0_t + ((ndc_x * s1_i) + (ndc_y * s2_i)));

    float dlen_sq = (s9_dir * s9_dir) + ((s8_dir * s8_dir) + 0.0f);
    float dlen    = arm_sqrtf_fallback(c, dlen_sq);
    if (dlen > 0.0f) {
        float inv_d = 1.0f / dlen;
        m_stf32(m, fp_va - 0xf0u, inv_d * s8_dir);
        m_stf32(m, fp_va - 0xecu, inv_d * 0.0f);
        m_stf32(m, fp_va - 0xe8u, inv_d * s9_dir);
    } else {
        m_stf32(m, fp_va - 0xf0u, s8_dir);
        m_st32(m,  fp_va - 0xecu, 0u);
        m_stf32(m, fp_va - 0xe8u, s9_dir);
    }
    if (!(dlen > 0.0f) || ((f32_to_u32(dlen) & 0x7fffffffu) > 0x7f800000u)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    // Build [P * V] (lines 206-260)
    Vec4f zero4 = { 0.0f, 0.0f, 0.0f, 0.0f };
    Vec4f q19, q1_t, q2_t, q0_t;
    memcpy(q19, p0, sizeof q19);
    v4_mul(q0_t, q19, zero4);
    v4_mla(q19, zero4, p1);
    v4_add(q1_t, p1, q0_t);
    v4_mla(q0_t, zero4, p1);
    v4_mla(q19, zero4, p2);
    v4_mla(q1_t, zero4, p2);
    v4_mla(q19, zero4, p3);
    v4_add(q2_t, p2, q0_t);
    v4_mla(q0_t, zero4, p2);
    v4_mla(q1_t, zero4, p3);
    v4_mla(q2_t, zero4, p3);
    v4_add(q0_t, p3, q0_t);

    Vec4f pv0, pv1, pv2, pv3;
    v4_mul_s(pv0, v0_row, q19[0]);  v4_mla_s(pv0, v1_row, q19[1]);  v4_mla_s(pv0, v2_row, q19[2]);
    v4_mul_s(pv1, v0_row, q1_t[0]); v4_mla_s(pv1, v1_row, q1_t[1]); v4_mla_s(pv1, v2_row, q1_t[2]);
    v4_mul_s(pv2, v0_row, q2_t[0]); v4_mla_s(pv2, v1_row, q2_t[1]); v4_mla_s(pv2, v2_row, q2_t[2]);
    v4_mul_s(pv3, v0_row, q0_t[0]); v4_mla_s(pv3, v1_row, q0_t[1]); v4_mla_s(pv3, v2_row, q0_t[2]);

    Vec4f b0 = { 0.0f, 0.0f, 0.0f, q19[3]  };
    Vec4f b1 = { 0.0f, 0.0f, 0.0f, q1_t[3] };
    Vec4f b2 = { 0.0f, 0.0f, 0.0f, q2_t[3] };
    Vec4f b3 = { 0.0f, 0.0f, 0.0f, q0_t[3] };
    v4_add(pv0, b0, pv0); // [sp + 0xe0]
    v4_add(pv1, b1, pv1); // [sp + 0x110]
    v4_add(pv2, b2, pv2); // [sp + 0xf0]
    v4_add(pv3, b3, pv3); // [sp + 0x100]

    // Call 0x02a9fda0(x20 + 0x200, *(0x042d06b0), fp - 0xf0, *(0x042e5f18))
    c->x[0] = (uint64_t)(x20 + 0x200u);
    c->x[1] = m_ld64(m, 0x042d06b0u);
    c->x[2] = (uint64_t)(fp_va - 0xf0u);
    c->x[3] = m_ld64(m, 0x042e5f18u);
    guest_call(c, 0x02a9fda0ull);

    // Load 3x4 light-space basis from [x20 + 0x200..0x22c]
    Vec4f L0, L1, L2;
    m_ld_f4(m, x20 + 0x200u, L0);
    m_ld_f4(m, x20 + 0x210u, L1);
    m_ld_f4(m, x20 + 0x220u, L2);

    // Compute L * PV -> [fp - 0xf0..fp - 0xc0] (lines 264-314)
    Vec4f lpv0, lpv1, lpv2;
    v4_mat4_vec(lpv0, pv0, pv2, pv1, pv3, L0);
    v4_mat4_vec(lpv1, pv0, pv2, pv1, pv3, L1);
    v4_mat4_vec(lpv2, pv0, pv2, pv1, pv3, L2);

    m_st_f4(m, fp_va - 0xf0u, lpv0);
    m_st_f4(m, fp_va - 0xe0u, lpv1);
    m_st_f4(m, fp_va - 0xd0u, lpv2);
    m_st_f4(m, fp_va - 0xc0u, pv3);

    // Permutation matrix swap Y/Z from rodata
    Vec4f perm0, perm1, perm2, perm3;
    m_ld_f4(m, 0x039d5680u, perm0); // (1,0,0,0)
    m_ld_f4(m, 0x039d50f0u, perm1); // (0,0,1,0)
    m_ld_f4(m, 0x039d59a0u, perm2); // (0,1,0,0)
    m_ld_f4(m, 0x039d5a00u, perm3); // (0,0,0,1)

    Vec4f lp0, lp1, lp2;
    v4_mat4_vec(lp0, perm0, perm1, perm2, perm3, L0);
    v4_mat4_vec(lp1, perm0, perm1, perm2, perm3, L1);
    v4_mat4_vec(lp2, perm0, perm1, perm2, perm3, L2);

    // Compute [lp * P] -> [sp + 0x120..0x15f] (lines 316-339)
    Vec4f cur_p0, cur_p1, cur_p2, cur_p3;
    m_ld_f4(m, x23 + 0x00u, cur_p0);
    m_ld_f4(m, x23 + 0x10u, cur_p1);
    m_ld_f4(m, x23 + 0x20u, cur_p2);
    m_ld_f4(m, x23 + 0x30u, cur_p3);

    Vec4f m120_0, m120_1, m120_2, m120_3;
    v4_mat4_vec(m120_0, cur_p0, cur_p1, cur_p2, cur_p3, lp0);
    v4_mat4_vec(m120_1, cur_p0, cur_p1, cur_p2, cur_p3, lp1);
    v4_mat4_vec(m120_2, cur_p0, cur_p1, cur_p2, cur_p3, lp2);
    v4_mul(m120_3, cur_p0, zero4);
    v4_mla(m120_3, zero4, cur_p1);
    v4_mla(m120_3, zero4, cur_p2);
    v4_add(m120_3, cur_p3, m120_3);

    m_st_f4(m, sp_va + 0x120u, m120_0);
    m_st_f4(m, sp_va + 0x130u, m120_1);
    m_st_f4(m, sp_va + 0x140u, m120_2);
    m_st_f4(m, sp_va + 0x150u, m120_3);

    // Initialize AABB at [sp + 0x218..0x22f]: (+FLT_MAX x3, -FLT_MAX x3)
    m_st32(m, sp_va + 0x218u, 0x7f7fffffu);
    m_st32(m, sp_va + 0x21cu, 0x7f7fffffu);
    m_st32(m, sp_va + 0x220u, 0xff7fffffu);
    m_st32(m, sp_va + 0x224u, 0xff7fffffu);
    m_st32(m, sp_va + 0x228u, 0xff7fffffu);
    m_st32(m, sp_va + 0x22cu, 0xff7fffffu);
    // Double-check lines 269-274 & 309-311:
    //   02aa4e70: mov x8, #-0x80800001; movk x8, #0x7f7f, lsl #48 -> 0x7f7fffff7f7fffff @ [sp+0x218]
    //   02aa4e80: mov x8, #-0x80000000800001 -> 0xff7fffff ff7fffff? Wait:
    //   Let's check exact 64-bit immediates!
    //   -0x80000000800001 = 0xff7fffff_ff7fffff? No:
    //   0x10000000000000000 - 0x0080000000800001 = 0xff7fffff_ff7fffff! Wait:
    //   0x00800000_00800001 + 0xff7fffff_ff7fffff = 0x1_00000000_00000000! YES!
    //   And 0x02aa4f10: mov x9, #-0x80800001; movk x9, #0xff7f, lsl #48 ->
    //   -0x80800001 = 0xffffffff_7f7fffff -> movk 0xff7f<<48 -> 0xff7fffff_7f7fffff @ [sp+0x220]!
    //   AHA!! Look at [sp+0x220]: low 32 bits = 0x7f7fffff (+FLT_MAX = min_z!), high 32 bits = 0xff7fffff (-FLT_MAX = max_x!)!
    m_st32(m, sp_va + 0x220u, 0x7f7fffffu);

    // Call 0x02aa8e10(x24, sp + 0x218, sp + 0x120, x22) (already T2 HLE!)
    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)(sp_va + 0x218u);
    c->x[2] = (uint64_t)(sp_va + 0x120u);
    c->x[3] = (uint64_t)x22;
    guest_call(c, 0x02aa8e10ull);

    // Reload L0, L1, P, V before calling 0x029a8a10(sp + 0x1d8, fp - 0xf0)
    Vec4f L0_b, L1_b, P0_b, P1_b, P2_b, P3_b;
    m_ld_f4(m, x20 + 0x200u, L0_b);
    m_ld_f4(m, x20 + 0x210u, L1_b);
    m_ld_f4(m, x23 + 0x00u,  P0_b);
    m_ld_f4(m, x23 + 0x10u,  P1_b);
    m_ld_f4(m, x23 + 0x20u,  P2_b);
    m_ld_f4(m, x23 + 0x30u,  P3_b);

    float V[12];
    for (uint32_t i = 0u; i < 12u; i++) V[i] = m_ldf32(m, x22 + (i << 2));

    // Call 0x029a8a10(sp + 0x1d8, fp - 0xf0) -> Mat44 inverse (already T2 HLE!)
    c->x[0] = (uint64_t)(sp_va + 0x1d8u);
    c->x[1] = (uint64_t)(fp_va - 0xf0u);
    guest_call(c, 0x029a8a10ull);

    // Load inverse 4x4 matrix from [sp + 0x1d8..0x217]
    float inv4[16];
    for (uint32_t i = 0u; i < 16u; i++) inv4[i] = m_ldf32(m, sp_va + 0x1d8u + (i << 2));

    // Lines 377-443: compute vector [s10, s11, s12] = inv4^T * [s13, s15, s14, 0] and normalize
    // Notice row indices:
    //   [sp+0x1d8]=inv4[0], [0x1dc]=inv4[1], [0x1e0]=inv4[2], [0x1e4]=inv4[3]
    //   [sp+0x1e8]=inv4[4], [0x1ec]=inv4[5], [0x1f0]=inv4[6], [0x1f4]=inv4[7]
    //   [sp+0x1f8]=inv4[8], [0x1fc]=inv4[9], [0x200]=inv4[10],[0x204]=inv4[11]
    //   [sp+0x208]=inv4[12],[0x20c]=inv4[13],[0x210]=inv4[14],[0x214]=inv4[15]
    float s10_v = (((s13 * inv4[0]) + (s15 * inv4[4])) + (s14 * inv4[8]))  + (inv4[12] * 0.0f);
    float s11_v = (((s13 * inv4[1]) + (s15 * inv4[5])) + (s14 * inv4[9]))  + (inv4[13] * 0.0f);
    float s12_v = (((s13 * inv4[2]) + (s15 * inv4[6])) + (s14 * inv4[10])) + (inv4[14] * 0.0f);

    float len2_sq = ((s10_v * s10_v) + (s11_v * s11_v)) + (s12_v * s12_v);
    float len2    = arm_sqrtf_fallback(c, len2_sq);
    if (len2 > 0.0f) {
        float inv_l2 = 1.0f / len2;
        s10_v = s10_v * inv_l2;
        s11_v = s11_v * inv_l2;
        s12_v = inv_l2 * s12_v;
    }
    if (!(len2 > 0.0f) || ((f32_to_u32(len2) & 0x7fffffffu) > 0x7f800000u)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    // Lines 444-476: transform [r_s0, r_s1, r_s2] by inv_cam
    // Check exact layout saved at lines 94-121:
    //   [sp+0x88]=inv_cam[0], [0x94]=inv_cam[1], [0xa0]=inv_cam[2],  [0xac]=inv_cam[3]
    //   [sp+0x84]=inv_cam[4], [0x90]=inv_cam[5], [0x9c]=inv_cam[6],  [0xa8]=inv_cam[7]
    //   [sp+0x80]=inv_cam[8], [0x8c]=inv_cam[9], [0x98]=inv_cam[10], [0xa4]=inv_cam[11]
    // And [fp-0x38] = stp s1, s0 -> s6=r_s1, s3=r_s0, [sp+0x7c]=r_s2:
    //   s1 (x) = inv_cam[3]  + (((r_s0 * inv_cam[0]) + (r_s1 * inv_cam[1])) + (r_s2 * inv_cam[2]))
    //   s2 (y) = inv_cam[7]  + (((r_s0 * inv_cam[4]) + (r_s1 * inv_cam[5])) + (r_s2 * inv_cam[6]))
    //   s4 (z) = inv_cam[11] + (((r_s0 * inv_cam[8]) + (r_s1 * inv_cam[9])) + (r_s2 * inv_cam[10]))
    float w_x = inv_cam[3]  + (((r_s0 * inv_cam[0]) + (r_s1 * inv_cam[1])) + (r_s2 * inv_cam[2]));
    float w_y = inv_cam[7]  + (((r_s0 * inv_cam[4]) + (r_s1 * inv_cam[5])) + (r_s2 * inv_cam[6]));
    float w_z = inv_cam[11] + (((r_s0 * inv_cam[8]) + (r_s1 * inv_cam[9])) + (r_s2 * inv_cam[10]));

    // Transform [w_x, w_y, w_z, 1] by V (lines 477-515)
    float vx_v = V[3]  + (((w_x * V[0]) + (w_y * V[1])) + (w_z * V[2]));
    float vy_v = V[7]  + (((w_x * V[4]) + (w_y * V[5])) + (w_z * V[6]));
    float vz_v = V[11] + (((w_x * V[8]) + (w_y * V[9])) + (w_z * V[10]));

    // Lines 483-539: compute L0_b * perm * P -> v18, and P3 -> v16
    Vec4f v7_a;
    v4_mat4_vec(v7_a, perm0, perm1, perm2, perm3, L0_b);
    Vec4f v18_a;
    v4_mat4_vec(v18_a, P0_b, P1_b, P2_b, P3_b, v7_a);

    Vec4f v16_a;
    v4_mul(v16_a, P0_b, zero4);
    v4_mla(v16_a, zero4, P1_b);
    v4_mla(v16_a, zero4, P2_b);
    v4_add(v16_a, P3_b, v16_a);

    float denom = v16_a[3] + (((vx_v * v16_a[0]) + (vy_v * v16_a[1])) + (vz_v * v16_a[2]));
    float s8_x  = (v18_a[3] / denom) + ((vz_v * (v18_a[2] / denom)) +
                  ((vx_v * (v18_a[0] / denom)) + (vy_v * (v18_a[1] / denom))));

    float eps      = m_ldf32(m, 0x039d6484u);
    float abs_s11  = (s11_v < 0.0f) ? (-s11_v) : s11_v;
    float s9_maxz  = m_ldf32(m, sp_va + 0x22cu);
    float s10_y;

    if (abs_s11 > eps) {
        float dot_w = ((s14 * w_z) / len2) + (((s13 * w_x) / len2) + ((s15 * w_y) / len2));
        double d0   = (double)dot_w;
        float abs_s8 = (s8_x < 0.0f) ? (-s8_x) : s8_x;
        if (abs_s8 > eps) {
            double d1 = (double)(s9_maxz / s8_x);
            double d3 = (double)s12_v;
            double d2 = (double)s11_v;
            d0 = d0 / d2;
            d1 = (d3 * d1) / d2;
            d1 = d1 + (double)(s10_v / s11_v);
            d0 = d0 - (d1 * (double)s8_x);
            s10_y = (float)d0;
        } else {
            double d1 = (double)s11_v;
            d0 = (d0 / d1) - (double)((s12_v * s9_maxz) / s11_v);
            s10_y = (float)d0;
        }
    } else {
        Vec4f v0_b, v1_b;
        v4_mat4_vec(v0_b, perm0, perm1, perm2, perm3, L1_b);
        v4_mat4_vec(v1_b, P0_b, P1_b, P2_b, P3_b, v0_b);
        s10_y = (v1_b[3] / denom) + ((vz_v * (v1_b[2] / denom)) +
                ((vx_v * (v1_b[0] / denom)) + (vy_v * (v1_b[1] / denom))));
    }

    // Lines 606-705: transform (s8_x, s10_y, s9_maxz) and (s8_x, s10_y, min_z) via inv4 & cam_mat34
    float s11_minz = m_ldf32(m, sp_va + 0x220u);
    float w_base   = (s8_x * inv4[12]) + (s10_y * inv4[13]);
    float w_far    = inv4[15] + (w_base + (inv4[14] * s9_maxz));
    float w_near   = inv4[15] + (w_base + (s11_minz * inv4[14]));

    float fx_p = (inv4[3]  / w_far)  + (((s8_x * (inv4[0]  / w_far))  + (s10_y * (inv4[1]  / w_far)))  + ((inv4[2]  / w_far)  * s9_maxz));
    float nx_p = (inv4[3]  / w_near) + (((s8_x * (inv4[0]  / w_near)) + (s10_y * (inv4[1]  / w_near))) + (s11_minz * (inv4[2]  / w_near)));

    float fy_p = (inv4[7]  / w_far)  + (((s8_x * (inv4[4]  / w_far))  + (s10_y * (inv4[5]  / w_far)))  + ((inv4[6]  / w_far)  * s9_maxz));
    float ny_p = (inv4[7]  / w_near) + (((s8_x * (inv4[4]  / w_near)) + (s10_y * (inv4[5]  / w_near))) + (s11_minz * (inv4[6]  / w_near)));

    float fz_p = (inv4[11] / w_far)  + (((s8_x * (inv4[8]  / w_far))  + (s10_y * (inv4[9]  / w_far)))  + ((inv4[10] / w_far)  * s9_maxz));
    float nz_p = (inv4[11] / w_near) + (((s8_x * (inv4[8]  / w_near)) + (s10_y * (inv4[9]  / w_near))) + (s11_minz * (inv4[10] / w_near)));

    float cam20 = m_ldf32(m, x21 + 0x20u);
    float cam21 = m_ldf32(m, x21 + 0x24u);
    float cam22 = m_ldf32(m, x21 + 0x28u);
    float cam23 = m_ldf32(m, x21 + 0x2cu);

    float s13_z = cam23 + (((nx_p * cam20) + (ny_p * cam21)) + (nz_p * cam22));
    float s12_z = cam23 + (((fx_p * cam20) + (fy_p * cam21)) + (fz_p * cam22));

    float z_min = (s13_z > s12_z) ? s12_z : s13_z; // s1
    float z_max = (s13_z > s12_z) ? s13_z : s12_z; // s14
    if (z_min == z_max || !((z_min * z_max) > 0.0f)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    float neg_zmax = -z_max; // s0
    float neg_zmin = -z_min; // s2
    if (((f32_to_u32(neg_zmax) & 0x7fffffffu) > 0x7f800000u) ||
        ((f32_to_u32(neg_zmin) & 0x7fffffffu) > 0x7f800000u)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    float abs_s11_in = (s11_in < 0.0f) ? (-s11_in) : s11_in;
    float s3_a       = abs_s11_in + m_ldf32(m, x20 + 0x13cu);
    float clamp_near = (s3_a < neg_zmax) ? neg_zmax : s3_a;
    clamp_near       = arm_fmax_f32(clamp_near, 0.0f);

    float abs_s10_in = (s10_in < 0.0f) ? (-s10_in) : s10_in;
    float s3_b       = m_ldf32(m, x20 + 0x14cu) - abs_s10_in;
    float clamp_far  = (s3_b > neg_zmin) ? neg_zmin : s3_b;
    clamp_far        = arm_fmax_f32(clamp_far, 0.0f);

    float prod = clamp_near * clamp_far;
    if (!(prod >= 0.0f)) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    // Lines 760-803: compute LiSPSM perspective frustum
    float dz_box   = s9_maxz - s11_minz;
    float dz_cam   = z_max - z_min;
    float s15_rat  = dz_box / dz_cam;
    float sq_prod  = arm_sqrtf_fallback(c, prod);

    float s0_near  = s15_rat * (sq_prod - z_max);
    float s1_far   = dz_box + s0_near;
    float z_sel    = (s13_z > s12_z) ? s11_minz : s9_maxz;
    float tz_shift = (-z_sel) - s0_near;

    Vec4f T0 = { 1.0f, 0.0f, 0.0f, -s8_x    };
    Vec4f T1 = { 0.0f, 1.0f, 0.0f, -s10_y   };
    Vec4f T2 = { 0.0f, 0.0f, 1.0f, tz_shift };

    // Call 0x029a7900(sp + 0x120, s0_near, s1_far, 1.0f, -1.0f, -1.0f, 1.0f)
    c->x[0] = (uint64_t)(sp_va + 0x120u);
    v_set32(&c->v[0], f32_to_u32(s0_near));
    v_set32(&c->v[1], f32_to_u32(s1_far));
    v_set32(&c->v[2], f32_to_u32(1.0f));
    v_set32(&c->v[3], f32_to_u32(-1.0f));
    v_set32(&c->v[4], f32_to_u32(-1.0f));
    v_set32(&c->v[5], f32_to_u32(1.0f));
    guest_call(c, 0x029a7900ull);

    c->x[0] = (uint64_t)(sp_va + 0x120u);
    guest_call(c, 0x029a6c70ull);
    uint32_t frust_ptr = (uint32_t)c->x[0];

    // Lines 804-843: flip Z sign and multiply by translation T -> store at [x20 + 0x230..0x26f]
    Vec4f F0, F1, F2, F3;
    m_ld_f4(m, frust_ptr + 0x00u, F0);
    m_ld_f4(m, frust_ptr + 0x10u, F1);
    m_ld_f4(m, frust_ptr + 0x20u, F2);
    m_ld_f4(m, frust_ptr + 0x30u, F3);

    Vec4f neg1_4 = { -1.0f, -1.0f, -1.0f, -1.0f };
    Vec4f t_f0, t_f1, t_f2, t_f3, tmp_z;
    memcpy(t_f0, F0, sizeof t_f0);
    v4_mul(tmp_z, t_f0, zero4);
    v4_mla(t_f0, zero4, F1);
    v4_add(t_f1, F1, tmp_z);
    v4_mla(tmp_z, zero4, F1);
    v4_mla(t_f0, zero4, F2);
    v4_mla(t_f1, zero4, F2);
    memcpy(t_f2, tmp_z, sizeof t_f2);
    v4_mla(tmp_z, zero4, F2);
    v4_mla(t_f1, zero4, F3);
    v4_mla(t_f0, zero4, F3);
    v4_mla(t_f2, neg1_4, F2);
    v4_mla(t_f2, zero4, F3);
    v4_add(t_f3, F3, tmp_z);

    Vec4f M0, M1, M2, M3;
    v4_mat4_vec(M0, T0, T1, T2, perm3, t_f0);
    v4_mat4_vec(M1, T0, T1, T2, perm3, t_f1);
    v4_mat4_vec(M2, T0, T1, T2, perm3, t_f2);
    v4_mat4_vec(M3, T0, T1, T2, perm3, t_f3);

    // Note: stp q0, q3, [x20, #0x230]; stp q7, q5, [x20, #0x250] -> M0, M1, M2, M3!
    m_st_f4(m, x20 + 0x230u, M0);
    m_st_f4(m, x20 + 0x240u, M1);
    m_st_f4(m, x20 + 0x250u, M2);
    m_st_f4(m, x20 + 0x260u, M3);
    // 0x029a6c50 is a single `ret` (no-op).

    // Lines 845-914: final composition with [x20 + 0x200..0x22c] and perm -> store to [x19]
    Vec4f u0, u1, u2, u3, u_z;
    memcpy(u0, M0, sizeof u0);
    v4_mul(u_z, u0, zero4);
    v4_mla(u0, zero4, M1);
    v4_add(u2, M1, u_z); // q16
    v4_mla(u_z, zero4, M1);
    v4_mla(u0, zero4, M2);
    v4_mla(u2, zero4, M2);
    v4_mla(u0, zero4, M3);
    v4_add(u1, M2, u_z);
    v4_mla(u_z, zero4, M2);
    v4_mla(u2, zero4, M3);
    v4_mla(u1, zero4, M3);
    v4_add(u3, M3, u_z);

    Vec4f S0, S1, S2;
    m_ld_f4(m, x20 + 0x200u, S0);
    m_ld_f4(m, x20 + 0x210u, S1);
    m_ld_f4(m, x20 + 0x220u, S2);

    Vec4f r0_a, r1_a, r2_a, r3_a;
    v4_mul_s(r0_a, S0, u0[0]); v4_mla_s(r0_a, S1, u0[1]); v4_mla_s(r0_a, S2, u0[2]);
    v4_mul_s(r1_a, S0, u1[0]); v4_mla_s(r1_a, S1, u1[1]); v4_mla_s(r1_a, S2, u1[2]);
    v4_mul_s(r2_a, S0, u2[0]); v4_mla_s(r2_a, S1, u2[1]); v4_mla_s(r2_a, S2, u2[2]);
    v4_mul_s(r3_a, S0, u3[0]); v4_mla_s(r3_a, S1, u3[1]); v4_mla_s(r3_a, S2, u3[2]);

    Vec4f w0_a = { 0.0f, 0.0f, 0.0f, u0[3] };
    Vec4f w1_a = { 0.0f, 0.0f, 0.0f, u1[3] };
    Vec4f w2_a = { 0.0f, 0.0f, 0.0f, u2[3] };
    Vec4f w3_a = { 0.0f, 0.0f, 0.0f, u3[3] };
    v4_add(r0_a, w0_a, r0_a);
    v4_add(r1_a, w1_a, r1_a);
    v4_add(r2_a, w2_a, r2_a);
    v4_add(r3_a, w3_a, r3_a);

    Vec4f out0, out1, out2, out3;
    v4_mat4_vec(out0, perm0, perm1, perm2, perm3, r0_a);
    v4_mat4_vec(out1, perm0, perm1, perm2, perm3, r1_a);
    v4_mat4_vec(out2, perm0, perm1, perm2, perm3, r2_a);
    v4_mat4_vec(out3, perm0, perm1, perm2, perm3, r3_a);

    m_st_f4(m, x19 + 0x00u, out0);
    m_st_f4(m, x19 + 0x10u, out1);
    m_st_f4(m, x19 + 0x20u, out2);
    m_st_f4(m, x19 + 0x30u, out3);

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// 6. 0x028d8760 (#3 hottest!): nn::vfx particle update loop + 11 memcpys
// ============================================================================

static inline void vfx_copy_mat34_x2(uint8_t *m, uint32_t em) {
    // Copies 0x2d0..0x34f -> 0x3d0..0x44f (128 bytes = 16 u64s)
    m_copy_u64s(m, em + 0x3d0u, em + 0x2d0u, 16u);
}

static inline void vfx_load_ptcl_mat4(const uint8_t *m, uint32_t x19, uint32_t off16,
                                      float c0[4], float c1[4], float c2[4], float c3[4]) {
    uint32_t p0 = m_ldp32(m, x19 + 0x210u) + off16;
    uint32_t p1 = m_ldp32(m, x19 + 0x218u) + off16;
    uint32_t p2 = m_ldp32(m, x19 + 0x220u) + off16;
    c0[0] = m_ldf32(m, p0 + 0u);  c0[1] = m_ldf32(m, p1 + 0u);  c0[2] = m_ldf32(m, p2 + 0u);  c0[3] = 0.0f;
    c1[0] = m_ldf32(m, p0 + 4u);  c1[1] = m_ldf32(m, p1 + 4u);  c1[2] = m_ldf32(m, p2 + 4u);  c1[3] = 0.0f;
    c2[0] = m_ldf32(m, p0 + 8u);  c2[1] = m_ldf32(m, p1 + 8u);  c2[2] = m_ldf32(m, p2 + 8u);  c2[3] = 0.0f;
    c3[0] = m_ldf32(m, p0 + 12u); c3[1] = m_ldf32(m, p1 + 12u); c3[2] = m_ldf32(m, p2 + 12u); c3[3] = 0.0f;
}

ACNH_HOT void hle_game_028d8760(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x0_ctx = c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    // Frame matches ARM64: sp_va = saved_sp - 0x210, fp_va = sp_va + 0x200
    uint32_t sp_va = (uint32_t)(saved_sp - 0x210ull);
    uint32_t fp_va = sp_va + 0x200u;
    c->sp          = (uint64_t)sp_va;

    uint64_t dead_cb[4]  = { 0ull, 0ull, 0ull, 0ull };
    uint64_t alive_cb[4] = { 0ull, 0ull, 0ull, 0ull };

    uint32_t res_ptr = m_ldp32(m, x19 + 0x240u);
    if (m_ld64(m, res_ptr + 0x290u) != 0ull) {
        uint32_t p = m_ldp32(m, m_ldp32(m, m_ldp32(m, x19 + 0x4d0u)) + 0x28u);
        dead_cb[0]  = m_ld64(m, p + 0x40u);
        alive_cb[0] = m_ld64(m, p + 0x48u);
    }
    {
        uint32_t p = m_ldp32(m, x19 + 0x480u);
        if (p != 0u) { dead_cb[1] = m_ld64(m, p + 0x40u); alive_cb[1] = m_ld64(m, p + 0x48u); }
        p = m_ldp32(m, x19 + 0x470u);
        if (p != 0u) { dead_cb[2] = m_ld64(m, p + 0x40u); alive_cb[2] = m_ld64(m, p + 0x48u); }
        p = m_ldp32(m, x19 + 0x478u);
        if (p != 0u) { dead_cb[3] = m_ld64(m, p + 0x40u); alive_cb[3] = m_ld64(m, p + 0x48u); }
    }

    int has_dead_cb  = ((dead_cb[0]  | dead_cb[1]  | dead_cb[2]  | dead_cb[3])  != 0ull);
    int has_alive_cb = ((alive_cb[0] | alive_cb[1] | alive_cb[2] | alive_cb[3]) != 0ull);

    int32_t  max_ptcl = (int32_t)m_ld32(m, x19 + 0x28u);
    uint32_t alive_cnt = 0u;

    if (max_ptcl >= 1) {
        float eps_delta = m_ldf32(m, 0x039d62f0u); // 0.01f
        float hundred_f = m_ldf32(m, 0x039d6408u); // 100.0f

        int64_t  idx    = 0;
        uint32_t ch_off = 0u; // x20 = idx * 0x158
        for (;;) {
            uint32_t x23 = m_ldp32(m, x19 + 0xb0u) + (uint32_t)(idx << 5);
            if (m_ld32(m, x23) != 0u) {
                uint32_t ch_base = m_ldp32(m, x19 + 0xb8u);
                float    cur_t   = m_ldf32(m, x19 + 0x44u);
                uint32_t x25_b   = x23 + 8u;
                uint32_t x26_l   = x23 + 12u;
                float    birth_t = m_ldf32(m, x25_b);
                float    age     = cur_t - birth_t;
                float    life    = m_ldf32(m, x26_l);

                if (age >= life) {
                    // Dead particle path (lines 626-661)
                    if (has_dead_cb) {
                        uint32_t cb_arg = fp_va - 0xe0u;
                        m_st64(m, cb_arg + 0x00u, m_ld64(m, x23 + 0x10u));
                        m_st64(m, cb_arg + 0x08u, m_ld64(m, x23 + 0x18u));
                        m_st64(m, cb_arg + 0x10u, (uint64_t)x19);
                        m_stf32(m, cb_arg + 0x18u, age);
                        m_stf32(m, cb_arg + 0x1cu, life);
                        m_st32(m, cb_arg + 0x20u, (uint32_t)idx);
                        for (uint32_t ci = 0u; ci < 4u; ci++) {
                            if (dead_cb[ci] != 0ull) {
                                c->x[0] = (uint64_t)cb_arg;
                                guest_call(c, dead_cb[ci]);
                            }
                        }
                        uint32_t pslot = m_ldp32(m, x19 + 0xb0u) + (uint32_t)(idx << 5);
                        m_st64(m, pslot + 0x18u, 0ull);
                        m_st64(m, pslot + 0x10u, 0ull);
                    }
                    m_st32(m, x23, 0u);
                    // Note: falls through to follower update if *(x19 + 0x248) != 0,
                    // where *(x23) is now 0 -> immediately skips follower loop!
                } else {
                    // Alive particle path
                    uint32_t off16 = (uint32_t)(idx << 4);
                    uint32_t pos_p = m_ldp32(m, x19 + 0x1d0u) + off16;
                    uint32_t vel_p = m_ldp32(m, x19 + 0x1d8u) + off16;

                    float old_pos[4] = {
                        m_ldf32(m, pos_p + 0u), m_ldf32(m, pos_p + 4u),
                        m_ldf32(m, pos_p + 8u), 0.0f
                    };

                    // Populate stack slots for 0x028dfc50:
                    //   pos -> [fp - 0x90], vel -> [fp - 0xa0], birth -> [fp - 0x7c], life -> [fp - 0x80]
                    uint32_t st_pos   = fp_va - 0x90u;
                    uint32_t st_vel   = fp_va - 0xa0u;
                    uint32_t st_birth = fp_va - 0x7cu;
                    uint32_t st_life  = fp_va - 0x80u;

                    m_stf32(m, st_pos + 0u,  old_pos[0]);
                    m_stf32(m, st_pos + 4u,  old_pos[1]);
                    m_stf32(m, st_pos + 8u,  old_pos[2]);
                    m_st32(m,  st_pos + 12u, 0u);

                    m_st32(m, st_vel + 0u,  m_ld32(m, vel_p + 0u));
                    m_st32(m, st_vel + 4u,  m_ld32(m, vel_p + 4u));
                    m_st32(m, st_vel + 8u,  m_ld32(m, vel_p + 8u));
                    m_st32(m, st_vel + 12u, 0u);

                    m_stf32(m, st_birth, birth_t);
                    m_st32(m,  st_life,  m_ld32(m, x26_l));
                    m_st64(m,  sp_va,    (uint64_t)st_vel);

                    c->x[0] = x0_ctx;
                    c->x[1] = (uint64_t)st_pos;
                    c->x[2] = (uint64_t)st_vel;
                    c->x[3] = (uint64_t)st_birth;
                    c->x[4] = (uint64_t)st_life;
                    c->x[5] = (uint64_t)x19;
                    c->x[6] = (uint64_t)(uint32_t)idx;
                    c->x[7] = (uint64_t)st_pos;
                    v_set32(&c->v[0], f32_to_u32(age));
#ifndef GAME_HOT_HLE_STANDALONE
                    hle_game_028dfc50(c);
#else
                    guest_call(c, 0x028dfc50ull);
#endif

                    // Write back pos, vel, birth, life
                    float new_pos[4];
                    m_ld_f4(m, st_pos, new_pos);
                    pos_p = m_ldp32(m, x19 + 0x1d0u) + off16;
                    m_stf32(m, pos_p + 0u, new_pos[0]);
                    m_stf32(m, pos_p + 4u, new_pos[1]);
                    m_stf32(m, pos_p + 8u, new_pos[2]);

                    vel_p = m_ldp32(m, x19 + 0x1d8u) + off16;
                    m_st32(m, vel_p + 0u, m_ld32(m, st_vel + 0u));
                    m_st32(m, vel_p + 4u, m_ld32(m, st_vel + 4u));
                    m_st32(m, vel_p + 8u, m_ld32(m, st_vel + 8u));

                    uint32_t new_birth_u = m_ld32(m, st_birth);
                    uint32_t new_life_u  = m_ld32(m, st_life);
                    m_st32(m, x25_b, new_birth_u);
                    m_st32(m, x26_l, new_life_u);

                    if (has_alive_cb) {
                        uint32_t cb_arg = fp_va - 0xe0u;
                        uint32_t pslot  = m_ldp32(m, x19 + 0xb0u) + (uint32_t)(idx << 5);
                        m_st64(m, cb_arg + 0x00u, m_ld64(m, pslot + 0x10u));
                        m_st64(m, cb_arg + 0x08u, m_ld64(m, pslot + 0x18u));
                        m_st64(m, cb_arg + 0x10u, (uint64_t)x19);
                        m_stf32(m, cb_arg + 0x18u, age);
                        m_stf32(m, cb_arg + 0x1cu, life);
                        m_st32(m, cb_arg + 0x20u, (uint32_t)idx);
                        for (uint32_t ci = 0u; ci < 4u; ci++) {
                            if (alive_cb[ci] != 0ull) {
                                c->x[0] = (uint64_t)cb_arg;
                                guest_call(c, alive_cb[ci]);
                            }
                        }
                        pslot = m_ldp32(m, x19 + 0xb0u) + (uint32_t)(idx << 5);
                        m_st64(m, pslot + 0x10u, m_ld64(m, cb_arg));
                        new_life_u = m_ld32(m, x26_l);
                    }

                    // Store life into pos.w and birth into vel.w
                    m_st32(m, m_ldp32(m, x19 + 0x1d0u) + off16 + 12u, new_life_u);
                    m_st32(m, m_ldp32(m, x19 + 0x1d8u) + off16 + 12u, m_ld32(m, x25_b));

                    // Position delta check
                    float dx = m_ldf32(m, st_pos + 0u) - old_pos[0];
                    float dy = m_ldf32(m, st_pos + 4u) - old_pos[1];
                    float dz = m_ldf32(m, st_pos + 8u) - old_pos[2];
                    if (fabsf(dx) > eps_delta || fabsf(dy) > eps_delta || fabsf(dz) > eps_delta) {
                        uint32_t dp = m_ldp32(m, x19 + 0x1e0u) + off16;
                        m_stf32(m, dp + 0u, dx);
                        m_stf32(m, dp + 4u, dy);
                        m_stf32(m, dp + 8u, dz);
                    }

                    // Child emitter spawn loop (lines 197-511)
                    int32_t ch_cnt = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u);
                    if (ch_cnt >= 1) {
                        uint32_t age_ptr = ch_base + ch_off + 0x80u;
                        for (int64_t ci = 0; ; ) {
                            uint32_t x22_c = m_ldp32(m, ch_base + ch_off + (uint32_t)(ci << 3));
                            if (x22_c == 0u) break;
                            if (m_ld64(m, x22_c + 0x98u) != 0ull) {
                                uint32_t x25_cfg = m_ldp32(m, x22_c + 0xa0u);
                                if (m_ld8(m, x25_cfg + 0x82cu) == 0u && m_ld32(m, x23) != 0u) {
                                    float ch_age = m_ldf32(m, age_ptr);
                                    if (m_ldf32(m, x22_c + 0x44u) == 0.0f) {
                                        if (m_ld8(m, m_ldp32(m, x22_c + 0x240u) + 2u) != 0u) {
                                            // Call 0x028d7340(?, fp-0xe0, sp+0xe0, x22_c)
                                            // Note: x0 is untouched from prior call/state, pass current c->x[0]
                                            c->x[1] = (uint64_t)(fp_va - 0xe0u);
                                            c->x[2] = (uint64_t)(sp_va + 0xe0u);
                                            c->x[3] = (uint64_t)x22_c;
                                            guest_call(c, 0x028d7340ull);
                                            m_copy_u64s(m, x22_c + 0x3d0u, fp_va - 0xe0u, 8u);
                                            m_copy_u64s(m, x22_c + 0x410u, sp_va + 0xe0u, 8u);
                                        } else {
                                            vfx_copy_mat34_x2(m, x22_c);
                                        }
                                    }

                                    float rate_pct = ((float)m_ld32(m, x25_cfg + 0x840u)) / hundred_f;
                                    float cur_life = m_ldf32(m, x26_l);
                                    float thresh   = cur_life * rate_pct;
                                    if (!(thresh > ch_age)) {
                                        uint32_t flag_p = ch_base + 0x148u + ch_off + (uint32_t)ci;
                                        int do_emit = 1;
                                        if (m_ld8(m, x25_cfg + 0x838u) != 0u) {
                                            float end_t = thresh + (float)m_ld32(m, x25_cfg + 0x844u);
                                            if (!(end_t > ch_age) && m_ld8(m, flag_p) != 0u) {
                                                do_emit = 0;
                                            }
                                        } else {
                                            if (!(cur_life > ch_age) && m_ld8(m, x22_c) != 0u && m_ld8(m, flag_p) != 0u) {
                                                do_emit = 0;
                                            }
                                        }

                                        if (do_emit) {
                                            uint32_t pp = m_ldp32(m, x19 + 0x1d0u) + off16;
                                            uint32_t vp = m_ldp32(m, x19 + 0x1d8u) + off16;
                                            Vec4f cpos = { m_ldf32(m, pp + 0u), m_ldf32(m, pp + 4u), m_ldf32(m, pp + 8u), 0.0f };
                                            Vec4f cvel = { m_ldf32(m, vp + 0u), m_ldf32(m, vp + 4u), m_ldf32(m, vp + 8u), 0.0f };

                                            if (m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x793u) == 1u) {
                                                Vec4f pm0, pm1, pm2, pm3, tp, tv, z4 = { 0.0f, 0.0f, 0.0f, 0.0f };
                                                vfx_load_ptcl_mat4(m, x19, off16, pm0, pm1, pm2, pm3);
                                                v4_mul_s(tp, pm0, cpos[0]);
                                                v4_mla_s(tp, pm1, cpos[1]);
                                                v4_mla_s(tp, pm2, cpos[2]);
                                                v4_add(cpos, tp, pm3);

                                                v4_mul_s(tv, pm0, cvel[0]);
                                                v4_mla_s(tv, pm1, cvel[1]);
                                                v4_mla_s(tv, pm2, cvel[2]);
                                                v4_add(cvel, tv, z4);
                                            }

                                            m_st_f4(m, fp_va - 0xe0u, cpos);
                                            m_st_f4(m, sp_va + 0xe0u, cvel);
                                            m_st64(m, x22_c + 0x678u, (uint64_t)(fp_va - 0xe0u));
                                            m_st64(m, x22_c + 0x680u, (uint64_t)(sp_va + 0xe0u));
                                            m_st32(m, x22_c + 0x688u, (uint32_t)idx);

                                            if (ch_age != 0.0f && m_ld8(m, x25_cfg + 0x83au) != 0u) {
                                                uint32_t dp = m_ldp32(m, x19 + 0x1e0u) + off16;
                                                m_st32(m, x22_c + 0x460u, m_ld32(m, dp + 0u));
                                                m_st32(m, x22_c + 0x464u, m_ld32(m, dp + 4u));
                                                m_st32(m, x22_c + 0x468u, m_ld32(m, dp + 8u));
                                                m_st32(m, x22_c + 0x46cu, 0u);
                                            }

                                            uint32_t ch_slot = ch_base + ch_off + (uint32_t)(ci << 2);
                                            float    step_t  = m_ldf32(m, x19 + 0x48u);

                                            if (m_ld8(m, m_ldp32(m, x22_c + 0xa0u) + 0x793u) == 1u &&
                                                m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x793u) != 1u) {
                                                vfx_copy_mat34_x2(m, x22_c);
                                                Vec4f A0, A1, A2, A3, B0, B1, B2, B3, R0, R1, R2, R3;
                                                // Matrix 1: [x19 + 0x3d0] * [x22_c + 0x3d0] -> [x22_c + 0x3d0]
                                                m_ld_f4(m, x19   + 0x3d0u, A0); m_ld_f4(m, x19   + 0x3e0u, A1);
                                                m_ld_f4(m, x19   + 0x3f0u, A2); m_ld_f4(m, x19   + 0x400u, A3);
                                                m_ld_f4(m, x22_c + 0x3d0u, B0); m_ld_f4(m, x22_c + 0x3e0u, B1);
                                                m_ld_f4(m, x22_c + 0x3f0u, B2); m_ld_f4(m, x22_c + 0x400u, B3);
                                                v4_mul_s(R0, A0, B0[0]); v4_mla_s(R0, A1, B0[1]); v4_mla_s(R0, A2, B0[2]);
                                                v4_mul_s(R1, A0, B1[0]); v4_mla_s(R1, A1, B1[1]); v4_mla_s(R1, A2, B1[2]);
                                                v4_mul_s(R2, A0, B2[0]); v4_mla_s(R2, A1, B2[1]); v4_mla_s(R2, A2, B2[2]);
                                                v4_mul_s(R3, A0, B3[0]); v4_mla_s(R3, A1, B3[1]); v4_mla_s(R3, A2, B3[2]); v4_add(R3, A3, R3);
                                                m_st_f4(m, x22_c + 0x3d0u, R0); m_st_f4(m, x22_c + 0x3e0u, R1);
                                                m_st_f4(m, x22_c + 0x3f0u, R2); m_st_f4(m, x22_c + 0x400u, R3);

                                                // Matrix 2: [x19 + 0x410] * [x22_c + 0x410] -> [x22_c + 0x410]
                                                m_ld_f4(m, x19   + 0x410u, A0); m_ld_f4(m, x19   + 0x420u, A1);
                                                m_ld_f4(m, x19   + 0x430u, A2); m_ld_f4(m, x19   + 0x440u, A3);
                                                m_ld_f4(m, x22_c + 0x410u, B0); m_ld_f4(m, x22_c + 0x420u, B1);
                                                m_ld_f4(m, x22_c + 0x430u, B2); m_ld_f4(m, x22_c + 0x440u, B3);
                                                v4_mul_s(R0, A0, B0[0]); v4_mla_s(R0, A1, B0[1]); v4_mla_s(R0, A2, B0[2]);
                                                v4_mul_s(R1, A0, B1[0]); v4_mla_s(R1, A1, B1[1]); v4_mla_s(R1, A2, B1[2]);
                                                v4_mul_s(R2, A0, B2[0]); v4_mla_s(R2, A1, B2[1]); v4_mla_s(R2, A2, B2[2]);
                                                v4_mul_s(R3, A0, B3[0]); v4_mla_s(R3, A1, B3[1]); v4_mla_s(R3, A2, B3[2]); v4_add(R3, A3, R3);
                                                m_st_f4(m, x22_c + 0x410u, R0); m_st_f4(m, x22_c + 0x420u, R1);
                                                m_st_f4(m, x22_c + 0x430u, R2); m_st_f4(m, x22_c + 0x440u, R3);
                                            }

                                            c->x[0] = m_ld64(m, x22_c + 0x98u);
                                            c->x[1] = (uint64_t)(ch_slot + 0x88u);
                                            c->x[2] = (uint64_t)(ch_slot + 0xc8u);
                                            c->x[3] = (uint64_t)(ch_slot + 0x108u);
                                            c->x[4] = (uint64_t)flag_p;
                                            c->x[5] = (uint64_t)x22_c;
                                            v_set32(&c->v[0], f32_to_u32(step_t));
#ifndef GAME_HOT_HLE_STANDALONE
                                            hle_game_028d75e0(c);
#else
                                            guest_call(c, 0x028d75e0ull);
#endif

                                            m_st32(m, x22_c + 0x688u, 0xffffffffu);
                                            m_st64(m, x22_c + 0x678u, 0ull);
                                            m_st64(m, x22_c + 0x680u, 0ull);
                                        }
                                    }
                                }
                            }
                            ci++;
                            int32_t lim = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u);
                            if (ci >= (int64_t)lim) break;
                        }
                    }

                    alive_cnt++;

                    // Child follower update loop (lines 517-625)
                    if (m_ld64(m, x19 + 0x248u) != 0ull && m_ld32(m, x23) != 0u) {
                        int32_t fl_cnt = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u);
                        if (fl_cnt >= 1) {
                            uint32_t ch_row = ch_base + ch_off;
                            for (int64_t fi = 0; ; ) {
                                uint32_t x10_c = m_ldp32(m, ch_row + (uint32_t)(fi << 3));
                                if (x10_c != 0u) {
                                    uint32_t desc = m_ldp32(m, x19 + 0x248u + (uint32_t)(fi << 3));
                                    if (m_ld8(m, m_ldp32(m, desc + 0x10u) + 0x82cu) != 0u &&
                                        m_ld64(m, x10_c + 0x98u) != 0ull &&
                                        m_ld32(m, x10_c + 0x5e8u) == m_ld32(m, x19 + 0x14u)) {
                                        m_stf32(m, x10_c + 0x5fcu, m_ldf32(m, x19 + 0x44u) - m_ldf32(m, x25_b));
                                        m_st32(m,  x10_c + 0x5f4u, m_ld32(m, x26_l));

                                        uint8_t fl_mode = m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x793u);
                                        uint32_t pp2 = m_ldp32(m, x19 + 0x1d0u) + off16;
                                        Vec4f fpos = { m_ldf32(m, pp2 + 0u), m_ldf32(m, pp2 + 4u), m_ldf32(m, pp2 + 8u), 0.0f };

                                        if (fl_mode != 0u && m_ld64(m, x19 + 0x210u) != 0ull &&
                                            idx <= (int64_t)(int32_t)m_ld32(m, x19 + 0x28u)) {
                                            Vec4f pm0, pm1, pm2, pm3;
                                            vfx_load_ptcl_mat4(m, x19, off16, pm0, pm1, pm2, pm3);
                                            m_st_f4(m, sp_va + 0x80u, pm0);
                                            m_st_f4(m, sp_va + 0x70u, pm1);
                                            m_st_f4(m, sp_va + 0x60u, pm2);
                                            m_st_f4(m, sp_va + 0x50u, pm3);
                                        }
                                        if (fl_mode == 1u) {
                                            Vec4f pm0, pm1, pm2, pm3, tp;
                                            m_ld_f4(m, sp_va + 0x80u, pm0);
                                            m_ld_f4(m, sp_va + 0x70u, pm1);
                                            m_ld_f4(m, sp_va + 0x60u, pm2);
                                            m_ld_f4(m, sp_va + 0x50u, pm3);
                                            v4_mul_s(tp, pm0, fpos[0]);
                                            v4_mla_s(tp, pm1, fpos[1]);
                                            v4_mla_s(tp, pm2, fpos[2]);
                                            v4_add(fpos, pm3, tp);
                                        }
                                        m_st_f4(m, x10_c + 0x650u, fpos);

                                        uint32_t vp2 = m_ldp32(m, x19 + 0x1d8u) + off16;
                                        float vx2 = m_ldf32(m, vp2 + 0u);
                                        float vy2 = m_ldf32(m, vp2 + 4u);
                                        float vz2 = m_ldf32(m, vp2 + 8u);
                                        Vec4f m41, m42, m43, fvel;
                                        m_ld_f4(m, x19 + 0x410u, m41);
                                        m_ld_f4(m, x19 + 0x420u, m42);
                                        m_ld_f4(m, x19 + 0x430u, m43);
                                        v4_mul_s(fvel, m41, vx2);
                                        v4_mla_s(fvel, m42, vy2);
                                        v4_mla_s(fvel, m43, vz2);
                                        m_st_f4(m, x10_c + 0x660u, fvel);
                                    }
                                }
                                fi++;
                                int32_t lim = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u);
                                if (fi >= (int64_t)lim) break;
                            }
                        }
                    }
                }
            }

            int64_t lim = (int64_t)(int32_t)m_ld32(m, x19 + 0x28u);
            idx++;
            ch_off += 0x158u;
            if (idx >= lim) break;
        }
    }

    uint32_t copy_cnt;
    if (alive_cnt != 0u) {
        copy_cnt = m_ld32(m, x19 + 0x28u);
        m_st32(m, x19 + 0x2cu, alive_cnt);
    } else {
        copy_cnt = 0u;
        m_st32(m, x19 + 0x28u, 0u);
        m_st32(m, x19 + 0x2cu, 0u);
        m_st32(m, x19 + 0x234u, 0u);
    }

    if (m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x792u) == 0u) {
        uint32_t gpu_buf = m_ldp32(m, x19 + 0xc0u);
        size_t   nbytes  = (size_t)((int64_t)(int32_t)copy_cnt << 4);
        if (nbytes != 0u) {
            memcpy(m + m_ldp32(m, gpu_buf + 0x00u), m + m_ldp32(m, x19 + 0x1d0u), nbytes);
            memcpy(m + m_ldp32(m, gpu_buf + 0x08u), m + m_ldp32(m, x19 + 0x1d8u), nbytes);
            memcpy(m + m_ldp32(m, gpu_buf + 0x10u), m + m_ldp32(m, x19 + 0x1e0u), nbytes);
            memcpy(m + m_ldp32(m, gpu_buf + 0x20u), m + m_ldp32(m, x19 + 0x1f0u), nbytes);
            memcpy(m + m_ldp32(m, gpu_buf + 0x18u), m + m_ldp32(m, x19 + 0x1e8u), nbytes);
            memcpy(m + m_ldp32(m, gpu_buf + 0x28u), m + m_ldp32(m, x19 + 0x1f8u), nbytes);

            uint32_t dst30 = m_ldp32(m, gpu_buf + 0x30u);
            if (dst30 != 0u) {
                memcpy(m + dst30,                         m + m_ldp32(m, x19 + 0x200u), nbytes);
                memcpy(m + m_ldp32(m, gpu_buf + 0x38u),   m + m_ldp32(m, x19 + 0x208u), nbytes);
            }
            uint32_t dst40 = m_ldp32(m, gpu_buf + 0x40u);
            if (dst40 != 0u) {
                memcpy(m + dst40,                         m + m_ldp32(m, x19 + 0x210u), nbytes);
                memcpy(m + m_ldp32(m, gpu_buf + 0x48u),   m + m_ldp32(m, x19 + 0x218u), nbytes);
                memcpy(m + m_ldp32(m, gpu_buf + 0x50u),   m + m_ldp32(m, x19 + 0x220u), nbytes);
            }
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t5_table[] = {
    { 0x02963080u, hle_game_02963080, "game_02963080" }, // #6 hottest: g3d skeleton matrix palette
    { 0x02aa72f0u, hle_game_02aa72f0, "game_02aa72f0" }, // #40: occlusion polygon plane clipper (pure leaf)
    { 0x01202000u, hle_game_01202000, "game_01202000" }, // #2 hottest: BCSV hot table search (pure leaf)
    { 0x0171abb0u, hle_game_0171abb0, "game_0171abb0" }, // #1 hottest: field wind/foliage + 2x 3x3 inv
    { 0x02aa4a40u, hle_game_02aa4a40, "game_02aa4a40" }, // #36: LiSPSM / occlusion 4x4 matrix builder
    { 0x028d8760u, hle_game_028d8760, "game_028d8760" }, // #3 hottest: nn::vfx particle update + 11 memcpys
};

const GameHotHleEntry *game_hot_hle_t5_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t5_table) / sizeof(g_game_hot_hle_t5_table[0]));
    }
    return g_game_hot_hle_t5_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t5_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t5_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
