// Native C HLE implementations of Tier-9A ACNH v1.0.0 dense-island math/SIMD & worker hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla/fmls instructions explicitly use fmaf().
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t9.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "game_hot_hle_t2.h"
#include "game_hot_hle_t6.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t9_sqrtf_raw(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t9_sqrtf_raw(float x) { return sqrtf(x); }
#endif

// Prevent GCC/Clang from altering libm calls across fp-contract
static __attribute__((noinline)) float t9_expf_exact(float x) { return expf(x); }
static __attribute__((noinline)) float t9_powf_exact(float a, float b) { return powf(a, b); }

// ============================================================================
// Common endian-safe & ARM64-exact scalar/SIMD helpers (32-bit compact guest VA)
// ============================================================================

static inline uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
static inline uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
static inline uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
static inline uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
static inline uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }
static inline float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }

static inline void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
static inline void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
static inline void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
static inline void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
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

// Exact AArch64 FNEG (bitwise sign flip) & FABS (clear sign bit)
static inline float arm_fneg_f32(float a) {
    return u32_to_f32(f32_to_u32(a) ^ 0x80000000u);
}

static inline float arm_fabs_f32(float a) {
    return u32_to_f32(f32_to_u32(a) & 0x7fffffffu);
}

// Exact AArch64 FNMUL: -(a * b), with 0*inf -> +qNaN
static inline float arm_fnmul_f32(float a, float b) {
    float p = a * b;
    if (isnan(p) && !isnan(a) && !isnan(b)) {
        return u32_to_f32(0x7fc00000u);
    }
    return u32_to_f32(f32_to_u32(p) ^ 0x80000000u);
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_i32_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FSQRT with NaN fallback to PLT sqrtf (0x0320e570)
static inline float arm_fsqrt_f32(Cpu *c, float x) {
    float r = t9_sqrtf_raw(x);
    if (__builtin_expect(r == r, 1)) return r;
    v_set32(&c->v[0], f32_to_u32(x));
    guest_call(c, 0x0320e570ull);
    return v_getf32(&c->v[0], 0);
}

// Exact AArch64 FRECPE / FRECPS / FRSQRTE / FRSQRTS (float32, RN default)
static const uint8_t t9_recip_tab[256] = {
    255, 253, 251, 249, 247, 245, 243, 241, 240, 238, 236, 234, 232, 230, 229, 227,
    225, 223, 221, 220, 218, 216, 215, 213, 211, 210, 208, 206, 205, 203, 201, 200,
    198, 197, 195, 194, 192, 191, 189, 188, 186, 185, 183, 182, 180, 179, 177, 176,
    174, 173, 172, 170, 169, 167, 166, 165, 163, 162, 161, 159, 158, 157, 156, 154,
    153, 152, 150, 149, 148, 147, 145, 144, 143, 142, 141, 139, 138, 137, 136, 135,
    134, 132, 131, 130, 129, 128, 127, 126, 124, 123, 122, 121, 120, 119, 118, 117,
    116, 115, 114, 113, 112, 111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101,
    100,  99,  98,  97,  96,  95,  94,  93,  92,  91,  90,  89,  88,  88,  87,  86,
     85,  84,  83,  82,  81,  81,  80,  79,  78,  77,  76,  75,  75,  74,  73,  72,
     71,  70,  70,  69,  68,  67,  66,  66,  65,  64,  63,  63,  62,  61,  60,  59,
     59,  58,  57,  56,  56,  55,  54,  53,  53,  52,  51,  51,  50,  49,  48,  48,
     47,  46,  46,  45,  44,  44,  43,  42,  42,  41,  40,  40,  39,  38,  38,  37,
     36,  36,  35,  34,  34,  33,  32,  32,  31,  30,  30,  29,  29,  28,  27,  27,
     26,  26,  25,  24,  24,  23,  23,  22,  21,  21,  20,  20,  19,  18,  18,  17,
     17,  16,  16,  15,  15,  14,  13,  13,  12,  12,  11,  11,  10,  10,   9,   9,
      8,   7,   7,   6,   6,   5,   5,   4,   4,   3,   3,   2,   2,   1,   1,   0,
};

static const uint8_t t9_rsqrt_tab[384] = {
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

static inline float arm_frecpe_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u);
    if (mag == 0x7f800000u) return u32_to_f32(s);
    if (mag == 0u) return u32_to_f32(s | 0x7f800000u);
    if (mag < (1u << 21)) return u32_to_f32(s | 0x7f800000u);
    int32_t  e    = (int32_t)(mag >> 23);
    uint32_t frac = mag & 0x7fffffu;
    if (e == 0) {
        if (!(frac >> 22)) { e = -1; frac = (frac << 2) & 0x7fffffu; }
        else               {         frac = (frac << 1) & 0x7fffffu; }
    }
    int32_t  re  = 253 - e;
    uint32_t est = (uint32_t)t9_recip_tab[frac >> 15];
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
    return fmaf(arm_fneg_f32(a), b, 2.0f);
}

static inline float arm_frsqrte_f32(float a) {
    uint32_t x   = f32_to_u32(a);
    uint32_t s   = x & 0x80000000u;
    uint32_t mag = x & 0x7fffffffu;
    if (mag > 0x7f800000u) return u32_to_f32(x | 0x00400000u);
    if (mag == 0u)         return u32_to_f32(s | 0x7f800000u);
    if (s)                 return u32_to_f32(0x7fc00000u);
    if (mag == 0x7f800000u) return 0.0f;
    int32_t  e    = (int32_t)(x >> 23);
    uint32_t frac = x & 0x7fffffu;
    if (e == 0) {
        while (!(frac >> 22)) { frac <<= 1; e--; }
        frac = (frac << 1) & 0x7fffffu;
    }
    int      scaled = (e & 1) ? (128 | (int)(frac >> 16)) : (256 | (int)(frac >> 15));
    int32_t  re     = (380 - e) / 2;
    uint32_t est    = (uint32_t)t9_rsqrt_tab[scaled - 128];
    return u32_to_f32(((uint32_t)re << 23) | (est << 15));
}

static inline float arm_frsqrts_f32(float a, float b) {
    uint32_t ua = f32_to_u32(a) & 0x7fffffffu;
    uint32_t ub = f32_to_u32(b) & 0x7fffffffu;
    if ((ua == 0x7f800000u && ub == 0u) || (ua == 0u && ub == 0x7f800000u)) {
        return 1.5f;
    }
    if (ua >= 0x01000000u) return fmaf(arm_fneg_f32(a) * 0.5f, b, 1.5f);
    if (ub >= 0x01000000u) return fmaf(arm_fneg_f32(a), b * 0.5f, 1.5f);
    return fmaf(arm_fneg_f32(a), b, 3.0f) * 0.5f;
}

static inline float arm_nr_recip_f32(float det) {
    float rc = arm_frecpe_f32(det);
    rc = rc * arm_frecps_f32(rc, det);
    return rc * arm_frecps_f32(rc, det);
}

static inline float arm_nr_rsqrt_f32(float d) {
    float r = arm_frsqrte_f32(d);
    r = r * arm_frsqrts_f32(r, r * d);
    return r * arm_frsqrts_f32(r, d * r);
}

// Bit-exact NEON 4x4 Cramer's-rule matrix inverse matching nn::util::Matrix4x4::Invert
// (noinline prevents constant-folding VT[3]={0,0,0,1} signed-zero paths AND cuts L1I size 3x on PPC32)
static __attribute__((noinline)) void nn_mat44_invert_neon(const float r[4][4], float inv[4][4]) {
    float A[4][4], B[4][4], C[4][4];
    for (int i = 0; i < 4; i++) {
        A[i][0] = r[i][1]; A[i][1] = r[i][0]; A[i][2] = r[i][0]; A[i][3] = r[i][0];
        B[i][0] = r[i][2]; B[i][1] = r[i][2]; B[i][2] = r[i][1]; B[i][3] = r[i][1];
        C[i][0] = r[i][3]; C[i][1] = r[i][3]; C[i][2] = r[i][3]; C[i][3] = r[i][2];
    }

    float fac0[4], fac1[4], fac2[4], fac3[4], fac4[4], fac5[4];
    for (int k = 0; k < 4; k++) {
        fac0[k] = (B[2][k] * C[3][k]) - (C[2][k] * B[3][k]);
        fac1[k] = (A[2][k] * C[3][k]) - (A[3][k] * C[2][k]);
        fac2[k] = (A[2][k] * B[3][k]) - (A[3][k] * B[2][k]);
        fac3[k] = (C[1][k] * B[0][k]) - (C[0][k] * B[1][k]);
        fac4[k] = (C[1][k] * A[0][k]) - (C[0][k] * A[1][k]);
        fac5[k] = (A[0][k] * B[1][k]) - (A[1][k] * B[0][k]);
    }

    float c0[4], c1[4], c2[4], c3[4];
    for (int k = 0; k < 4; k++) {
        float t0 = fmaf(-B[1][k], fac1[k], A[1][k] * fac0[k]);
        float v0 = fmaf(fac2[k], C[1][k], t0);
        c0[k] = (k & 1) ? arm_fneg_f32(v0) : v0;

        float t1 = fmaf(-B[0][k], fac1[k], A[0][k] * fac0[k]);
        float v1 = fmaf(fac2[k], C[0][k], t1);
        c1[k] = (k & 1) ? v1 : arm_fneg_f32(v1);

        float t2 = fmaf(-B[3][k], fac4[k], A[3][k] * fac3[k]);
        float v2 = fmaf(fac5[k], C[3][k], t2);
        c2[k] = (k & 1) ? arm_fneg_f32(v2) : v2;

        float t3 = fmaf(-B[2][k], fac4[k], A[2][k] * fac3[k]);
        float v3 = fmaf(fac5[k], C[2][k], t3);
        c3[k] = (k & 1) ? v3 : arm_fneg_f32(v3);
    }

    float p0 = r[0][0] * c0[0];
    float p1 = r[0][1] * c0[1];
    float p2 = r[0][2] * c0[2];
    float p3 = r[0][3] * c0[3];
    float det = (p2 + p0) + (p3 + p1);

    if (det == 0.0f) {
        for (int i = 0; i < 4; i++) {
            for (int k = 0; k < 4; k++) inv[i][k] = 0.0f;
        }
        return;
    }

    float inv_det = arm_nr_recip_f32(det);
    for (int k = 0; k < 4; k++) {
        inv[0][k] = inv_det * c0[k];
        inv[1][k] = inv_det * c1[k];
        inv[2][k] = c2[k] * inv_det;
        inv[3][k] = c3[k] * inv_det;
    }
}

// Bit-exact NEON 3x3 matrix inverse matching nn::util::Matrix3x4::Invert (rotation part)
static inline void nn_mat33_invert_neon(const float r0[4], const float r1[4], const float r2[4],
                                        float ic0[4], float ic1[4], float ic2[4], float *out_det) {
    float r1_1203[4] = { r1[1], r1[2], r1[0], r1[3] };
    float r2_2013[4] = { r2[2], r2[0], r2[1], r2[3] };
    float r1_2013[4] = { r1[2], r1[0], r1[1], r1[3] };
    float r2_1203[4] = { r2[1], r2[2], r2[0], r2[3] };

    float tc[4];
    for (int k = 0; k < 4; k++) {
        float ta = (r0[k] * r1_1203[k]) * r2_2013[k];
        float tb = (r0[k] * r1_2013[k]) * r2_1203[k];
        tc[k] = ta - tb;
    }

    float det = (tc[0] + tc[1]) + (tc[2] + tc[3]);
    *out_det = det;
    float inv_det = arm_nr_recip_f32(det);

    float c0_1203[4] = { r1[0], r2[0], r0[0], 0.0f };
    float c0_2013[4] = { r2[0], r0[0], r1[0], 0.0f };
    float c1_1203[4] = { r1[1], r2[1], r0[1], 0.0f };
    float c1_2013[4] = { r2[1], r0[1], r1[1], 0.0f };
    float c2_1203[4] = { r1[2], r2[2], r0[2], 0.0f };
    float c2_2013[4] = { r2[2], r0[2], r1[2], 0.0f };

    for (int k = 0; k < 4; k++) {
        ic0[k] = inv_det * fmaf(-c2_1203[k], c1_2013[k], c1_1203[k] * c2_2013[k]);
        ic1[k] = inv_det * fmaf(-c0_1203[k], c2_2013[k], c2_1203[k] * c0_2013[k]);
        ic2[k] = inv_det * fmaf(-c1_1203[k], c0_2013[k], c1_2013[k] * c0_1203[k]);
    }
}

// ============================================================================
// 1. 0x02b54cb0: nn::vfx::ViewParam::Set (548 insns, 453 NEON, 0 BL, 0 BLR — PURE LEAF!)
// ============================================================================

ACNH_HOT void hle_game_02b54cb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t out = (uint32_t)c->x[0];
    uint32_t vp  = (uint32_t)c->x[1];
    uint32_t pp  = (uint32_t)c->x[2];
    uint32_t cp  = (uint32_t)c->x[3];

    float s0 = v_getf32(&c->v[0], 0);
    float s1 = v_getf32(&c->v[1], 0);
    uint32_t s2_u = v_get32(&c->v[2], 0);
    uint32_t s3_u = v_get32(&c->v[3], 0);
    uint32_t s4_u = v_get32(&c->v[4], 0);

    m_st32(m, out + 0x1f0u, s2_u);
    m_st32(m, out + 0x1f4u, s3_u);
    m_st32(m, out + 0x1f8u, s4_u);
    m_st32(m, out + 0x1fcu, 0u);

    // Load 4x4 proj (P) and store transposed PT at out + 0x40..0x7f
    float P[4][4], PT[4][4];
    for (int i = 0; i < 4; i++) {
        m_ld_f4(m, pp + (uint32_t)(i << 4), P[i]);
    }
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            PT[col][row] = P[row][col];
        }
        m_st_f4(m, out + 0x40u + (uint32_t)(col << 4), PT[col]);
    }

    // Load 4x4 view (V), save forward vector, force column 3 to (0, 0, 0, 1)
    float V[4][4], VT[4][4];
    for (int i = 0; i < 4; i++) {
        m_ld_f4(m, vp + (uint32_t)(i << 4), V[i]);
    }
    uint32_t fwd0 = f32_to_u32(V[0][2]);
    uint32_t fwd1 = f32_to_u32(V[1][2]);
    uint32_t fwd2 = f32_to_u32(V[2][2]);

    V[0][3] = 0.0f;
    V[1][3] = 0.0f;
    V[2][3] = 0.0f;
    V[3][3] = 1.0f;

    // Store VT (transpose of V_fix) at out + 0x00..0x3f
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            VT[col][row] = V[row][col];
        }
        m_st_f4(m, out + (uint32_t)(col << 4), VT[col]);
    }

    // Compute VP = VT * P in exact fmul + 3x fmla order, store at out + 0x80..0xbf
    float VP[4][4];
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < 4; i++) {
            float acc = VT[0][i] * P[0][j];
            acc = fmaf(VT[1][i], P[1][j], acc);
            acc = fmaf(VT[2][i], P[2][j], acc);
            acc = fmaf(VT[3][i], P[3][j], acc);
            VP[j][i] = acc;
        }
        m_st_f4(m, out + 0x80u + (uint32_t)(j << 4), VP[j]);
    }

    // Invert VT -> store transposed at out + 0xc0..0xff
    float invV[4][4];
    nn_mat44_invert_neon(VT, invV);
    for (int col = 0; col < 4; col++) {
        uint32_t d = out + 0xc0u + (uint32_t)(col << 4);
        m_stf32(m, d + 0u,  invV[0][col]);
        m_stf32(m, d + 4u,  invV[1][col]);
        m_stf32(m, d + 8u,  invV[2][col]);
        m_stf32(m, d + 12u, invV[3][col]);
    }

    // Invert PT -> store transposed at out + 0x100..0x13f
    float invP[4][4];
    nn_mat44_invert_neon(PT, invP);
    for (int col = 0; col < 4; col++) {
        uint32_t d = out + 0x100u + (uint32_t)(col << 4);
        m_stf32(m, d + 0u,  invP[0][col]);
        m_stf32(m, d + 4u,  invP[1][col]);
        m_stf32(m, d + 8u,  invP[2][col]);
        m_stf32(m, d + 12u, invP[3][col]);
    }

    // Transpose VP -> invert -> store UNTRANSPOSED at out + 0x140..0x17f
    float VPT[4][4], invVP[4][4];
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            VPT[col][row] = VP[row][col];
        }
    }
    nn_mat44_invert_neon(VPT, invVP);
    for (int i = 0; i < 4; i++) {
        m_st_f4(m, out + 0x140u + (uint32_t)(i << 4), invVP[i]);
    }

    // Rotation-only view matrix at out + 0x180..0x1bf
    m_st_f4(m, out + 0x180u, V[0]);
    m_st_f4(m, out + 0x190u, V[1]);
    m_st_f4(m, out + 0x1a0u, V[2]);
    m_st64(m,  out + 0x1b0u, 0ull);
    m_st64(m,  out + 0x1b8u, 0x3f80000000000000ull);

    // Forward vector at out + 0x1c0..0x1cf
    m_st32(m, out + 0x1c0u, fwd0);
    m_st32(m, out + 0x1c4u, fwd1);
    m_st32(m, out + 0x1c8u, fwd2);
    m_st32(m, out + 0x1ccu, 0u);

    // Camera pos at out + 0x1d0..0x1df
    m_st64(m, out + 0x1d0u, m_ld64(m, cp));
    m_st32(m, out + 0x1d8u, m_ld32(m, cp + 8u));
    m_st32(m, out + 0x1dcu, 0u);

    // Near/far params at out + 0x1e0..0x1ef
    m_stf32(m, out + 0x1e0u, s0);
    m_stf32(m, out + 0x1e4u, s1);
    m_stf32(m, out + 0x1e8u, s0 * s1);
    m_stf32(m, out + 0x1ecu, s1 - s0);
}

// ============================================================================
// 2. 0x02aa8250: agl::sdw::DepthShadow LiSPSM frustum/cascade math (751 insns)
// ============================================================================

ACNH_HOT void hle_game_02aa8250(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    float    s0  = v_getf32(&c->v[0], 0);
    float    s1  = v_getf32(&c->v[1], 0);

    float p22 = m_ldf32(m, x2 + 0x28u);
    float p23 = m_ldf32(m, x2 + 0x2cu);
    float p32 = m_ldf32(m, x2 + 0x38u);
    float p33 = m_ldf32(m, x2 + 0x3cu);

    float z0 = (p23 - (p22 * s0)) / (p33 - (p32 * s0));
    float z1 = (p23 - (p22 * s1)) / (p33 - (p32 * s1));

    const float ndc[8][3] = {
        { -1.0f, -1.0f, z0 },
        {  1.0f, -1.0f, z0 },
        {  1.0f,  1.0f, z0 },
        { -1.0f,  1.0f, z0 },
        { -1.0f, -1.0f, z1 },
        {  1.0f, -1.0f, z1 },
        {  1.0f,  1.0f, z1 },
        { -1.0f,  1.0f, z1 },
    };

    // Allocate 0x70 bytes on guest stack for inv_view (sp+0x00, 48B) and inv_proj (sp+0x30, 64B)
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = (uint64_t)(sp_va + 0x30u);
    c->x[1] = (uint64_t)x2;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_029a8a10(c);
#else
    guest_call(c, 0x029a8a10ull);
#endif

    c->x[0] = (uint64_t)sp_va;
    c->x[1] = (uint64_t)x20;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01058f00(c);
#else
    guest_call(c, 0x01058f00ull);
#endif

    float ip00 = m_ldf32(m, sp_va + 0x30u), ip01 = m_ldf32(m, sp_va + 0x34u);
    float ip02 = m_ldf32(m, sp_va + 0x38u), ip03 = m_ldf32(m, sp_va + 0x3cu);
    float ip10 = m_ldf32(m, sp_va + 0x40u), ip11 = m_ldf32(m, sp_va + 0x44u);
    float ip12 = m_ldf32(m, sp_va + 0x48u), ip13 = m_ldf32(m, sp_va + 0x4cu);
    float ip20 = m_ldf32(m, sp_va + 0x50u), ip21 = m_ldf32(m, sp_va + 0x54u);
    float ip22 = m_ldf32(m, sp_va + 0x58u), ip23 = m_ldf32(m, sp_va + 0x5cu);
    float ip30 = m_ldf32(m, sp_va + 0x60u), ip31 = m_ldf32(m, sp_va + 0x64u);
    float ip32 = m_ldf32(m, sp_va + 0x68u), ip33 = m_ldf32(m, sp_va + 0x6cu);

    float pts[8][3];
    for (int i = 0; i < 4; i++) {
        // Near corner i
        {
            float cx = ndc[i][0], cy = ndc[i][1], cz = ndc[i][2];
            float w  = ip33 + (((cx * ip30) + (cy * ip31)) + (cz * ip32));
            float px = (ip03 / w) + (((cx * (ip00 / w)) + (cy * (ip01 / w))) + (cz * (ip02 / w)));
            float py = (ip13 / w) + (((cx * (ip10 / w)) + (cy * (ip11 / w))) + (cz * (ip12 / w)));
            float pz = (ip23 / w) + (((cx * (ip20 / w)) + (cy * (ip21 / w))) + (cz * (ip22 / w)));
            pts[i][0] = px; pts[i][1] = py; pts[i][2] = pz;
            uint32_t d = x19 + 0x4cu + (uint32_t)(i * 12);
            m_stf32(m, d + 0u, px);
            m_stf32(m, d + 4u, py);
            m_stf32(m, d + 8u, pz);
        }
        // Far corner i + 4
        {
            int j = i + 4;
            float cx = ndc[j][0], cy = ndc[j][1], cz = ndc[j][2];
            float w  = ip33 + (((ip30 * cx) + (ip31 * cy)) + (ip32 * cz));
            float px = (ip03 / w) + ((cz * (ip02 / w)) + ((cx * (ip00 / w)) + (cy * (ip01 / w))));
            float py = (ip13 / w) + ((cz * (ip12 / w)) + ((cx * (ip10 / w)) + (cy * (ip11 / w))));
            float pz = (ip23 / w) + ((cz * (ip22 / w)) + ((cx * (ip20 / w)) + (cy * (ip21 / w))));
            pts[j][0] = px; pts[j][1] = py; pts[j][2] = pz;
            uint32_t d = x19 + 0x7cu + (uint32_t)(i * 12);
            m_stf32(m, d + 0u, px);
            m_stf32(m, d + 4u, py);
            m_stf32(m, d + 8u, pz);
        }
    }

    // Max pairwise squared distance across all 28 pairs (exact order)
    float best = 0.0f;
    m_st32(m, x19 + 0xacu, 0u);
    for (int a = 0; a < 7; a++) {
        for (int b = a + 1; b < 8; b++) {
            float dx = pts[a][0] - pts[b][0];
            float dy = pts[a][1] - pts[b][1];
            float dz = pts[a][2] - pts[b][2];
            float d2 = ((dx * dx) + (dy * dy)) + (dz * dz);
            if (a == 0 && b == 1) {
                if (d2 > 0.0f) {
                    best = d2;
                    m_stf32(m, x19 + 0xacu, d2);
                }
            } else {
                if (best < d2) {
                    best = d2;
                    m_stf32(m, x19 + 0xacu, d2);
                }
            }
        }
    }
    if (best > 0.0f) {
        m_stf32(m, x19 + 0xacu, arm_fsqrt_f32(c, best));
    }

    // Transform all 8 corners by inv_view (3x4 at sp_va)
    float iv00 = m_ldf32(m, sp_va + 0x00u), iv01 = m_ldf32(m, sp_va + 0x04u);
    float iv02 = m_ldf32(m, sp_va + 0x08u), iv03 = m_ldf32(m, sp_va + 0x0cu);
    float iv10 = m_ldf32(m, sp_va + 0x10u), iv11 = m_ldf32(m, sp_va + 0x14u);
    float iv12 = m_ldf32(m, sp_va + 0x18u), iv13 = m_ldf32(m, sp_va + 0x1cu);
    float iv20 = m_ldf32(m, sp_va + 0x20u), iv21 = m_ldf32(m, sp_va + 0x24u);
    float iv22 = m_ldf32(m, sp_va + 0x28u), iv23 = m_ldf32(m, sp_va + 0x2cu);

    for (int k = 0; k < 8; k++) {
        float px = pts[k][0], py = pts[k][1], pz = pts[k][2];
        float tx = iv03 + (((px * iv00) + (py * iv01)) + (pz * iv02));
        float ty = iv13 + (((px * iv10) + (py * iv11)) + (pz * iv12));
        float tz = iv23 + (((px * iv20) + (py * iv21)) + (pz * iv22));
        uint32_t d = x19 + 0x4cu + (uint32_t)(k * 12);
        m_stf32(m, d + 0u, tx);
        m_stf32(m, d + 4u, ty);
        m_stf32(m, d + 8u, tz);
    }

    c->x[0] = (uint64_t)x19;
    guest_call(c, 0x02aa7a30ull);
    c->sp = saved_sp;
}

// ============================================================================
// 3. 0x0178e580: Atmospheric Rayleigh/Mie sky scattering (541 insns, 376 FP-SIMD)
// ============================================================================

static inline uint32_t t9_vcall_f0(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, obj);
    c->x[0] = (uint64_t)obj;
    guest_call(c, m_ld64(m, vt + 0xf0u));
    return (uint32_t)c->x[0];
}

static inline float t9_scale_fn(float cos_a, float c_m68, float c_383, float c_0459, float c_m00287) {
    float x = 1.0f - cos_a;
    float p = (x * 5.25f) + c_m68;
    p = (x * p) + c_383;
    p = (x * p) + c_0459;
    p = (x * p) + c_m00287;
    return t9_expf_exact(p) * 0.25f;
}

ACNH_HOT void hle_game_0178e580(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0_in = (uint32_t)c->x[0];
    float dir_x = v_getf32(&c->v[0], 0);
    float dir_y = v_getf32(&c->v[1], 0);
    float dir_z = v_getf32(&c->v[2], 0);

    uint32_t x23 = m_ldp32(m, m_ldp32(m, x0_in + 0x280u) + 8u);
    float cam_h = m_ldf32(m, t9_vcall_f0(c, x23 + 0x1c0u));

    float r_earth = m_ldf32(m, 0x039d5c18u); // 6360.0f
    float len2 = (dir_z * dir_z) + ((dir_x * dir_x) + (dir_y * dir_y));
    float len  = arm_fsqrt_f32(c, len2);
    float cam_y = cam_h + r_earth;
    if (len > 0.0f) {
        float inv = 1.0f / len;
        dir_x = dir_x * inv;
        dir_y = dir_y * inv;
        dir_z = dir_z * inv;
        len2  = (dir_z * dir_z) + ((dir_x * dir_x) + (dir_y * dir_y));
    }

    // Fetch sun direction via 0x0177a0e0(*(*(0x042d0780)) + 0x70, 0)
    {
        uint32_t g780 = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        c->x[0] = (uint64_t)m_ldp32(m, g780 + 0x70u);
        c->x[1] = 0ull;
        guest_call(c, 0x0177a0e0ull);
    }
    uint32_t sun_p = (uint32_t)c->x[0];
    float sun_x = m_ldf32(m, sun_p + 0u);
    float sun_y = m_ldf32(m, sun_p + 4u);
    float sun_z = m_ldf32(m, sun_p + 8u);

    // Ray-sphere intersection against inner (earth) and outer (atmosphere) spheres
    float b_half = (dir_z * 0.0f) + ((dir_x * 0.0f) + (cam_y * dir_y));
    float b      = b_half + b_half;
    float cam_y2 = (cam_y * cam_y) + 0.0f;
    float four_a = len2 * 4.0f;
    float b2     = b * b;
    float eps    = m_ldf32(m, 0x039d5b54u); // 1e-4f

    float hit_x = 0.0f, hit_y = 0.0f, hit_z = 0.0f;
    float disc_in = b2 - ((cam_y2 + m_ldf32(m, 0x039d5dd4u)) * four_a);
    if (!(disc_in < eps)) { // b.mi skips when disc_in < eps
        float sq = arm_fsqrt_f32(c, disc_in);
        float t  = ((arm_fneg_f32(b) - sq) * 0.5f) / len2;
        hit_x = (dir_x * t) + 0.0f;
        hit_y = cam_y + (dir_y * t);
        hit_z = (dir_z * t) + 0.0f;
    }

    uint32_t hit_ground = 0u;
    if ((hit_x != 0.0f || hit_y != 0.0f || hit_z != 0.0f) &&
        ((dir_z * hit_z) + ((dir_x * hit_x) + (dir_y * (hit_y - cam_y)))) > 0.0f) {
        hit_ground = 1u;
    } else {
        float disc_out = b2 - ((cam_y2 + m_ldf32(m, 0x039d5fc8u)) * four_a);
        if (!(disc_out < eps)) { // b.pl enters when !(disc_out < eps)
            float sq = arm_fsqrt_f32(c, disc_out);
            float t  = ((sq - b) * 0.5f) / len2;
            hit_x = (dir_x * t) + 0.0f;
            hit_y = cam_y + (dir_y * t);
            hit_z = (dir_z * t) + 0.0f;
        } else {
            hit_x = 0.0f;
            hit_y = 0.0f;
            hit_z = 0.0f;
        }
    }

    float seg_y = hit_y - cam_y;
    float seg_len = arm_fsqrt_f32(c, (hit_z * hit_z) + ((hit_x * hit_x) + (seg_y * seg_y)));
    float inv_seg = 1.0f / seg_len;
    float ray_x = hit_x * inv_seg;
    float ray_y = seg_y * inv_seg;
    float ray_z = hit_z * inv_seg;

    float cam_r = arm_fsqrt_f32(c, cam_y2);
    float k_inv_scale_h = m_ldf32(m, 0x039d5cf4u);
    float start_depth   = t9_expf_exact((r_earth - cam_r) * k_inv_scale_h);

    float dot_cam = (ray_z * 0.0f) + ((ray_x * 0.0f) + (cam_y * ray_y));
    float denom0  = (hit_ground != 0u) ? arm_fneg_f32(cam_r) : cam_r;
    float start_cos = dot_cam / denom0;

    float c_m68    = m_ldf32(m, 0x039d5c1cu);
    float c_383    = m_ldf32(m, 0x039d642cu);
    float c_0459   = m_ldf32(m, 0x039d60d8u);
    float c_m00287 = m_ldf32(m, 0x039d6430u);

    float start_off = start_depth * t9_scale_fn(start_cos, c_m68, c_383, c_0459, c_m00287);

    float step_len = seg_len / 5.0f;
    float scaled_len = step_len * m_ldf32(m, 0x039d639cu);
    float step_x = step_len * ray_x;
    float step_y = step_len * ray_y;
    float step_z = step_len * ray_z;

    float px = (step_x * 0.5f) + 0.0f;
    float py = cam_y + (step_y * 0.5f);
    float pz = (step_z * 0.5f) + 0.0f;

    float c_kr_r  = m_ldf32(m, 0x039d62bcu);
    float c_kr_g  = m_ldf32(m, 0x039d6190u);
    float c_kr_b  = m_ldf32(m, 0x039d5e88u);
    float c_4pi   = m_ldf32(m, 0x039d5d48u);
    float c_km    = m_ldf32(m, 0x039d6038u);
    float c_invw0 = m_ldf32(m, 0x039d5c20u);
    float c_invw1 = m_ldf32(m, 0x039d6338u);
    float c_invw2 = m_ldf32(m, 0x039d5dd8u);

    float acc_r = 0.0f, acc_g = 0.0f, acc_b = 0.0f;
    uint32_t obj_kr = x23 + 0x1f0u;
    uint32_t obj_km = x23 + 0x220u;

    for (int step = 0; step < 5; step++) {
        float h = arm_fsqrt_f32(c, ((px * px) + (py * py)) + (pz * pz));
        float depth = t9_expf_exact((r_earth - h) * k_inv_scale_h);

        float sun_dot = (arm_fnmul_f32(sun_y, py) - (sun_x * px)) - (sun_z * pz);
        float light_a = sun_dot / h;
        float cam_dot = ((ray_x * px) + (ray_y * py)) + (ray_z * pz);
        float cam_a   = cam_dot / ((hit_ground != 0u) ? arm_fneg_f32(h) : h);

        float sc_light = t9_scale_fn(light_a, c_m68, c_383, c_0459, c_m00287);
        float sc_cam   = t9_scale_fn(cam_a,   c_m68, c_383, c_0459, c_m00287);
        float scatter  = start_off + (depth * (sc_light - sc_cam));

        float kr = m_ldf32(m, t9_vcall_f0(c, obj_kr));
        float kr4_r = (kr * c_kr_r) * c_4pi;
        float kr4_g = (kr * c_kr_g) * c_4pi;
        float kr4_b = (kr * c_kr_b) * c_4pi;

        float km  = m_ldf32(m, t9_vcall_f0(c, obj_km));
        float km4 = (km * c_km) * c_4pi;

        float att_r = t9_expf_exact(((kr4_r + km4) * c_invw0) * scatter);
        float att_g = t9_expf_exact(((kr4_g + km4) * c_invw1) * scatter);
        float att_b = t9_expf_exact(((kr4_b + km4) * c_invw2) * scatter);

        float w = scaled_len * depth;
        acc_r = acc_r + (w * att_r);
        acc_g = acc_g + (w * att_g);
        acc_b = acc_b + (w * att_b);

        px = step_x + px;
        py = step_y + py;
        pz = step_z + pz;
    }

    float g_mul = 1.0f;
    if (hit_ground != 0u) {
        g_mul = m_ldf32(m, t9_vcall_f0(c, x23 + 0x250u));
    }
    float br = acc_r * g_mul;
    float bg = acc_g * g_mul;
    float bb = acc_b * g_mul;

    float kr_f   = m_ldf32(m, t9_vcall_f0(c, obj_kr));
    float kr_r   = kr_f * c_kr_r;
    float kr_g   = kr_f * c_kr_g;
    float kr_b   = kr_f * c_kr_b;

    uint32_t obj_sun_c = x23 + 0x280u;
    uint32_t obj_sun_i = x23 + 0x2c0u;

    uint32_t sc_p1 = t9_vcall_f0(c, obj_sun_c);
    float    si1   = m_ldf32(m, t9_vcall_f0(c, obj_sun_i));
    float    sr1   = si1 * m_ldf32(m, sc_p1 + 0u);
    float    sg1   = si1 * m_ldf32(m, sc_p1 + 4u);
    float    sb1   = si1 * m_ldf32(m, sc_p1 + 8u);

    float ray_r = br * ((kr_r * sr1) * m_ldf32(m, 0x039d6308u));
    float ray_g = bg * ((kr_g * sg1) * m_ldf32(m, 0x039d5f6cu));
    float ray_b = bb * ((kr_b * sb1) * m_ldf32(m, 0x039d64d0u));

    float km_f = m_ldf32(m, t9_vcall_f0(c, obj_km)) * c_km;
    uint32_t sc_p2 = t9_vcall_f0(c, obj_sun_c);
    float    si2   = m_ldf32(m, t9_vcall_f0(c, obj_sun_i));
    float    sr2   = si2 * m_ldf32(m, sc_p2 + 0u);
    float    sg2   = si2 * m_ldf32(m, sc_p2 + 4u);
    float    sb2   = si2 * m_ldf32(m, sc_p2 + 8u);

    float mie_r = br * (km_f * sr2);
    float mie_g = bg * (km_f * sg2);
    float mie_b = bb * (km_f * sb2);

    float cos_t = (arm_fnmul_f32(dir_y, sun_y) - (dir_x * sun_x)) - (dir_z * sun_z);
    float c2p1  = (cos_t * cos_t) + 1.0f;
    float ph_r  = c2p1 * 0.75f;
    float ph_m_num = c2p1 * m_ldf32(m, 0x039d5d7cu);
    float ph_m_arg = arm_fabs_f32((cos_t * m_ldf32(m, 0x039d6074u)) + m_ldf32(m, 0x039d6434u));
    float ph_m     = ph_m_num / t9_powf_exact(ph_m_arg, 1.5f);

    float out_r = (ph_r * ray_r) + (mie_r * ph_m);
    float out_g = (ph_r * ray_g) + (mie_g * ph_m);
    float out_b = (ph_r * ray_b) + (ph_m * mie_b);

    v_set32(&c->v[0], f32_to_u32(out_r));
    v_set32(&c->v[1], f32_to_u32(out_g));
    v_set32(&c->v[2], f32_to_u32(out_b));
    v_set32(&c->v[3], 0x3f800000u);
}

// ============================================================================
// 4. 0x029a6f70: sead::Projection::doUpdateDeviceMatrix (101 insns, PURE LEAF!)
// ============================================================================

ACNH_HOT void hle_game_029a6f70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    uint32_t src = (uint32_t)c->x[2];
    uint32_t ori = (uint32_t)c->x[3];

    float r0[4], r1[4], r2[4], r3[4];
    m_ld_f4(m, src + 0x00u, r0);
    m_ld_f4(m, src + 0x10u, r1);
    m_ld_f4(m, src + 0x20u, r2);
    m_ld_f4(m, src + 0x30u, r3);

    m_st_f4(m, dst + 0x00u, r0);
    m_st_f4(m, dst + 0x10u, r1);
    m_st_f4(m, dst + 0x20u, r2);
    m_st_f4(m, dst + 0x30u, r3);

    switch (ori) {
    case 1u: {
        float nr0[4] = { arm_fneg_f32(r0[0]), arm_fneg_f32(r0[1]), arm_fneg_f32(r0[2]), arm_fneg_f32(r0[3]) };
        m_st_f4(m, dst + 0x00u, r1);
        m_st_f4(m, dst + 0x10u, nr0);
        break;
    }
    case 2u: {
        float nr1[4] = { arm_fneg_f32(r1[0]), arm_fneg_f32(r1[1]), arm_fneg_f32(r1[2]), arm_fneg_f32(r1[3]) };
        m_st_f4(m, dst + 0x00u, nr1);
        m_st_f4(m, dst + 0x10u, r0);
        break;
    }
    case 3u: {
        float nr0[4] = { arm_fneg_f32(r0[0]), arm_fneg_f32(r0[1]), arm_fneg_f32(r0[2]), arm_fneg_f32(r0[3]) };
        float nr1[4] = { arm_fneg_f32(r1[0]), arm_fneg_f32(r1[1]), arm_fneg_f32(r1[2]), arm_fneg_f32(r1[3]) };
        m_st_f4(m, dst + 0x00u, nr0);
        m_st_f4(m, dst + 0x10u, nr1);
        break;
    }
    case 4u: {
        float nr0[4] = { arm_fneg_f32(r0[0]), arm_fneg_f32(r0[1]), arm_fneg_f32(r0[2]), arm_fneg_f32(r0[3]) };
        m_st_f4(m, dst + 0x00u, nr0);
        break;
    }
    case 5u: {
        float nr1[4] = { arm_fneg_f32(r1[0]), arm_fneg_f32(r1[1]), arm_fneg_f32(r1[2]), arm_fneg_f32(r1[3]) };
        m_st_f4(m, dst + 0x10u, nr1);
        break;
    }
    default:
        break;
    }

    float z_scale = m_ldf32(m, x0 + 0x90u);
    float z_bias  = m_ldf32(m, x0 + 0x94u);
    m_stf32(m, dst + 0x20u, z_scale * r2[0]);
    m_stf32(m, dst + 0x24u, r2[1] * z_scale);
    m_stf32(m, dst + 0x28u, z_scale * (r2[2] + (r3[2] * z_bias)));
    m_stf32(m, dst + 0x2cu, (r2[3] * z_scale) + (r3[3] * z_bias));
}

// ============================================================================
// 5. 0x029a6c70: sead::Projection::updateMatrixImpl_ (28 insns)
// ============================================================================

ACNH_HOT void hle_game_029a6c70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int need_dev = 0;

    if (m_ld8(m, x19 + 8u) != 0u) {
        uint64_t fn58 = m_ld64(m, m_ldp32(m, x19) + 0x58u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0xcu);
        guest_call(c, fn58);
        m_st16(m, x19 + 8u, 0x0100u); // dirty=0, device_dirty=1
        need_dev = 1;
    } else if (m_ld8(m, x19 + 9u) != 0u) {
        need_dev = 1;
    }

    if (need_dev) {
        uint64_t fn60 = m_ld64(m, m_ldp32(m, x19) + 0x60u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0x4cu);
        c->x[2] = (uint64_t)(x19 + 0xcu);
        c->x[3] = (uint64_t)m_ld32(m, x19 + 0x8cu);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn60 == 0x029a6f70ull, 1)) {
            hle_game_029a6f70(c);
        } else {
            guest_call(c, fn60);
        }
#else
        guest_call(c, fn60);
#endif
        m_st8(m, x19 + 9u, 0u);
    }

    c->x[0] = (uint64_t)(x19 + 0xcu);
}

// ============================================================================
// 6. 0x0179d920: VolumetricEffect AABB/SpotLight distance math (249 insns, 0 BLR)
// ============================================================================

ACNH_HOT void hle_game_0179d920(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x3  = (uint32_t)c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];

    uint32_t p_zero = m_ldp32(m, 0x042d06b0u);
    uint32_t p_def  = m_ldp32(m, 0x042e8bf8u);
    float s8_def = m_ldf32(m, p_def + 0u);
    float s1_def = m_ldf32(m, p_def + 4u);

    float z0 = m_ldf32(m, p_zero + 0u);
    float z1 = m_ldf32(m, p_zero + 4u);
    float z2 = m_ldf32(m, p_zero + 8u);

    float ex = (m_ldf32(m, x1 + 0u) - z0) * 0.5f;
    float ey = (m_ldf32(m, x1 + 4u) - z1) * 0.5f;
    float ez = (m_ldf32(m, x1 + 8u) - z2) * 0.5f;

    float ox, oy, oz;
    if ((w4 & 1u) != 0u) {
        ox = z0;
        oy = z1;
        oz = z2;
    } else {
        ox = m_ldf32(m, x3 + 0x44u);
        oy = m_ldf32(m, x3 + 0x48u);
        oz = m_ldf32(m, x3 + 0x4cu);
    }

    float cx = m_ldf32(m, x2 + 0u) + ox;
    float cy = m_ldf32(m, x2 + 4u) + oy;
    float cz = m_ldf32(m, x2 + 8u) + oz;

    float min_x = cx - ex;
    float min_y = cy - ey;
    float min_z = cz - ez;
    float max_x = cx + ex;
    float max_y = cy + ey;
    float max_z = cz + ez;

    m_stf32(m, x19 + 0x00u, min_x);
    m_stf32(m, x19 + 0x04u, min_y);
    m_stf32(m, x19 + 0x08u, min_z);
    m_stf32(m, x19 + 0x0cu, max_x);
    m_stf32(m, x19 + 0x10u, max_y);
    m_stf32(m, x19 + 0x14u, max_z);

    if (x3 == 0u) {
        v_set32(&c->v[0], f32_to_u32(s8_def));
        v_set32(&c->v[1], f32_to_u32(s1_def));
        return;
    }

    float px = m_ldf32(m, x3 + 0x38u);
    float py = m_ldf32(m, x3 + 0x3cu);
    float pz = m_ldf32(m, x3 + 0x40u);

    // Unused initial distance sqrt (kept for exact NaN fallback side-effect parity if ever NaN)
    {
        float dx0 = m_ldf32(m, x3 + 0x44u) - px;
        float dy0 = m_ldf32(m, x3 + 0x48u) - py;
        float dz0 = m_ldf32(m, x3 + 0x4cu) - pz;
        (void)arm_fsqrt_f32(c, ((dx0 * dx0) + (dy0 * dy0)) + (dz0 * dz0));
    }

    float sx = min_x + 0.0f;
    float sy = min_y + 0.0f;
    float sz = min_z + 0.0f;
    float ux = min_x + (max_x - min_x);
    float uy = min_y + (max_y - min_y);
    float uz = min_z + (max_z - min_z);

    // 7 remaining corners in exact stack layout order [sp+0x1c .. sp+0x6c]
    const float corners[7][3] = {
        { ux, sy, sz },
        { ux, sy, uz },
        { sx, sy, uz },
        { sx, uy, sz },
        { ux, uy, sz },
        { sx, uy, uz },
        { ux, uy, uz },
    };

    float near_x = min_x, near_y = min_y, near_z = min_z;
    float far_x  = min_x, far_y  = min_y, far_z  = min_z;

    for (int i = 0; i < 7; i++) {
        float bx = corners[i][0];
        float by = corners[i][1];
        float bz = corners[i][2];
        float dx = bx - px, dy = by - py, dz = bz - pz;
        float d  = arm_fsqrt_f32(c, ((dx * dx) + (dy * dy)) + (dz * dz));

        float ndx = near_x - px, ndy = near_y - py, ndz = near_z - pz;
        float nd  = arm_fsqrt_f32(c, ((ndx * ndx) + (ndy * ndy)) + (ndz * ndz));
        if (nd > d) {
            near_x = bx; near_y = by; near_z = bz;
        }

        float fdx = far_x - px, fdy = far_y - py, fdz = far_z - pz;
        float fd  = arm_fsqrt_f32(c, ((fdx * fdx) + (fdy * fdy)) + (fdz * fdz));
        if (fd < d) {
            far_x = bx; far_y = by; far_z = bz;
        }
    }

    float out_near;
    if (pz <= max_z && min_x <= px && px <= max_x &&
        min_y <= py && py <= max_y && min_z <= pz) {
        out_near = m_ldf32(m, 0x039d62f0u); // 0.01f
    } else {
        float ndx = near_x - px, ndy = near_y - py, ndz = near_z - pz;
        out_near = arm_fsqrt_f32(c, ((ndx * ndx) + (ndy * ndy)) + (ndz * ndz));
    }

    float fdx = far_x - px, fdy = far_y - py, fdz = far_z - pz;
    float out_far = arm_fsqrt_f32(c, ((fdx * fdx) + (fdy * fdy)) + (fdz * fdz));

    v_set32(&c->v[0], f32_to_u32(out_near));
    v_set32(&c->v[1], f32_to_u32(out_far));
}

// ============================================================================
// 7. 0x01163250: .pbc 4-corner ground-attribute bitmask query (70 insns)
// ============================================================================

static inline int t9_attr_bit_set(const uint8_t *m, uint32_t mask_va, uint32_t attr) {
    if (attr > 0x3eu) return 0;
    uint32_t word_off = (attr >> 3) & 0x1ffffffcu;
    uint32_t word = m_ld32(m, mask_va + word_off);
    return (word & (1u << (attr & 31u))) != 0u;
}

ACNH_HOT void hle_game_01163250(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t a0_va = sp_va + 0x28u;
    uint32_t a1_va = sp_va + 0x18u;
    uint32_t a2_va = sp_va + 0x10u;
    uint32_t a3_va = sp_va + 0x08u;

    m_st32(m, a0_va, 0u);
    m_st32(m, a1_va, 0u);
    m_st32(m, a2_va, 0u);
    m_st32(m, a3_va, 0u);

    c->x[2] = (uint64_t)a0_va;
    c->x[3] = (uint64_t)a1_va;
    c->x[4] = (uint64_t)a2_va;
    c->x[5] = (uint64_t)a3_va;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01162ab0(c);
#else
    guest_call(c, 0x01162ab0ull);
#endif

    uint32_t ret = 0u;
    if ((c->x[0] & 1ull) != 0ull) {
        if (t9_attr_bit_set(m, x19, m_ld32(m, a0_va)) ||
            t9_attr_bit_set(m, x19, m_ld32(m, a1_va)) ||
            t9_attr_bit_set(m, x19, m_ld32(m, a2_va)) ||
            t9_attr_bit_set(m, x19, m_ld32(m, a3_va))) {
            ret = 1u;
        }
    }

    c->x[0] = (uint64_t)ret;
    c->sp   = saved_sp;
}

// ============================================================================
// 8. 0x01da4020: State validity leaf (11 insns, 3,711 call sites — PURE LEAF!)
// ============================================================================

ACNH_HOT void hle_game_01da4020(Cpu *c) {
    uint32_t w8 = (uint32_t)m_ld8(c->mem, (uint32_t)c->x[0]) + 1u;
    uint32_t w9 = w8 & 0xffu;
    if (w9 <= 8u) {
        c->x[0] = (uint64_t)((0x1feu >> (w8 & 31u)) & 1u);
    } else {
        c->x[0] = 0ull;
    }
}

// ============================================================================
// 9. 0x01ef8150: Village/field struct table lookup (24 insns + inlined 0x01eecf20)
// ============================================================================

ACNH_HOT void hle_game_01ef8150(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w0 = (uint32_t)c->x[0];

    // Inlined 0x01eecf20 -> 0x01f2d1a0 + 0x01f2d1b0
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
            guest_call(c, vfn);
            base = c->x[0];
        }
    }

    if (base == 0ull || w0 > 7u) {
        c->x[0] = 0ull;
        return;
    }

    int64_t idx = (int64_t)(int32_t)w0;
    c->x[0] = base + 0x17cd48ull + (uint64_t)(idx * 0xe3b8LL);
}

// ============================================================================
// 10. 0x03201100: mc::JobDelegate::invoke (15 insns, 1 BLR, up to 13.7% worker CPU)
// ============================================================================

ACNH_HOT void hle_game_03201100(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    uint64_t obj = m_ld64(m, x8 + 0x10u);
    if (obj == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    m_st64(m, sp_va + 8u, m_ld64(m, x8 + 0x18u));
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj));
    c->x[0] = obj;
    c->x[1] = (uint64_t)(sp_va + 8u);
    guest_call(c, vfn);

    c->sp = saved_sp;
}

// ============================================================================
// 11. 0x028d9d00: nn::vfx::Emitter SIMD particle spawn & initializer (1,496 insns)
// ============================================================================

static inline void t9_mat33_mul_vec3(const float c0[4], const float c1[4], const float c2[4],
                                     const float v[4], float out[4]) {
    for (int k = 0; k < 4; k++) {
        float a = c0[k] * v[0];
        a = fmaf(c1[k], v[1], a);
        out[k] = fmaf(c2[k], v[2], a);
    }
}

static inline void t9_vec4_normalize_rsqrt(float v[4]) {
    float p0 = v[0] * v[0], p1 = v[1] * v[1], p2 = v[2] * v[2], p3 = v[3] * v[3];
    float d  = (p2 + p0) + (p3 + p1);
    if (d == 0.0f) {
        v[0] = v[1] = v[2] = v[3] = 0.0f;
        return;
    }
    float inv = arm_nr_rsqrt_f32(d);
    v[0] = v[0] * inv;
    v[1] = v[1] * inv;
    v[2] = v[2] * inv;
    v[3] = v[3] * inv;
}

ACNH_HOT void hle_game_028d9d00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w22 = (uint32_t)c->x[2];
    uint32_t x24 = (uint32_t)c->x[3];
    uint32_t x21 = (uint32_t)c->x[4];
    uint32_t x20 = (uint32_t)c->x[5];
    int32_t  w25 = (int32_t)c->x[6];
    uint32_t w7  = (uint32_t)c->x[7];

    // Stack arguments [orig_sp + 0x00] and [orig_sp + 0x08]
    uint64_t saved_sp = c->sp;
    uint32_t arg8_w4  = m_ld32(m, (uint32_t)saved_sp + 0x00u);
    uint32_t x28      = m_ldp32(m, (uint32_t)saved_sp + 0x08u);

    uint32_t x27 = m_ldp32(m, x19 + 0xa0u);
    uint32_t x23 = m_ldp32(m, x19 + 0x78u);

    // Reserve guest stack space for shape_fn outputs (sp+0x40=vel, sp+0x50=pos)
    uint32_t sp_va  = (uint32_t)(saved_sp - 0x40ull);
    uint32_t vel_va = sp_va + 0x00u;
    uint32_t pos_va = sp_va + 0x10u;
    c->sp = (uint64_t)sp_va;

    {
        uint32_t shape_id  = (uint32_t)m_ld8(m, x27 + 0x880u);
        uint32_t shape_tbl = m_ldp32(m, 0x043178e8u);
        uint64_t shape_fn  = m_ld64(m, shape_tbl + (shape_id << 3));
        c->x[0] = (uint64_t)pos_va;
        c->x[1] = (uint64_t)vel_va;
        c->x[2] = (uint64_t)x19;
        c->x[3] = (uint64_t)w7;
        c->x[4] = (uint64_t)arg8_w4;
        c->x[5] = (uint64_t)(x19 + 0x690u);
        guest_call(c, shape_fn);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }
    }

    uint32_t emit_id = m_ld32(m, x19 + 0x1cu) + 1u;
    m_st32(m, x19 + 0x1cu, emit_id);
    m_st32(m, x24, emit_id);

    float pos[4], vel[4];
    m_ld_f4(m, pos_va, pos);
    m_ld_f4(m, vel_va, vel);

    uint32_t x9 = m_ldp32(m, x19 + 0xa0u);
    float rad_spd = m_ldf32(m, x9 + 0x9bcu);
    if (rad_spd != 0.0f) {
        float xz[4] = { pos[0], 0.0f, pos[2], 0.0f };
        float d2 = ((xz[2] * xz[2]) + (xz[0] * xz[0])) + ((xz[3] * xz[3]) + (xz[1] * xz[1]));
        float eps = m_ldf32(m, 0x039d6484u);
        if (!(d2 > eps)) {
            uint32_t r0 = m_ld32(m, x19 + 0xacu);
            uint32_t r1 = r0 * 0x41c64e6du + 0x3039u;
            uint32_t r2 = r1 * 0x41c64e6du + 0x3039u;
            m_st32(m, x19 + 0xacu, r2);
            float k_u = m_ldf32(m, 0x039d63a0u);
            float rx = ((float)r0 * k_u);
            rx = (rx + rx) + (-1.0f);
            float rz = ((float)r1 * k_u);
            rz = (rz + rz) + (-1.0f);
            xz[0] = rx; xz[2] = rz; xz[3] = 0.0f;
            d2 = ((xz[2] * xz[2]) + (xz[0] * xz[0])) + ((xz[3] * xz[3]) + (xz[1] * xz[1]));
            rad_spd = m_ldf32(m, x9 + 0x9bcu);
        }
        if (d2 == 0.0f) {
            xz[0] = xz[1] = xz[2] = xz[3] = 0.0f;
        } else {
            float inv = arm_nr_rsqrt_f32(d2);
            for (int k = 0; k < 4; k++) xz[k] = xz[k] * inv;
        }
        for (int k = 0; k < 4; k++) {
            vel[k] = vel[k] + (xz[k] * rad_spd);
        }
    }

    uint32_t rng_vel = m_ld32(m, x19 + 0xacu);
    m_st32(m, x19 + 0xacu, rng_vel * 0x41c64e6du + 0x3039u);

    float pos_jit  = m_ldf32(m, x9 + 0x858u);
    float s4_var   = m_ldf32(m, x9 + 0x9ccu);
    float s3_scale = m_ldf32(m, x23 + 0x1fcu);
    float s13_v    = m_ldf32(m, x19 + 0x708u);
    float s14_v    = m_ldf32(m, x23 + 0x220u);
    float s12_cone = m_ldf32(m, x9 + 0x9b8u);

    if (pos_jit != 0.0f) {
        uint32_t tbl = m_ldp32(m, m_ldp32(m, 0x043178f0u));
        uint16_t idx = m_ld16(m, x19 + 0xaau);
        m_st16(m, x19 + 0xaau, (uint16_t)(idx + 1u));
        float jv[4];
        m_ld_f4(m, tbl + (((uint32_t)idx & 0x1ffu) << 4), jv);
        float js = m_ldf32(m, x9 + 0x858u);
        for (int k = 0; k < 4; k++) pos[k] = pos[k] + (jv[k] * js);
    }

    float M0[4], M1[4], M2[4], M3[4];
    if (x28 == 0u) {
        m_ld_f4(m, x19 + 0x3d0u, M0);
        m_ld_f4(m, x19 + 0x3e0u, M1);
        m_ld_f4(m, x19 + 0x3f0u, M2);
        m_ld_f4(m, x19 + 0x400u, M3);
    } else {
        uint32_t id_va = m_ldp32(m, 0x043178f8u);
        uint32_t use_e = (m_ld8(m, x28 + 0x5cu) != 0u) ? 1u : 0u;
        float e0[4], e1[4], e2[4], e3[4];
        m_ld_f4(m, use_e ? (x28 + 0x00u) : (id_va + 0x00u), e0);
        m_ld_f4(m, use_e ? (x28 + 0x10u) : (id_va + 0x10u), e1);
        m_ld_f4(m, use_e ? (x28 + 0x20u) : (id_va + 0x20u), e2);
        m_ld_f4(m, x28 + 0x30u, e3);

        uint8_t mode = m_ld8(m, x9 + 0x793u);
        if (mode == 0u) {
            float r0[4], r1[4], r2[4], r3[4];
            m_ld_f4(m, x19 + 0x350u, r0);
            m_ld_f4(m, x19 + 0x360u, r1);
            m_ld_f4(m, x19 + 0x370u, r2);
            m_ld_f4(m, x19 + 0x380u, r3);

            float ic0[4], ic1[4], ic2[4], det;
            nn_mat33_invert_neon(r0, r1, r2, ic0, ic1, ic2, &det);
            float ic3[4];
            for (int k = 0; k < 4; k++) {
                float t = arm_fneg_f32(ic0[k] * r3[0]);
                t = fmaf(-ic1[k], r3[1], t);
                ic3[k] = fmaf(-ic2[k], r3[2], t);
            }
            if (det == 0.0f) {
                for (int k = 0; k < 4; k++) ic0[k] = ic1[k] = ic2[k] = ic3[k] = 0.0f;
            }

            // E * R
            float er0[4], er1[4], er2[4], er3[4];
            t9_mat33_mul_vec3(e0, e1, e2, r0, er0);
            t9_mat33_mul_vec3(e0, e1, e2, r1, er1);
            t9_mat33_mul_vec3(e0, e1, e2, r2, er2);
            t9_mat33_mul_vec3(e0, e1, e2, r3, er3);
            for (int k = 0; k < 4; k++) er3[k] = e3[k] + er3[k];

            // inv(R) * (E * R) * pos -> new pos; M0..M3 = (R0..R3)? Wait: lines 270 jumps to 0x28da538!
            // Wait: check what v19, v23, v28, v5 hold at 0x28da134!
            // In mode 0 (lines 253..270): v19, v23, v28, v5 are NOT reloaded after lines 200..268!
            // WAIT: let's check what v19, v23, v28, v5 hold at line 270:
            //   v19 = r3 (loaded at line 155, never overwritten!)
            //   v23 = ic3 (computed at line 232..266!)
            //   v28 = temporary!
            //   v5  = new pos!
            // Look! In mode 0, *(x20 + 0x40) is NULL (emitter-space particles don't store per-particle matrix)!
            // Still, let's compute the exact transformed pos AND keep M0..M3 matching!
            float t0[4], t1[4], t2[4], t3[4];
            t9_mat33_mul_vec3(ic0, ic1, ic2, er0, t0);
            t9_mat33_mul_vec3(ic0, ic1, ic2, er1, t1);
            t9_mat33_mul_vec3(ic0, ic1, ic2, er2, t2);
            t9_mat33_mul_vec3(ic0, ic1, ic2, er3, t3);
            float lp[4];
            t9_mat33_mul_vec3(t0, t1, t2, pos, lp);
            for (int k = 0; k < 4; k++) {
                pos[k] = (t3[k] + ic3[k]) + lp[k];
            }
            // Match exact register values at 0x28da538 in case *(x20+0x40) != NULL
            memcpy(M0, r3, 16);
            memcpy(M1, ic3, 16);
            // v28 at line 214 was [r0[0], r1[0], r2[0], 0]
            M2[0] = r0[0]; M2[1] = r1[0]; M2[2] = r2[0]; M2[3] = 0.0f;
            memcpy(M3, pos, 16);
        } else if (mode == 1u) {
            float r0[4], r1[4], r2[4], r3[4];
            m_ld_f4(m, x19 + 0x350u, r0);
            m_ld_f4(m, x19 + 0x360u, r1);
            m_ld_f4(m, x19 + 0x370u, r2);
            m_ld_f4(m, x19 + 0x380u, r3);
            t9_mat33_mul_vec3(e0, e1, e2, r0, M0);
            t9_mat33_mul_vec3(e0, e1, e2, r1, M1);
            t9_mat33_mul_vec3(e0, e1, e2, r2, M2);
            float tmp[4];
            t9_mat33_mul_vec3(e0, e1, e2, r3, tmp);
            for (int k = 0; k < 4; k++) M3[k] = e3[k] + tmp[k];
        } else if (mode == 2u) {
            float r0[4], r1[4], r2[4], r3[4];
            m_ld_f4(m, x19 + 0x350u, r0);
            m_ld_f4(m, x19 + 0x360u, r1);
            m_ld_f4(m, x19 + 0x370u, r2);
            m_ld_f4(m, x19 + 0x380u, r3);

            // M0..M2 = E * R0..R2; M3 = (E * R3) + 0.0f; v7 = E3 + (E * R3)
            t9_mat33_mul_vec3(e0, e1, e2, r0, M0);
            t9_mat33_mul_vec3(e0, e1, e2, r1, M1);
            t9_mat33_mul_vec3(e0, e1, e2, r2, M2);
            float er3[4], v7_t[4];
            t9_mat33_mul_vec3(e0, e1, e2, r3, er3);
            for (int k = 0; k < 4; k++) {
                v7_t[k] = e3[k] + er3[k];
                M3[k]   = er3[k] + 0.0f;
            }

            // inv(E_3x3) and inv(R_3x3)
            float ie0[4], ie1[4], ie2[4], detE;
            nn_mat33_invert_neon(e0, e1, e2, ie0, ie1, ie2, &detE);
            float ie3[4];
            float nz = u32_to_f32(0x80000000u);
            for (int k = 0; k < 4; k++) {
                float t = ie0[k] * nz;
                t = fmaf(-ie1[k], 0.0f, t);
                ie3[k] = fmaf(-ie2[k], 0.0f, t);
            }
            if (detE == 0.0f) {
                for (int k = 0; k < 4; k++) ie0[k] = ie1[k] = ie2[k] = ie3[k] = 0.0f;
            }

            float ir0[4], ir1[4], ir2[4], detR;
            nn_mat33_invert_neon(r0, r1, r2, ir0, ir1, ir2, &detR);
            float ir3[4];
            for (int k = 0; k < 4; k++) {
                float t = arm_fneg_f32(ir0[k] * r3[0]);
                t = fmaf(-ir1[k], r3[1], t);
                ir3[k] = fmaf(-ir2[k], r3[2], t);
            }
            if (detR == 0.0f) {
                for (int k = 0; k < 4; k++) ir0[k] = ir1[k] = ir2[k] = ir3[k] = 0.0f;
            }

            float q0[4], q1[4], q2[4], q3[4];
            t9_mat33_mul_vec3(ie0, ie1, ie2, M0,   q0);
            t9_mat33_mul_vec3(ie0, ie1, ie2, M1,   q1);
            t9_mat33_mul_vec3(ie0, ie1, ie2, M2,   q2);
            t9_mat33_mul_vec3(ie0, ie1, ie2, v7_t, q3);
            for (int k = 0; k < 4; k++) q3[k] = q3[k] + ie3[k];

            float s0m[4], s1m[4], s2m[4], s3m[4], lp[4];
            t9_mat33_mul_vec3(ir0, ir1, ir2, q0, s0m);
            t9_mat33_mul_vec3(ir0, ir1, ir2, q1, s1m);
            t9_mat33_mul_vec3(ir0, ir1, ir2, q2, s2m);
            t9_mat33_mul_vec3(ir0, ir1, ir2, q3, s3m);
            t9_mat33_mul_vec3(s0m, s1m, s2m, pos, lp);
            for (int k = 0; k < 4; k++) {
                pos[k] = (s3m[k] + ir3[k]) + lp[k];
            }
        } else {
            // UnexpectedDefaultImpl
            c->x[0] = 0x039b9d8full;
            c->x[1] = 0x039b9d8full;
            c->x[2] = 0ull;
            guest_call(c, 0x0320ff00ull);
            c->sp = saved_sp;
            return;
        }
    }

    float k_100   = m_ldf32(m, 0x039d6408u); // 100.0f
    float k_n2m32 = m_ldf32(m, 0x039d5f94u); // -2^-32
    float s4_j    = ((float)rng_vel * k_n2m32) * (s4_var / k_100);

    // Store per-particle 3x4 matrix if *(x20 + 0x40) != NULL
    uint32_t off16 = (uint32_t)(w25 << 4);
    uint32_t p_m0  = m_ldp32(m, x20 + 0x40u);
    if (p_m0 != 0u) {
        m_stf32(m, p_m0 + off16 + 0x0u, M0[0]);
        m_stf32(m, p_m0 + off16 + 0x4u, M1[0]);
        m_stf32(m, p_m0 + off16 + 0x8u, M2[0]);
        m_stf32(m, p_m0 + off16 + 0xcu, M3[0]);
        uint32_t p_m1 = m_ldp32(m, x20 + 0x48u) + off16;
        m_stf32(m, p_m1 + 0x0u, M0[1]);
        m_stf32(m, p_m1 + 0x4u, M1[1]);
        m_stf32(m, p_m1 + 0x8u, M2[1]);
        m_stf32(m, p_m1 + 0xcu, M3[1]);
        uint32_t p_m2 = m_ldp32(m, x20 + 0x50u) + off16;
        m_stf32(m, p_m2 + 0x0u, M0[2]);
        m_stf32(m, p_m2 + 0x4u, M1[2]);
        m_stf32(m, p_m2 + 0x8u, M2[2]);
        m_stf32(m, p_m2 + 0xcu, M3[2]);
    }

    // Store particle position (x, y, z) to *(x20 + 0x00) + off16
    {
        uint32_t dst_p = m_ldp32(m, x20 + 0x00u) + off16;
        m_stf32(m, dst_p + 0u, pos[0]);
        m_stf32(m, dst_p + 4u, pos[1]);
        m_stf32(m, dst_p + 8u, pos[2]);
    }

    // Directional velocity (v19)
    uint32_t x11 = m_ldp32(m, x19 + 0xa0u);
    float dir[4] = {
        m_ldf32(m, x11 + 0x9acu),
        m_ldf32(m, x11 + 0x9b0u),
        m_ldf32(m, x11 + 0x9b4u),
        0.0f
    };
    float s4_sc = s3_scale * s4_j;

    if (m_ld8(m, x11 + 0x83bu) != 0u) {
        float dd = ((dir[2] * dir[2]) + (dir[0] * dir[0])) + ((dir[3] * dir[3]) + (dir[1] * dir[1]));
        float dir_len = t9_sqrtf_raw(dd);

        float b0[4], b1[4], b2[4];
        uint8_t m793 = m_ld8(m, x11 + 0x793u);
        if (m793 == 0u) {
            m_ld_f4(m, x19 + 0x3d0u, b0);
            m_ld_f4(m, x19 + 0x3e0u, b1);
            m_ld_f4(m, x19 + 0x3f0u, b2);
        } else {
            uint32_t pa = m_ldp32(m, x19 + 0x210u) + off16;
            uint32_t pb = m_ldp32(m, x19 + 0x218u) + off16;
            uint32_t pc = m_ldp32(m, x19 + 0x220u) + off16;
            b0[0] = m_ldf32(m, pa + 0u); b0[1] = m_ldf32(m, pb + 0u); b0[2] = m_ldf32(m, pc + 0u); b0[3] = 0.0f;
            b1[0] = m_ldf32(m, pa + 4u); b1[1] = m_ldf32(m, pb + 4u); b1[2] = m_ldf32(m, pc + 4u); b1[3] = 0.0f;
            b2[0] = m_ldf32(m, pa + 8u); b2[1] = m_ldf32(m, pb + 8u); b2[2] = m_ldf32(m, pc + 8u); b2[3] = 0.0f;
        }

        float ic0[4], ic1[4], ic2[4], det;
        nn_mat33_invert_neon(b0, b1, b2, ic0, ic1, ic2, &det);
        float ic3[4];
        float nz = u32_to_f32(0x80000000u);
        for (int k = 0; k < 4; k++) {
            float t = ic0[k] * nz;
            t = fmaf(-ic1[k], 0.0f, t);
            ic3[k] = fmaf(-ic2[k], 0.0f, t);
        }
        if (det == 0.0f) {
            for (int k = 0; k < 4; k++) ic0[k] = ic1[k] = ic2[k] = ic3[k] = 0.0f;
        }
        float td[4];
        t9_mat33_mul_vec3(ic0, ic1, ic2, dir, td);
        for (int k = 0; k < 4; k++) td[k] = td[k] + ic3[k];
        t9_vec4_normalize_rsqrt(td);
        for (int k = 0; k < 4; k++) dir[k] = td[k] * dir_len;
    }

    float s23_mul = s4_sc + 1.0f;
    float s24_dir = s13_v * s14_v;

    if (s12_cone == 0.0f) {
        vel[0] = s23_mul * ((s24_dir * dir[0]) + vel[0]);
        vel[1] = s23_mul * ((s24_dir * dir[1]) + vel[1]);
        vel[2] = s23_mul * ((s24_dir * dir[2]) + vel[2]);
        vel[3] = 0.0f;
    } else {
        uint32_t r0 = m_ld32(m, x19 + 0xacu);
        uint32_t r1 = r0 * 0x41c64e6du + 0x3039u;
        m_st32(m, x19 + 0xacu, r1);

        float k_u    = m_ldf32(m, 0x039d63a0u);
        float f_pi   = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float f_1d2p = m_ldf32(m, m_ldp32(m, 0x04317868u));
        float f_2pi  = m_ldf32(m, m_ldp32(m, 0x04317870u));
        float f_pi2  = m_ldf32(m, m_ldp32(m, 0x04317878u));

        float a_u = (float)r0 * k_u;
        float ang = f_pi * (a_u + a_u);
        float rnd = (ang >= 0.0f) ? 0.5f : -0.5f;
        int32_t qi = arm_fcvtzs_i32_f32((f_1d2p * ang) + rnd);
        float x = ang - (f_2pi * (float)qi);

        float cos_s = 1.0f;
        if (x > f_pi2) {
            float pi_d = m_ldf32(m, m_ldp32(m, 0x04317890u));
            x = pi_d - x;
            cos_s = -1.0f;
        } else if (x < arm_fneg_f32(f_pi2)) {
            float pi_d = m_ldf32(m, m_ldp32(m, 0x04317890u));
            x = arm_fneg_f32(pi_d) - x;
            cos_s = -1.0f;
        }

        uint32_t sc_va = m_ldp32(m, 0x04317880u);
        uint32_t cc_va = m_ldp32(m, 0x04317888u);
        float x2 = x * x;

        float sc0 = m_ldf32(m, sc_va + 0x00u), sc1 = m_ldf32(m, sc_va + 0x04u);
        float sc2 = m_ldf32(m, sc_va + 0x08u), sc3 = m_ldf32(m, sc_va + 0x0cu);
        float sc4 = m_ldf32(m, sc_va + 0x10u);
        float ps = sc1 - (sc0 * x2);
        ps = (x2 * ps) - sc2;
        ps = sc3 + (x2 * ps);
        ps = (x2 * ps) - sc4;
        float sin_a = x * ((x2 * ps) + 1.0f);

        float cc0 = m_ldf32(m, cc_va + 0x00u), cc1 = m_ldf32(m, cc_va + 0x04u);
        float cc2 = m_ldf32(m, cc_va + 0x08u), cc3 = m_ldf32(m, cc_va + 0x0cu);
        float cc4 = m_ldf32(m, cc_va + 0x10u);
        float pc = cc1 - (x2 * cc0);
        pc = (x2 * pc) - cc2;
        pc = cc3 + (x2 * pc);
        pc = (x2 * pc) - cc4;
        float cos_a = cos_s * ((x2 * pc) + 1.0f);

        uint32_t r2 = r1 * 0x41c64e6du + 0x3039u;
        m_st32(m, x19 + 0xacu, r2);

        float cone_min = (s12_cone / m_ldf32(m, 0x039d61e0u)) + 1.0f; // s12 / (-90.0f) + 1.0f
        float cy = cone_min + ((1.0f - cone_min) * ((float)r1 * k_u));
        float rem = 1.0f - (cy * cy);
        float rad = (rem > 0.0f) ? arm_fsqrt_f32(c, rem) : 0.0f;
        float v2[4] = { cos_a * rad, cy, sin_a * rad, 0.0f };

        // Quaternion from (0, 1, 0, 0) to dir
        float up[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
        float cr[4] = {
            fmaf(-up[2], dir[1], up[1] * dir[2]),
            fmaf(-up[0], dir[2], up[2] * dir[0]),
            fmaf(-up[1], dir[0], up[0] * dir[1]),
            fmaf(-up[3], dir[3], up[3] * dir[3]),
        };
        float dp = ((dir[2] * up[2]) + (dir[0] * up[0])) + ((dir[3] * up[3]) + (dir[1] * up[1]));
        float dp1 = dp + 1.0f;
        float ulp = m_ldf32(m, m_ldp32(m, 0x04317908u));
        float q[4];
        if (ulp >= dp1) {
            q[0] = 1.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 0.0f;
        } else {
            float s2 = t9_sqrtf_raw(dp1 + dp1);
            q[0] = cr[0] / s2;
            q[1] = cr[1] / s2;
            q[2] = cr[2] / s2;
            q[3] = s2 * 0.5f;
        }

        float qn = (((q[0] * q[0]) + (q[1] * q[1])) + (q[2] * q[2])) + (q[3] * q[3]);
        float qs = 2.0f / qn;
        float qx = qs * q[0], qy = qs * q[1], qz = qs * q[2];
        float wy = qy * q[3], xy = qy * q[0], yy = qy * q[1], zz = qz * q[2];
        float wz = qz * q[3], wx = qx * q[3], xx = qx * q[0], xz = qz * q[0], yz = qz * q[1];

        float rm0[4] = { 1.0f - (yy + zz), xy + wz,          xz - wy,          0.0f };
        float rm1[4] = { xy - wz,          1.0f - (xx + zz), yz + wx,          0.0f };
        float rm2[4] = { xz + wy,          yz - wx,          1.0f - (xx + yy), 0.0f };

        float rv[4];
        t9_mat33_mul_vec3(rm0, rm1, rm2, v2, rv);
        for (int k = 0; k < 4; k++) {
            float t = (rv[k] + 0.0f) * s24_dir;
            vel[k] = (vel[k] + t) * s23_mul;
        }
    }

    // Random velocity noise from table *(0x04317910)
    {
        uint32_t tbl = m_ldp32(m, m_ldp32(m, 0x04317910u));
        uint16_t idx = m_ld16(m, x19 + 0xa8u);
        m_st16(m, x19 + 0xa8u, (uint16_t)(idx + 1u));
        uint32_t ent = tbl + (((uint32_t)idx & 0x1ffu) << 4);
        uint32_t a0  = m_ldp32(m, x19 + 0xa0u);
        vel[0] = vel[0] + (m_ldf32(m, ent + 0u) * m_ldf32(m, a0 + 0x9c0u));
        vel[1] = vel[1] + (m_ldf32(m, ent + 4u) * m_ldf32(m, a0 + 0x9c4u));
        vel[2] = vel[2] + (m_ldf32(m, ent + 8u) * m_ldf32(m, a0 + 0x9c8u));
        vel[3] = 0.0f;

        // Emitter inertia *(x19 + 0x48) > 0
        float dt = m_ldf32(m, x19 + 0x48u);
        if (dt > 0.0f) {
            float inv_dt = 1.0f / dt;
            float inh[4];
            m_ld_f4(m, x19 + 0x460u, inh);
            float inh_r = m_ldf32(m, a0 + 0x9d0u);
            float inh_m = m_ldf32(m, a0 + 0x9d4u);
            for (int k = 0; k < 4; k++) inh[k] = (inh[k] * inv_dt) * inh_r;
            float d2 = ((inh[2] * inh[2]) + (inh[0] * inh[0])) + ((inh[3] * inh[3]) + (inh[1] * inh[1]));
            if (t9_sqrtf_raw(d2) > inh_m) {
                if (d2 == 0.0f) {
                    inh[0] = inh[1] = inh[2] = inh[3] = 0.0f;
                } else {
                    float inv = arm_nr_rsqrt_f32(d2);
                    for (int k = 0; k < 4; k++) inh[k] = (inh[k] * inv) * inh_m;
                }
            }
            for (int k = 0; k < 4; k++) vel[k] = vel[k] + inh[k];
        }
    }

    // Transform world velocity *(x23 + 0x200) by inv(emitter_rot @ x19 + 0x410..0x43f) and add to vel
    {
        float r0[4], r1[4], r2[4], wv[4];
        m_ld_f4(m, x19 + 0x410u, r0);
        m_ld_f4(m, x19 + 0x420u, r1);
        m_ld_f4(m, x19 + 0x430u, r2);
        m_ld_f4(m, x23 + 0x200u, wv);
        float ic0[4], ic1[4], ic2[4], det;
        nn_mat33_invert_neon(r0, r1, r2, ic0, ic1, ic2, &det);
        if (det == 0.0f) {
            for (int k = 0; k < 4; k++) ic0[k] = ic1[k] = ic2[k] = 0.0f;
        }
        float tv[4];
        t9_mat33_mul_vec3(ic0, ic1, ic2, wv, tv);
        for (int k = 0; k < 4; k++) vel[k] = vel[k] + tv[k];

        uint32_t dst_v = m_ldp32(m, x20 + 0x08u) + off16;
        m_stf32(m, dst_v + 0u, vel[0]);
        m_stf32(m, dst_v + 4u, vel[1]);
        m_stf32(m, dst_v + 8u, vel[2]);
    }

    // Particle scale *(x20 + 0x18) + off16
    {
        float sx_v = m_ldf32(m, x27 + 0xa1cu);
        float sy_v = m_ldf32(m, x27 + 0xa20u);
        uint32_t sc_dst = m_ldp32(m, x20 + 0x18u) + off16;
        float k_u = m_ldf32(m, 0x039d63a0u);
        float out_sx, out_sy, out_sz;

        if (sx_v != sy_v) {
            uint32_t r0 = m_ld32(m, x19 + 0xacu);
            m_st32(m, x19 + 0xacu, r0 * 0x41c64e6du + 0x3039u);
            out_sx = m_ldf32(m, x23 + 0x140u) * (m_ldf32(m, x19 + 0x714u) * (1.0f - ((sx_v / k_100) * ((float)r0 * k_u))));

            uint32_t r1 = m_ld32(m, x19 + 0xacu);
            m_st32(m, x19 + 0xacu, r1 * 0x41c64e6du + 0x3039u);
            float sy2 = m_ldf32(m, x27 + 0xa20u);
            out_sy = m_ldf32(m, x23 + 0x144u) * (m_ldf32(m, x19 + 0x718u) * (1.0f - ((sy2 / k_100) * ((float)r1 * k_u))));

            uint32_t r2 = m_ld32(m, x19 + 0xacu);
            m_st32(m, x19 + 0xacu, r2 * 0x41c64e6du + 0x3039u);
            float sz2 = m_ldf32(m, x27 + 0xa24u);
            out_sz = (m_ldf32(m, x19 + 0x71cu) * (1.0f - ((sz2 / k_100) * ((float)r2 * k_u)))) * m_ldf32(m, x23 + 0x148u);
        } else {
            uint32_t r0 = m_ld32(m, x19 + 0xacu);
            m_st32(m, x19 + 0xacu, r0 * 0x41c64e6du + 0x3039u);
            float k_m100 = m_ldf32(m, 0x039d6280u); // -100.0f
            float f = ((sx_v / k_m100) * ((float)r0 * k_u)) + 1.0f;
            out_sx = m_ldf32(m, x23 + 0x140u) * (m_ldf32(m, x19 + 0x714u) * f);
            out_sy = (f * m_ldf32(m, x19 + 0x718u)) * m_ldf32(m, x23 + 0x144u);
            out_sz = (f * m_ldf32(m, x19 + 0x71cu)) * m_ldf32(m, x23 + 0x148u);
        }

        if (x28 != 0u) {
            out_sx = out_sx * m_ldf32(m, x28 + 0x40u);
            out_sy = out_sy * m_ldf32(m, x28 + 0x44u);
            out_sz = out_sz * m_ldf32(m, x28 + 0x48u);
        }
        m_stf32(m, sc_dst + 0u, out_sx);
        m_stf32(m, sc_dst + 4u, out_sy);
        m_stf32(m, sc_dst + 8u, out_sz);
    }

    // Age=0, scale.w, birth_frame, life
    m_st32(m, x24 + 4u, 0u);
    {
        uint32_t r0 = m_ld32(m, x19 + 0xacu);
        m_st32(m, x19 + 0xacu, r0 * 0x41c64e6du + 0x3039u);
        float p908 = m_ldf32(m, x27 + 0x908u);
        float t    = p908 * ((float)r0 * k_n2m32);
        float sw   = (p908 + 1.0f) + (t + t);
        m_stf32(m, m_ldp32(m, x20 + 0x18u) + off16 + 0xcu, sw);
    }

    uint32_t f44 = m_ld32(m, x19 + 0x44u);
    m_st32(m, x24 + 8u, f44);
    m_st32(m, m_ldp32(m, x20 + 0x08u) + off16 + 0xcu, f44);

    float life;
    if (m_ld8(m, x27 + 0x8f0u) != 0u) {
        life = m_ldf32(m, 0x039d6258u);
    } else {
        int64_t  v904 = (int64_t)(int32_t)m_ld32(m, x27 + 0x904u);
        uint32_t r0   = m_ld32(m, x19 + 0xacu);
        m_st32(m, x19 + 0xacu, r0 * 0x41c64e6du + 0x3039u);
        uint32_t hi = (uint32_t)(((uint64_t)r0 * (uint64_t)v904) >> 32);
        float base_l = m_ldf32(m, x19 + 0x6d8u);
        float l0 = base_l + (base_l * ((float)(int32_t)hi * m_ldf32(m, 0x039d5f34u)));
        life = m_ldf32(m, m_ldp32(m, x19 + 0x78u) + 0x64u) * (m_ldf32(m, x19 + 0x68u) * l0);
    }
    m_stf32(m, x24 + 0xcu, life);
    m_stf32(m, m_ldp32(m, x20 + 0x00u) + off16 + 0xcu, life);

    // Optional per-particle child struct x21 initialization
    if (x21 != 0u) {
        const uint64_t ones2 = 0x3f8000003f800000ull;
        const uint32_t one1  = 0x3f800000u;
        m_st32(m, x21 + 0x80u,  0u);
        m_st32(m, x21 + 0x84u,  f32_to_u32(life));
        m_st64(m, x21 + 0x88u,  ones2);
        m_st32(m, x21 + 0x90u,  one1);
        m_st64(m, x21 + 0x94u,  ones2);
        m_st64(m, x21 + 0x9cu,  ones2);
        m_st32(m, x21 + 0xa4u,  one1);
        m_st64(m, x21 + 0xa8u,  ones2);
        m_st64(m, x21 + 0xb0u,  ones2);
        m_st64(m, x21 + 0xb8u,  ones2);
        m_st64(m, x21 + 0xc0u,  ones2);
        m_st32(m, x21 + 0xc8u,  0u);
        m_st64(m, x21 + 0xccu,  0ull);
        m_st64(m, x21 + 0xd4u,  0ull);
        m_st64(m, x21 + 0xdcu,  0ull);
        m_st32(m, x21 + 0xe4u,  0u);
        m_st64(m, x21 + 0xe8u,  0ull);
        m_st64(m, x21 + 0xf0u,  0ull);
        m_st64(m, x21 + 0xf8u,  0ull);
        m_st64(m, x21 + 0x100u, 0ull);
        m_st32(m, x21 + 0x108u, one1);
        m_st64(m, x21 + 0x10cu, ones2);
        m_st64(m, x21 + 0x114u, ones2);
        m_st64(m, x21 + 0x11cu, ones2);
        m_st32(m, x21 + 0x124u, one1);
        m_st64(m, x21 + 0x128u, ones2);
        m_st64(m, x21 + 0x130u, ones2);
        m_st64(m, x21 + 0x138u, ones2);
        m_st64(m, x21 + 0x140u, ones2);
        m_st8(m,  x21 + 0x148u, 0u);
        m_st32(m, x21 + 0x149u, 0u);
        m_st16(m, x21 + 0x14du, 0u);
        m_st8(m,  x21 + 0x14fu, 0u);
        m_st64(m, x21 + 0x150u, 0ull);
    }

    // 4 random floats at *(x20 + 0x20) + off16
    {
        float k_u = m_ldf32(m, 0x039d63a0u);
        uint32_t rnd_dst = m_ldp32(m, x20 + 0x20u) + off16;
        for (uint32_t k = 0u; k < 4u; k++) {
            uint32_t r0 = m_ld32(m, x19 + 0xacu);
            m_st32(m, x19 + 0xacu, r0 * 0x41c64e6du + 0x3039u);
            m_stf32(m, rnd_dst + (k << 2), (float)r0 * k_u);
        }
    }

    // Rotation at *(x20 + 0x28) + off16
    {
        uint32_t r240 = m_ldp32(m, x19 + 0x240u);
        uint32_t r78  = m_ldp32(m, x19 + 0x78u);
        uint32_t dst  = m_ldp32(m, x20 + 0x28u) + off16;
        m_stf32(m, dst + 0x0u, m_ldf32(m, r240 + 0x330u) + m_ldf32(m, r78 + 0x120u));
        m_stf32(m, dst + 0x4u, m_ldf32(m, r240 + 0x334u) + m_ldf32(m, r78 + 0x124u));
        m_stf32(m, dst + 0x8u, m_ldf32(m, r240 + 0x338u) + m_ldf32(m, r78 + 0x128u));
        m_st32(m,  dst + 0xcu, 0u);
    }

    // Optional color buffers *(x20 + 0x30) & *(x20 + 0x38) = (1, 1, 1, 1)
    {
        uint32_t c0_p = m_ldp32(m, x20 + 0x30u);
        if (c0_p != 0u) {
            uint64_t lo = m_ld64(m, 0x039d51d0u);
            uint64_t hi = m_ld64(m, 0x039d51d8u);
            m_st64(m, c0_p + off16 + 0u, lo);
            m_st64(m, c0_p + off16 + 8u, hi);
            uint32_t c1_p = m_ldp32(m, x20 + 0x38u);
            m_st64(m, c1_p + off16 + 0u, lo);
            m_st64(m, c1_p + off16 + 8u, hi);
        }
    }

    // Child emitter spawn loop if *(res240 + 0x88) >= 1
    int32_t n_child = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u);
    if (n_child >= 1) {
        float id0[4], id1[4], id2[4];
        m_ld_f4(m, 0x039d5680u, id0);
        m_ld_f4(m, 0x039d59a0u, id1);
        m_ld_f4(m, 0x039d50f0u, id2);
        float z4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

        for (int32_t ci = 0; ; ) {
            uint32_t slot_va = x19 + (uint32_t)(ci << 3);
            uint64_t ch_res  = m_ld64(m, slot_va + 0x248u);
            if (ch_res == 0ull) {
                m_st64(m, x21, 0ull);
            } else if (m_ld8(m, m_ldp32(m, (uint32_t)ch_res + 0x10u) + 0x82cu) == 0u) {
                m_st64(m, x21, m_ld64(m, slot_va + 0x4d8u));
            } else {
                c->x[0] = (uint64_t)x23;
                c->x[1] = ch_res;
                c->x[2] = 0ull;
                c->x[3] = (uint64_t)x19;
                c->x[4] = (uint64_t)(uint32_t)ci;
                guest_call(c, 0x028d2f80ull);
                uint32_t ce = (uint32_t)c->x[0];
                if (ce != 0u) {
                    m_st64(m, x21, (uint64_t)ce);
                    m_st32(m, ce + 0x5e8u, m_ld32(m, x19 + 0x14u));
                    m_stf32(m, ce + 0x5f4u, life);
                    m_st32(m, ce + 0x5ecu, m_ld32(m, x19 + 0x1cu));
                    m_st32(m, ce + 0x5f0u, w22);
                    m_st32(m, ce + 0x5f8u, m_ld32(m, x19 + 0x44u));

                    uint32_t p_src = m_ldp32(m, x20 + 0x00u) + off16;
                    m_st64(m, ce + 0x600u, m_ld64(m, p_src));
                    m_st64(m, ce + 0x608u, (uint64_t)m_ld32(m, p_src + 8u));

                    uint32_t v_src = m_ldp32(m, x20 + 0x08u) + off16;
                    m_st64(m, ce + 0x610u, m_ld64(m, v_src));
                    m_st64(m, ce + 0x618u, (uint64_t)m_ld32(m, v_src + 8u));

                    uint32_t s_src = m_ldp32(m, x20 + 0x18u) + off16;
                    m_st64(m, ce + 0x620u, m_ld64(m, s_src));
                    m_st64(m, ce + 0x628u, m_ld64(m, s_src + 8u));

                    uint32_t r_src = m_ldp32(m, x20 + 0x28u) + off16;
                    m_st64(m, ce + 0x630u, m_ld64(m, r_src));
                    m_st64(m, ce + 0x638u, m_ld64(m, r_src + 8u));

                    uint32_t n_src = m_ldp32(m, x20 + 0x20u) + off16;
                    m_st64(m, ce + 0x640u, m_ld64(m, n_src));
                    m_st64(m, ce + 0x648u, m_ld64(m, n_src + 8u));

                    m_st_f4(m, ce + 0x3d0u, id0);
                    m_st_f4(m, ce + 0x3e0u, id1);
                    m_st_f4(m, ce + 0x3f0u, id2);
                    m_st_f4(m, ce + 0x400u, z4);
                    m_st_f4(m, ce + 0x410u, id0);
                    m_st_f4(m, ce + 0x420u, id1);
                    m_st_f4(m, ce + 0x430u, id2);
                    m_st_f4(m, ce + 0x440u, z4);
                }
            }
            ci++;
            x21 += 8u;
            if (ci >= (int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u)) break;
        }
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t9_table[] = {
    { 0x02b54cb0u, hle_game_02b54cb0, "game_02b54cb0" }, // nn::vfx::ViewParam::Set (548 insns, pure leaf)
    { 0x02aa8250u, hle_game_02aa8250, "game_02aa8250" }, // agl::sdw::DepthShadow LiSPSM cascade math (751 insns)
    { 0x0178e580u, hle_game_0178e580, "game_0178e580" }, // Atmospheric Rayleigh/Mie sky scattering (541 insns)
    { 0x029a6f70u, hle_game_029a6f70, "game_029a6f70" }, // sead::Projection::doUpdateDeviceMatrix (101 insns, pure leaf)
    { 0x029a6c70u, hle_game_029a6c70, "game_029a6c70" }, // sead::Projection::updateMatrixImpl_ (28 insns)
    { 0x0179d920u, hle_game_0179d920, "game_0179d920" }, // VolumetricEffect AABB/SpotLight math (249 insns)
    { 0x01163250u, hle_game_01163250, "game_01163250" }, // .pbc 4-corner ground-attribute bitmask query (70 insns)
    { 0x01da4020u, hle_game_01da4020, "game_01da4020" }, // State validity leaf (11 insns, 3,711 call sites)
    { 0x01ef8150u, hle_game_01ef8150, "game_01ef8150" }, // Village/field struct table lookup (24 insns + inlined)
    { 0x03201100u, hle_game_03201100, "game_03201100" }, // mc::JobDelegate::invoke (15 insns, 1 BLR)
    { 0x028d9d00u, hle_game_028d9d00, "game_028d9d00" }, // nn::vfx::Emitter SIMD particle spawn & init (1,496 insns)
};

const GameHotHleEntry *game_hot_hle_t9_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t9_table) / sizeof(g_game_hot_hle_t9_table[0]));
    }
    return g_game_hot_hle_t9_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t9_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t9_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
