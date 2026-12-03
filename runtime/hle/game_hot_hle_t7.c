// Native C HLE implementations of Tier-7 ACNH v1.0.0 pure-3D island gameplay hotspots.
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
#include "game_hot_hle_t7.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#include "game_hot_hle_t9.h"
#include "game_hot_hle_t11.h"
#include "game_hot_hle_t12_mdl.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe & ARM64-exact scalar helpers (32-bit compact guest VA)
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

static inline void m_copy_u32s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        m_st32(m, dst + (i << 2), m_ld32(m, src + (i << 2)));
    }
}

// Acquire byte load (LDARB) and exclusive 32-bit fetch-add (LDXR/STXR)
static inline uint8_t m_lda8(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    return m_ld8(c->mem, a);
#else
    return (uint8_t)lda8(c, (uint64_t)a);
#endif
}

static inline uint32_t m_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t delta) {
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

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 SDIV + MSUB signed remainder (b == 0 -> a, INT32_MIN % -1 -> 0)
static inline int32_t arm_smod32(int32_t a, int32_t b) {
    if (b == 0) return a;
    if (a == INT32_MIN && b == -1) return 0;
    return a % b;
}

// Exact AArch64 FNMUL: -(a * b), matching ARM64 FPNeg(FPMul) NaN sign behavior
static inline float arm_fnmul_f32(float a, float b) {
    float p = a * b;
    if (isnan(p) && !isnan(a) && !isnan(b)) {
        return u32_to_f32(0x7fc00000u); // 0 * inf -> default positive qNaN
    }
    return u32_to_f32(f32_to_u32(p) ^ 0x80000000u);
}

// Exact AArch64 FNEG: bitwise sign flip (even on NaN)
static inline float arm_fneg_f32(float a) {
    return u32_to_f32(f32_to_u32(a) ^ 0x80000000u);
}

// Exact AArch64 popcount32 (inlined 0x0298b590 SWAR, zero libgcc helpers on PPC32)
static inline uint32_t arm_popcount32(uint32_t x) {
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0f0f0f0fu;
    x = x + (x >> 8);
    x = x + (x >> 16);
    return x & 0x3fu;
}

// Prevent GCC/Clang from merging sinf+cosf into sincosf or folding across fp-contract
static __attribute__((noinline)) float hle_sinf_exact(float x) {
    return sinf(x);
}

static __attribute__((noinline)) float hle_cosf_exact(float x) {
    return cosf(x);
}

// Exact AArch64 FRECPE (float32, RN default) + FRECPS (2.0 - a*b with inf*0 -> 2.0)
static const uint8_t t7_recip_tab[256] = {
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
    uint32_t est = (uint32_t)t7_recip_tab[frac >> 15];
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

static inline void v4_mls_s(float acc[4], const float a[4], float s) {
#ifdef __WIIU__
    float ns = arm_fneg_f32(s);
    v4_mla_s(acc, a, ns);
#else
    acc[0] = fmaf(-a[0], s, acc[0]);
    acc[1] = fmaf(-a[1], s, acc[1]);
    acc[2] = fmaf(-a[2], s, acc[2]);
    acc[3] = fmaf(-a[3], s, acc[3]);
#endif
}

static inline void v4_mls(float acc[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vc0, vc1, vr0, vr1;
    __asm__ volatile(
        "psq_l    %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l    %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l    %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l    %[vb1], 8(%[b]), 0, 0\n\t"
        "psq_l    %[vc0], 0(%[acc]), 0, 0\n\t"
        "psq_l    %[vc1], 8(%[acc]), 0, 0\n\t"
        "ps_nmsub %[vr0], %[va0], %[vb0], %[vc0]\n\t"
        "ps_nmsub %[vr1], %[va1], %[vb1], %[vc1]\n\t"
        "psq_st   %[vr0], 0(%[acc]), 0, 0\n\t"
        "psq_st   %[vr1], 8(%[acc]), 0, 0"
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

static inline void v4_sub(float r[4], const float a[4], const float b[4]) {
#ifdef __WIIU__
    double va0, va1, vb0, vb1, vr0, vr1;
    __asm__ volatile(
        "psq_l  %[va0], 0(%[a]), 0, 0\n\t"
        "psq_l  %[va1], 8(%[a]), 0, 0\n\t"
        "psq_l  %[vb0], 0(%[b]), 0, 0\n\t"
        "psq_l  %[vb1], 8(%[b]), 0, 0\n\t"
        "ps_sub %[vr0], %[va0], %[vb0]\n\t"
        "ps_sub %[vr1], %[va1], %[vb1]\n\t"
        "psq_st %[vr0], 0(%[r]), 0, 0\n\t"
        "psq_st %[vr1], 8(%[r]), 0, 0"
        : [va0] "=&f"(va0), [va1] "=&f"(va1), [vb0] "=&f"(vb0), [vb1] "=&f"(vb1),
          [vr0] "=&f"(vr0), [vr1] "=&f"(vr1), "=m"(*(float (*)[4])r)
        : [a] "b"(a), [b] "b"(b), [r] "b"(r),
          "m"(*(const float (*)[4])a), "m"(*(const float (*)[4])b));
#else
    r[0] = a[0] - b[0];
    r[1] = a[1] - b[1];
    r[2] = a[2] - b[2];
    r[3] = a[3] - b[3];
#endif
}

// ============================================================================
// Shared inline helpers
// ============================================================================

// Per-core TLS lookup used by 0x02b52790, 0x02b52cd0, 0x02af9640
static inline uint32_t helper_get_tls_core(Cpu *c, uint32_t tls_slot_ptr) {
    c->x[0] = (uint64_t)m_ld32(c->mem, tls_slot_ptr);
    guest_call(c, 0x0320e5c0ull); // nn::os::GetTlsValue
    if (c->x[0] != 0ull) {
        return (uint32_t)c->x[0] - 1u;
    }
    guest_call(c, 0x0320e5e0ull); // nn::os::GetCurrentCoreNumber
    return (uint32_t)c->x[0];
}

// Bit-exact transpose of 3x4 row-major matrix -> 4x4 column-major (4th row = 0)
static inline void helper_transpose_3x4_to_4x4(uint8_t *m, uint32_t dst_va, uint32_t src_va) {
    for (uint32_t col = 0u; col < 4u; col++) {
        uint32_t d = dst_va + (col << 4);
        m_st32(m, d + 0u,  m_ld32(m, src_va + 0x00u + (col << 2)));
        m_st32(m, d + 4u,  m_ld32(m, src_va + 0x10u + (col << 2)));
        m_st32(m, d + 8u,  m_ld32(m, src_va + 0x20u + (col << 2)));
        m_st32(m, d + 12u, 0u);
    }
}

// Bit-exact transpose of 4x4 matrix (matches ARM64 ld4 + stp)
static inline void helper_transpose_4x4(uint8_t *m, uint32_t dst_va, uint32_t src_va) {
    for (uint32_t col = 0u; col < 4u; col++) {
        uint32_t d = dst_va + (col << 4);
        m_st32(m, d + 0u,  m_ld32(m, src_va + 0x00u + (col << 2)));
        m_st32(m, d + 4u,  m_ld32(m, src_va + 0x10u + (col << 2)));
        m_st32(m, d + 8u,  m_ld32(m, src_va + 0x20u + (col << 2)));
        m_st32(m, d + 12u, m_ld32(m, src_va + 0x30u + (col << 2)));
    }
}

// Inlined 0x0152b260 (5 insns): default-construct 2D tile struct
static inline void helper_0152b260_init_tile(uint8_t *m, uint32_t dst_va) {
    uint64_t vt = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, dst_va,      vt);
    m_st64(m, dst_va + 8u, 0ull);
}

// Inlined 0x0152b3a0 (13 insns): copy-construct 2D tile struct
static inline void helper_0152b3a0_copy_tile(uint8_t *m, uint32_t dst_va, uint32_t src_va) {
    uint64_t vt = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st32(m, dst_va + 8u,  m_ld32(m, src_va + 8u));
    m_st32(m, dst_va + 12u, m_ld32(m, src_va + 12u));
    m_st64(m, dst_va,       vt);
}

// ============================================================================
// 1. 0x01493dc0: Field item/tile visibility & dirty-bitset manager (369 insns)
// ============================================================================

void hle_game_01493dc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xb0ull);
    c->sp = (uint64_t)sp_va;

    // Step 1: drain dirty bitset if *(x19 + 0x174) == 0
    if (m_ld32(m, x19 + 0x174u) == 0u) {
        uint32_t bitset_a = m_ldp32(m, 0x042e22e8u);
        uint32_t total    = 0u;
        for (uint32_t i = 0u; i < 0x900u; i++) {
            total += arm_popcount32(m_ld32(m, bitset_a + (i << 2)));
        }
        int32_t rem = (int32_t)total;
        if (rem >= 1) {
            uint32_t bs_a = m_ldp32(m, 0x042e22e8u);
            uint32_t bs_b = m_ldp32(m, 0x042e22d8u);
            uint32_t tmp_tile = sp_va + 0x30u;
            do {
                c->x[0] = (uint64_t)bs_a;
                c->x[8] = (uint64_t)tmp_tile; // AArch64 sret in x8
                guest_call(c, 0x014ac7b0ull);

                c->x[0] = (uint64_t)tmp_tile;
                c->x[1] = (uint64_t)m_ld32(m, x19 + 0x230u);
                guest_call(c, 0x014a8880ull);
                if ((uint32_t)c->x[0] == 0u) {
                    c->x[0] = (uint64_t)bs_b;
                    c->x[1] = (uint64_t)tmp_tile;
                    c->x[2] = 1ull;
                    guest_call(c, 0x014ac570ull);
                }

                c->x[0] = (uint64_t)bs_a;
                c->x[1] = (uint64_t)tmp_tile;
                c->x[2] = 0ull;
                guest_call(c, 0x014ac570ull);

                rem--;
            } while (rem > 0);
        }
    }

    // Step 2: static RTTI guard + vtable[0x10] type check on *(x19 + 0x60)
    uint32_t x20      = m_ldp32(m, x19 + 0x60u);
    uint32_t guard_va = m_ldp32(m, 0x042d24a8u);
    if ((m_lda8(c, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        guest_call(c, 0x0320e3e0ull); // __cxa_guard_acquire
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = m_ld64(m, 0x042d1908u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x042d24b0u), vt);
            c->x[0] = (uint64_t)guard_va;
            guest_call(c, 0x0320e3f0ull); // __cxa_guard_release
        }
    }
    if (x20 == 0u) {
        c->sp = saved_sp;
        return;
    }

    {
        uint32_t vtbl = m_ldp32(m, x20);
        uint64_t fn   = m_ld64(m, vtbl + 0x10u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)m_ldp32(m, 0x042d24b0u);
        guest_call(c, fn);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            c->sp = saved_sp;
            return;
        }
    }

    // Step 3: compute visibility scale s8 via 0x0177abe0
    uint32_t x24 = x19 + 0x38cb8u;
    {
        uint32_t g780 = m_ldp32(m, m_ldp32(m, 0x042d0780u));
        c->x[0] = (uint64_t)m_ldp32(m, g780 + 0x70u);
        guest_call(c, 0x0177abe0ull);
    }
    float s0 = v_getf32(&c->v[0], 0);
    // fcmp s0, #2.0; b.ls -> ls is (s0 <= 2.0f), FALSE for NaN!
    float s8;
    if (!(s0 <= 2.0f)) {
        s8 = ((s0 + (-2.0f)) * (-0.25f)) + 1.0f;
    } else {
        s8 = 1.0f;
    }

    // Step 4: pass 1 over entries [0 .. min(1000, *(x24 + 0x18)))
    for (uint32_t i = 0u; i < 0x3e8u; i++) {
        int32_t cnt = (int32_t)m_ld32(m, x24 + 0x18u);
        if ((int32_t)i >= cnt) break;

        uint32_t ent = x19 + i * 0xe8u;
        if (m_ld32(m, ent + 0x33cu) == 4u) continue;

        uint32_t item_va = ent + 0x278u;
        uint32_t arg3_va = sp_va + 0x30u;
        m_st32(m, arg3_va, m_ld32(m, x19 + 0x230u));
        c->x[0] = (uint64_t)item_va;
        c->x[1] = (uint64_t)x20;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)arg3_va;
        v_set32(&c->v[0], f32_to_u32(s8));
        guest_call(c, 0x0149aab0ull);

        uint32_t flg_va = ent + 0x348u;
        uint64_t flg    = m_ld64(m, flg_va);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            uint64_t flg2 = flg | 0x80000000ull;
            m_st64(m, flg_va, flg2);
            if ((flg & 0x00200104ull) == 0ull) {
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e22d8u);
                c->x[1] = (uint64_t)(ent + 0x2e8u);
                c->x[2] = 1ull;
                guest_call(c, 0x014ac570ull);
                flg2 = m_ld64(m, flg_va);
            }
            if ((flg2 & 0x80ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)item_va;
                guest_call(c, 0x01494390ull);
            }
        } else {
            uint64_t flg2 = flg & ~0x80000000ull;
            m_st64(m, flg_va, flg2);
            if ((flg & 0x80ull) != 0ull) {
                uint32_t tx_i = m_ld32(m, ent + 0x2f0u);
                uint32_t tz_i = m_ld32(m, ent + 0x2f4u);
                for (uint32_t j = 0u; j < 0x3e8u; j++) {
                    int32_t cnt2 = (int32_t)m_ld32(m, x24 + 0x18u);
                    if ((int32_t)j >= cnt2) break;
                    if (j == i) continue;
                    uint32_t oth = x19 + j * 0xe8u;
                    if (m_ld32(m, oth + 0x2f0u) == tx_i && m_ld32(m, oth + 0x2f4u) == tz_i) {
                        uint32_t of_va = oth + 0x348u;
                        m_st64(m, of_va, m_ld64(m, of_va) | 0x40000000ull);
                    }
                }
                flg2 = m_ld64(m, flg_va);
            }
            if ((flg2 & 0x10000ull) != 0ull) {
                c->x[0] = (uint64_t)(ent + 0x2f8u);
                guest_call(c, 0x014a4340ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    int32_t q_cnt = (int32_t)m_ld32(m, x24 + 0x10u);
                    int32_t q_cap = (int32_t)m_ld32(m, x24 + 8u);
                    if (q_cnt < q_cap) {
                        int32_t q_head = (int32_t)m_ld32(m, x24 + 12u);
                        m_st32(m, x24 + 0x10u, (uint32_t)(q_cnt + 1));
                        int32_t q_pos = q_head + q_cnt;
                        if (q_pos >= q_cap) q_pos -= q_cap;
                        uint32_t q_dst = m_ldp32(m, x24) + (uint32_t)(q_pos << 4);
                        helper_0152b260_init_tile(m, q_dst);
                        if (q_dst != 0u) {
                            m_st32(m, q_dst + 8u,  m_ld32(m, ent + 0x2f0u));
                            m_st32(m, q_dst + 12u, m_ld32(m, ent + 0x2f4u));
                        }
                    }
                }
            }
        }
    }

    // Step 5: pass 2 over entries
    for (uint32_t i = 0u; i < 0x3e8u; i++) {
        int32_t cnt = (int32_t)m_ld32(m, x24 + 0x18u);
        if ((int32_t)i >= cnt) break;

        uint32_t ent = x19 + i * 0xe8u;
        if (m_ld32(m, ent + 0x33cu) == 4u) continue;
        if ((m_ld8(m, ent + 0x357u) & 0x80u) != 0u) continue;
        if ((m_ld8(m, ent + 0x34bu) & 0x40u) != 0u) continue;

        uint32_t tile_va = ent + 0x2e8u;
        uint32_t tmp30   = sp_va + 0x30u;
        helper_0152b3a0_copy_tile(m, tmp30, tile_va);
        c->x[0] = (uint64_t)tmp30;
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x230u);
        guest_call(c, 0x014a8880ull);
        uint32_t w21 = (uint32_t)c->x[0];

        if (w21 == 0u || (w21 == 2u && (m_ld32(m, ent + 0x348u) & 0x80000000u) != 0u)) {
            uint32_t tmp10 = sp_va + 0x10u;
            helper_0152b3a0_copy_tile(m, tmp10, tile_va);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)tmp10;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            guest_call(c, 0x014944a0ull);
        } else {
            uint32_t tx_i = m_ld32(m, ent + 0x2f0u);
            uint32_t tz_i = m_ld32(m, ent + 0x2f4u);
            for (uint32_t j = 0u; j < 0x3e8u; j++) {
                int32_t cnt2 = (int32_t)m_ld32(m, x24 + 0x18u);
                if ((int32_t)j >= cnt2) break;
                uint32_t oth = x19 + j * 0xe8u;
                if (j == i) {
                    uint32_t of_va = oth + 0x348u;
                    m_st64(m, of_va, (m_ld64(m, of_va) & ~0xc0000000ull) | 0x40000000ull);
                } else if ((m_ld8(m, oth + 0x357u) & 0x80u) == 0u) {
                    if (m_ld32(m, oth + 0x2f0u) == tx_i && m_ld32(m, oth + 0x2f4u) == tz_i) {
                        uint32_t of_va = oth + 0x348u;
                        m_st64(m, of_va, (m_ld64(m, of_va) & ~0xc0000000ull) | 0x40000000ull);
                    }
                }
            }
        }
    }

    // Step 6: clear bit 30 on all non-4 entries (subsumes redundant Loop A + Loop B)
    for (uint32_t i = 0u; i < 0x3e8u; i++) {
        int32_t cnt = (int32_t)m_ld32(m, x24 + 0x18u);
        if ((int32_t)i >= cnt) break;
        uint32_t ent = x19 + i * 0xe8u;
        if (m_ld32(m, ent + 0x33cu) != 4u) {
            uint32_t flg_va = ent + 0x348u;
            m_st64(m, flg_va, m_ld64(m, flg_va) & ~0x40000000ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x02b52790: VFX/Ptcl pass draw submission & 4x4 matrix transpose (275 insns)
// ============================================================================

void hle_game_02b52790(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if ((m_ld8(m, x19 + 0x39cu) & 2u) != 0u) return;

    uint32_t x25 = (uint32_t)c->x[1];
    uint32_t x23 = (uint32_t)c->x[2];
    int32_t  w24 = (int32_t)c->x[3];
    uint32_t w21 = (uint32_t)c->x[4];
    uint32_t x20 = (uint32_t)c->x[5];
    uint32_t w22 = (uint32_t)c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x360ull);
    c->sp = (uint64_t)sp_va;

    uint32_t tls_slot_ptr = m_ldp32(m, 0x042d2198u);

    // 1. Start profiling tick if per-core flag == 0
    int32_t core0 = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
    if (m_ld8(m, x19 + 0x194cu + (uint32_t)core0) == 0u) {
        m_st32(m, x19 + 0x1940u + (uint32_t)(core0 << 2), 2u);
        guest_call(c, 0x0320e420ull); // nn::os::GetSystemTick
        m_st64(m, x19 + 0x1928u + (uint32_t)(core0 << 3), c->x[0]);
    }

    // 2. Optionally call 0x029c36d0 if state byte != 1 or param mismatch
    uint32_t need_setup = 1u;
    uint32_t c0_val     = m_ld32(m, x20 + 0xc0u);
    if (m_ld8(m, x25 + 0x101u) == 1u) {
        if (c0_val == (uint32_t)m_ld8(m, x25 + 0x102u)) {
            need_setup = 0u;
        }
    }
    if (need_setup != 0u) {
        c->x[0] = (uint64_t)x25;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)c0_val;
        guest_call(c, 0x029c36d0ull);
    }

    // 3. Set per-core layer mask on *(x19 + 0x18)
    uint32_t gfx1 = m_ldp32(m, x19 + 0x18u);
    int32_t core1 = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
    if ((int32_t)m_ld32(m, gfx1 + 0x1c0u) > core1) {
        uint32_t mask = 1u << (m_ld32(m, x20 + 0xb0u) & 31u);
        uint32_t arr  = m_ldp32(m, gfx1 + 0x1c8u);
        m_st32(m, arr + (uint32_t)(core1 * 0x7d8), mask);
    }

    // 4. Set per-core mode at +8
    int32_t mode3d8 = (int32_t)m_ld32(m, x19 + 0x3d8u);
    if (mode3d8 != -1) {
        uint32_t gfx2 = m_ldp32(m, x19 + 0x18u);
        int32_t core2 = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
        int32_t mval  = (int32_t)m_ld32(m, x19 + 0x3d8u);
        if (mval <= 2 && (int32_t)m_ld32(m, gfx2 + 0x1c0u) > core2) {
            uint32_t arr = m_ldp32(m, gfx2 + 0x1c8u);
            m_st32(m, arr + (uint32_t)(core2 * 0x7d8) + 8u, (uint32_t)mval);
        }
    } else if (m_ld32(m, x20 + 0xb8u) != 0u) {
        uint32_t gfx2 = m_ldp32(m, x19 + 0x18u);
        int32_t core2 = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
        int32_t mval  = (int32_t)m_ld32(m, x20 + 0xb8u);
        if (mval <= 2 && (int32_t)m_ld32(m, gfx2 + 0x1c0u) > core2) {
            uint32_t arr = m_ldp32(m, gfx2 + 0x1c8u);
            m_st32(m, arr + (uint32_t)(core2 * 0x7d8) + 8u, (uint32_t)mval);
        }
    }

    // 5. Optional callback *(x19 + 0x3a0)
    uint64_t cb_fn = m_ld64(m, x19 + 0x3a0u);
    if (cb_fn != 0ull) {
        c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
        c->x[1] = (uint64_t)x20;
        guest_call(c, cb_fn);
    }

    // 6. Transpose view (3x4 -> 4x4 @ sp+0x60) & proj (4x4 @ sp+0x20), build cam pos @ sp+0x10
    uint32_t gfx3 = m_ldp32(m, x19 + 0x18u);
    helper_transpose_3x4_to_4x4(m, sp_va + 0x60u, x20);
    helper_transpose_4x4(m, sp_va + 0x20u, x20 + 0x30u);

    m_st64(m, sp_va + 0x10u, m_ld64(m, x20 + 0x70u));
    m_st32(m, sp_va + 0x18u, m_ld32(m, x20 + 0x78u));
    m_st32(m, sp_va + 0x1cu, 0u);

    uint32_t s0_bits = m_ld32(m, x20 + 0x7cu);
    uint32_t s1_bits = m_ld32(m, x20 + 0x80u);
    uint32_t s2_bits = m_ld32(m, 0x039d6178u);
    uint32_t s3_bits = m_ld32(m, x20 + 0x88u);
    uint32_t s4_bits = m_ld32(m, m_ldp32(m, 0x0431b090u));

    uint32_t cmd_buf = x25 + 8u;
    c->x[0] = (uint64_t)(sp_va + 0xa8u);
    c->x[1] = (uint64_t)(sp_va + 0x60u);
    c->x[2] = (uint64_t)(sp_va + 0x20u);
    c->x[3] = (uint64_t)(sp_va + 0x10u);
    v_set32(&c->v[0], s0_bits);
    v_set32(&c->v[1], s1_bits);
    v_set32(&c->v[2], s2_bits);
    v_set32(&c->v[3], s3_bits);
    v_set32(&c->v[4], s4_bits);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02b54cb0(c);
#else
    guest_call(c, 0x02b54cb0ull);
#endif

    // 7. Call 0x028f04a0(gfx3, core, x25 + 8, sp + 0xa8)
    uint32_t core3 = helper_get_tls_core(c, tls_slot_ptr);
    c->x[0] = (uint64_t)gfx3;
    c->x[1] = (uint64_t)core3;
    c->x[2] = (uint64_t)cmd_buf;
    c->x[3] = (uint64_t)(sp_va + 0xa8u);
    guest_call(c, 0x028f04a0ull);

    // 8. Loop w24 times calling 0x028f0890(gfx, core, x23[i], w21)
    if (w24 >= 1) {
        for (int32_t i = 0; i < w24; i++) {
            uint32_t gfx_i  = m_ldp32(m, x19 + 0x18u);
            uint32_t core_i = helper_get_tls_core(c, tls_slot_ptr);
            uint32_t grp    = m_ld32(m, x23 + (uint32_t)(i << 2));
            c->x[0] = (uint64_t)gfx_i;
            c->x[1] = (uint64_t)core_i;
            c->x[2] = (uint64_t)grp;
            c->x[3] = (uint64_t)w21;
            guest_call(c, 0x028f0890ull);
        }
    }

    // 9. Optional group 0x3f if (w22 & 1)
    if ((w22 & 1u) != 0u) {
        uint32_t gfx_f  = m_ldp32(m, x19 + 0x18u);
        uint32_t core_f = helper_get_tls_core(c, tls_slot_ptr);
        c->x[0] = (uint64_t)gfx_f;
        c->x[1] = (uint64_t)core_f;
        c->x[2] = 0x3full;
        c->x[3] = (uint64_t)w21;
        guest_call(c, 0x028f0890ull);
    }

    // 10. Install callback 0x02b52be0 at *(gfx + 0x15c8) & flush via 0x028f0a60
    m_st64(m, m_ldp32(m, x19 + 0x18u) + 0x15c8u, 0x02b52be0ull);
    {
        uint32_t gfx_a  = m_ldp32(m, x19 + 0x18u);
        uint32_t core_a = helper_get_tls_core(c, tls_slot_ptr);
        c->x[0] = (uint64_t)gfx_a;
        c->x[1] = (uint64_t)core_a;
        c->x[2] = (uint64_t)cmd_buf;
        c->x[3] = 1ull;
        c->x[4] = (uint64_t)x20;
        guest_call(c, 0x028f0a60ull);
    }

    // 11. Reset per-core mode at +8 to 0
    {
        uint32_t gfx_r = m_ldp32(m, x19 + 0x18u);
        int32_t core_r = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
        if ((int32_t)m_ld32(m, gfx_r + 0x1c0u) > core_r) {
            uint32_t arr = m_ldp32(m, gfx_r + 0x1c8u);
            m_st32(m, arr + (uint32_t)(core_r * 0x7d8) + 8u, 0u);
        }
    }

    // 12. End profiling tick if per-core flag == 0
    int32_t core_e = (int32_t)helper_get_tls_core(c, tls_slot_ptr);
    if (m_ld8(m, x19 + 0x194cu + (uint32_t)core_e) == 0u) {
        guest_call(c, 0x0320e420ull); // nn::os::GetSystemTick
        uint64_t now  = c->x[0];
        uint64_t prev = m_ld64(m, x19 + 0x1928u + (uint32_t)(core_e << 3));
        uint32_t slot_va = x19 + 0x1940u + (uint32_t)(core_e << 2);
        int32_t  slot = (int32_t)m_ld32(m, slot_va);
        uint32_t acc_va = x19 + 0x18f8u + (uint32_t)(slot << 3);
        m_st64(m, acc_va, m_ld64(m, acc_va) + (now - prev));
        m_st32(m, slot_va, 0xffffffffu);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 3. 0x028d7d70: Ptcl Emitter CalcEmitter (633 insns, 208 FP/SIMD)
// ============================================================================

// Inlined 0x028cfb70 (27 insns, pure leaf)
static inline uint32_t helper_028cfb70(uint8_t *m, uint32_t x19, uint32_t w1) {
    if (w1 != 1u) {
        if (w1 != 2u) return 0u;
        if (m_ld8(m, x19 + 9u) == 0u && m_ld8(m, x19 + 10u) == 0u) return 0u;
    }
    m_st16(m, x19 + 9u, 0u);
    uint32_t p0  = m_ldp32(m, m_ldp32(m, x19 + 0x4d0u));
    int32_t  den = (int32_t)m_ld32(m, p0);
    int32_t  nxt = (int32_t)m_ld32(m, x19 + 0x30u) + 1;
    uint32_t idx = (uint32_t)arm_smod32(nxt, den);
    m_st32(m, x19 + 0x30u, idx);
    m_st64(m, x19 + 0xc0u, (uint64_t)(x19 + idx * 0x58u + 0xc8u));
    return 1u;
}

// Inlined 0x028cff30 (15 insns, pure leaf)
static inline uint32_t helper_028cff30(const uint8_t *m, uint32_t x19) {
    uint32_t x8 = m_ldp32(m, x19 + 0xa0u);
    uint32_t b  = m_ld8(m, x8 + 0x880u);
    if (b <= 0xdu && (((1u << b) & 0x2064u) != 0u) && m_ld32(m, x8 + 0x8bcu) == 0u) {
        return 1u;
    }
    return 0u;
}

// Inlined 0x028cfd10 (28 insns, pure leaf)
static inline uint32_t helper_028cfd10(const uint8_t *m, uint32_t x19) {
    uint32_t x8 = m_ldp32(m, x19 + 0x78u);
    if (m_ld8(m, x8 + 0x1eu) == 0u) return 0u;
    int32_t w9 = (int32_t)m_ld32(m, x8 + 0x270u);
    if (w9 >= 0) {
        float s1 = (float)(int32_t)m_ld32(m, x8 + 0x278u);
        float s2 = m_ldf32(m, x19 + 0x64u);
        float s3 = (float)w9;
        float lim = (s2 + s1) + s3;
        float s0 = m_ldf32(m, x19 + 0x44u);
        if (s0 < lim) return 0u;
    }
    uint32_t a0 = m_ldp32(m, x19 + 0xa0u);
    if (m_ld8(m, a0 + 0x792u) != 0u) return 1u;
    return ((int32_t)m_ld32(m, x19 + 0x2cu) <= 0) ? 1u : 0u;
}

void hle_game_028d7d70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint32_t w20 = (uint32_t)c->x[3];
    uint32_t w23 = (uint32_t)c->x[4];
    uint32_t w27 = (uint32_t)c->x[5];
    float    s8  = v_getf32(&c->v[0], 0);

    uint32_t x26 = m_ldp32(m, x19 + 0xa0u);
    float    s9  = m_ldf32(m, x19 + 0x44u);
    uint32_t x25 = m_ldp32(m, x19 + 0x78u);
    uint32_t w21 = m_ld32(m, x26 + 0x83cu);
    uint32_t w24 = m_ld32(m, x26 + 0x844u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t r_cfb70 = helper_028cfb70(m, x19, w2);
    if ((r_cfb70 & 1u) != 0u) {
        m_stf32(m, x19 + 0x4cu, s8);
    } else if (m_ld8(m, x19 + 1u) != 0u) {
        m_stf32(m, x19 + 0x4cu, m_ldf32(m, x19 + 0x4cu) + s8);
    }
    if (m_ld8(m, x19 + 7u) != 0u) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    // Advance ring index *(x19 + 0x9a0)
    {
        uint32_t p0  = m_ldp32(m, m_ldp32(m, x19 + 0x4d0u));
        int32_t  den = (int32_t)m_ld32(m, p0);
        int32_t  nxt = (int32_t)m_ld32(m, x19 + 0x9a0u) + 1;
        m_st32(m, x19 + 0x9a0u, (uint32_t)arm_smod32(nxt, den));
    }

    float s10 = (float)w21;
    float s11 = (float)(w24 + w21);

    // Call 0x028cd840(&{x19, r_cfb70 & 1})
    m_st64(m, sp_va,      (uint64_t)x19);
    m_st8(m,  sp_va + 8u, (uint8_t)(r_cfb70 & 1u));
    c->x[0] = (uint64_t)sp_va;
    guest_call(c, 0x028cd840ull);

    uint8_t b0 = m_ld8(m, x19);
    m_stf32(m, x19 + 0x48u, s8);
    if (b0 != 0u && m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x82cu) != 0u) {
        float ratio = (float)m_ld32(m, x26 + 0x840u) / m_ldf32(m, 0x039d6408u); // / 100.0f
        s11 = m_ldf32(m, x19 + 0x5f4u);
        s10 = s11 * ratio;
        if (m_ld8(m, x26 + 0x838u) != 0u) {
            s11 = s10 + (float)m_ld32(m, x26 + 0x844u);
        }
    }

    // Emitter anim curves (14 slots) or fallback static copy
    uint32_t res240 = m_ldp32(m, x19 + 0x240u);
    m_st32(m, x19 + 0xcu, 0u);
    int run_anims = (m_ld8(m, res240 + 1u) != 0u) &&
                    (b0 == 0u || m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x82cu) != 0u);
    if (run_anims) {
        for (uint32_t k = 0u; k < 0xeu; k++) {
            uint32_t anim_p = m_ldp32(m, res240 + 0x298u + (k << 3));
            if (anim_p != 0u && m_ld8(m, anim_p) != 0u) {
                uint32_t flag_va = x19 + 0x738u + k;
                if (m_ld8(m, flag_va) == 0u || m_ld8(m, anim_p + 1u) != 0u) {
                    c->x[0] = (uint64_t)(x19 + 0x690u + k * 0xcu);
                    c->x[1] = (uint64_t)flag_va;
                    c->x[2] = (uint64_t)anim_p;
                    v_set32(&c->v[0], m_ld32(m, x19 + 0x44u));
                    guest_call(c, 0x028ddd90ull);
                    m_st32(m, x19 + 0xcu, m_ld32(m, x19 + 0xcu) + 1u);
                    res240 = m_ldp32(m, x19 + 0x240u);
                }
            }
        }
        uint32_t p2e0 = m_ldp32(m, res240 + 0x2e0u);
        if (p2e0 != 0u && m_ld8(m, p2e0) != 0u &&
            (m_ld8(m, x19 + 0x741u) == 0u || m_ld8(m, p2e0 + 1u) != 0u)) {
            m_stf32(m, x19 + 0x6fcu, m_ldf32(m, x25 + 0x1f8u) * m_ldf32(m, x19 + 0x6fcu));
        }
        uint32_t p2f8 = m_ldp32(m, res240 + 0x2f8u);
        if (p2f8 != 0u && m_ld8(m, p2f8) != 0u &&
            (m_ld8(m, x19 + 0x744u) == 0u || m_ld8(m, p2f8 + 1u) != 0u)) {
            m_stf32(m, x19 + 0x720u, m_ldf32(m, x19 + 0x720u) * m_ldf32(m, x25 + 0xf0u));
            m_stf32(m, x19 + 0x724u, m_ldf32(m, x19 + 0x724u) * m_ldf32(m, x25 + 0xf4u));
            m_stf32(m, x19 + 0x728u, m_ldf32(m, x19 + 0x728u) * m_ldf32(m, x25 + 0xf8u));
        }
    } else {
        uint32_t p10 = m_ldp32(m, res240 + 0x10u);
        m_stf32(m, x19 + 0x6fcu, m_ldf32(m, p10 + 0x9a4u) * m_ldf32(m, x25 + 0x1f8u));
        p10 = m_ldp32(m, res240 + 0x10u);
        m_stf32(m, x19 + 0x720u, m_ldf32(m, p10 + 0x8b0u) * m_ldf32(m, x25 + 0xf0u));
        m_stf32(m, x19 + 0x724u, m_ldf32(m, p10 + 0x8b4u) * m_ldf32(m, x25 + 0xf4u));
        m_stf32(m, x19 + 0x728u, m_ldf32(m, p10 + 0x8b8u) * m_ldf32(m, x25 + 0xf8u));
    }

    // Update transform matrix via 0x028d7a50(*, x19)
    c->x[1] = (uint64_t)x19;
    guest_call(c, 0x028d7a50ull);

    if (s9 == 0.0f) {
        m_copy_u32s(m, x19 + 0x450u, x19 + 0x400u, 4u);
    }

    // NEON 3x3 matrix inverse + local delta position (0x028d8018..0x028d81c4)
    float cur_frame = m_ldf32(m, x19 + 0x44u);
    if (cur_frame != 0.0f) {
        Vec4f r0, r1, r2, pos, prev;
        m_ld_f4(m, x19 + 0x3d0u, r0);
        m_ld_f4(m, x19 + 0x3e0u, r1);
        m_ld_f4(m, x19 + 0x3f0u, r2);
        m_ld_f4(m, x19 + 0x400u, pos);
        m_ld_f4(m, x19 + 0x450u, prev);

        Vec4f r1_1203 = { r1[1], r1[2], r1[0], r1[3] };
        Vec4f r2_2013 = { r2[2], r2[0], r2[1], r2[3] };
        Vec4f r1_2013 = { r1[2], r1[0], r1[1], r1[3] };
        Vec4f r2_1203 = { r2[1], r2[2], r2[0], r2[3] };

        Vec4f t_a, t_b, t_c;
        v4_mul(t_a, r0, r1_1203);
        v4_mul(t_a, t_a, r2_2013);
        v4_mul(t_b, r0, r1_2013);
        v4_mul(t_b, t_b, r2_1203);
        v4_sub(t_c, t_a, t_b);

        float det = (t_c[0] + t_c[1]) + (t_c[2] + t_c[3]);
        float rc  = arm_frecpe_f32(det);
        rc = rc * arm_frecps_f32(rc, det);
        float inv_det = rc * arm_frecps_f32(rc, det);

        Vec4f c0_1203 = { r1[0], r2[0], r0[0], 0.0f };
        Vec4f c0_2013 = { r2[0], r0[0], r1[0], 0.0f };
        Vec4f c1_1203 = { r1[1], r2[1], r0[1], 0.0f };
        Vec4f c1_2013 = { r2[1], r0[1], r1[1], 0.0f };
        Vec4f c2_1203 = { r1[2], r2[2], r0[2], 0.0f };
        Vec4f c2_2013 = { r2[2], r0[2], r1[2], 0.0f };

        Vec4f ic0, ic1, ic2, v4;
        v4_mul(ic0, c1_1203, c2_2013);
        v4_mls(ic0, c2_1203, c1_2013);
        v4_mul_s(ic0, ic0, inv_det);

        v4_mul(ic1, c2_1203, c0_2013);
        v4_mls(ic1, c0_1203, c2_2013);
        v4_mul_s(ic1, ic1, inv_det);

        v4_mul(ic2, c1_2013, c0_1203);
        v4_mls(ic2, c1_1203, c0_2013);
        v4_mul_s(ic2, ic2, inv_det);

        v4_mul_s(v4, ic0, pos[0]);
        for (int k = 0; k < 4; k++) v4[k] = arm_fneg_f32(v4[k]);
        v4_mls_s(v4, ic1, pos[1]);
        v4_mls_s(v4, ic2, pos[2]);

        if (det == 0.0f) {
            for (int k = 0; k < 4; k++) {
                ic0[k] = 0.0f;
                ic1[k] = 0.0f;
                ic2[k] = 0.0f;
                v4[k]  = 0.0f;
            }
        }

        Vec4f p_cur, p_prv, diff;
        v4_mul_s(p_cur, ic0, pos[0]);
        v4_mla_s(p_cur, ic1, pos[1]);
        v4_mla_s(p_cur, ic2, pos[2]);
        v4_add(p_cur, p_cur, v4);

        v4_mul_s(p_prv, ic0, prev[0]);
        v4_mla_s(p_prv, ic1, prev[1]);
        v4_mla_s(p_prv, ic2, prev[2]);
        v4_add(p_prv, p_prv, v4);

        v4_sub(diff, p_cur, p_prv);
        m_st_f4(m, x19 + 0x460u, diff);
    }

    // Fade-in alpha *(x19 + 0x70)
    res240 = m_ldp32(m, x19 + 0x240u);
    {
        uint32_t p10 = m_ldp32(m, res240 + 0x10u);
        if (m_ld8(m, p10 + 0x799u) != 0u || m_ld8(m, p10 + 0x79au) != 0u) {
            float a = m_ldf32(m, x19 + 0x70u);
            if (a < 1.0f) { // b.pl skips when !(a < 1.0f)
                int32_t dur = (int32_t)m_ld32(m, x26 + 0x7acu);
                if (dur >= 1) {
                    a = a + (s8 / (float)dur);
                    m_stf32(m, x19 + 0x70u, a);
                    if (a > 1.0f) {
                        m_st32(m, x19 + 0x70u, 0x3f800000u);
                    }
                } else {
                    m_st32(m, x19 + 0x70u, 0x3f800000u);
                }
            }
        }
    }

    // Fade-out alpha *(x19 + 0x6c)
    if ((w20 & 1u) != 0u || m_ld8(m, x19 + 0x68cu) != 0u) {
        uint32_t p10 = m_ldp32(m, res240 + 0x10u);
        w23 &= (m_ld8(m, x26 + 0x798u) == 0u) ? 1u : 0u;
        if (m_ld8(m, p10 + 0x79bu) != 0u || m_ld8(m, p10 + 0x79cu) != 0u) {
            int32_t dur = (int32_t)m_ld32(m, x26 + 0x7a8u);
            if (dur <= 0) {
                m_st32(m, x19 + 0x6cu, 0u);
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
            float a = m_ldf32(m, x19 + 0x6cu) - (s8 / (float)dur);
            m_stf32(m, x19 + 0x6cu, a);
            if (a <= m_ldf32(m, 0x039d6484u)) { // fcmp s1, s2; b.ls
                m_st32(m, x19 + 0x6cu, 0u);
                c->x[0] = 0ull;
                c->sp   = saved_sp;
                return;
            }
        }
    }

    // Ring buffer expiry sweep *(x19 + 0x238)
    {
        int32_t  w8   = (int32_t)m_ld32(m, x19 + 0x238u);
        int32_t  w9   = (int32_t)m_ld32(m, x19 + 0x234u);
        uint32_t p_b0 = m_ldp32(m, x19 + 0xb0u);
        if (w8 != w9 || m_ld32(m, p_b0 + (uint32_t)(w8 << 5)) != 0u) {
            int32_t w11 = w8;
            for (;;) {
                uint32_t elem = p_b0 + (uint32_t)(w11 << 5);
                float t_birth = m_ldf32(m, elem + 8u);
                float t_life  = m_ldf32(m, elem + 12u);
                if (!((cur_frame - t_birth) >= t_life)) { // b.lt -> !(>=)
                    int32_t cap = (int32_t)m_ld32(m, x19 + 0x230u);
                    m_st32(m, x19 + 0x238u, (uint32_t)arm_smod32(w8, cap));
                    break;
                }
                int32_t cap = (int32_t)m_ld32(m, x19 + 0x230u);
                w11 = arm_smod32(w11 + 1, cap);
                w8  = w8 + 1;
                m_st32(m, x19 + 0x238u, (uint32_t)w8);
                if (w11 == w9) {
                    m_st32(m, x19 + 0x238u, (uint32_t)arm_smod32(w8, cap));
                    break;
                }
            }
        }
    }

    // One-shot burst emission (when *(x19+0) == 0 && *(x25+0x1e) != 0 && *(x25+0x26c) >= 1)
    if (m_ld8(m, x19) == 0u && m_ld8(m, x25 + 0x1eu) != 0u && (int32_t)m_ld32(m, x25 + 0x26cu) >= 1) {
        m_st32(m, x19 + 0x64u, m_ld32(m, x19 + 0x44u));
        int32_t s12_i = (int32_t)m_ld32(m, m_ldp32(m, x19 + 0xa0u) + 0x84cu);
        float   rate0 = (helper_028cff30(m, x19) != 0u)
                      ? m_ldf32(m, m_ldp32(m, x19 + 0xa0u) + 0x848u)
                      : m_ldf32(m, x19 + 0x6ccu);
        uint32_t rng_old = m_ld32(m, x19 + 0xacu);
        m_st32(m, x19 + 0xacu, rng_old * 0x41c64e6du + 0x3039u);

        if ((int32_t)m_ld32(m, x25 + 0x26cu) >= 1) {
            float rand_f = ((float)s12_i / m_ldf32(m, 0x039d6408u)) * rate0;
            float u_f    = (float)rng_old * m_ldf32(m, 0x039d63a0u);
            float jitter = rand_f * u_f;
            int32_t k = 0;
            do {
                float base_r = (helper_028cff30(m, x19) != 0u)
                             ? m_ldf32(m, m_ldp32(m, x19 + 0xa0u) + 0x848u)
                             : m_ldf32(m, x19 + 0x6ccu);
                uint32_t sub_p = m_ldp32(m, x25 + 0x260u) + (uint32_t)(k * 0x60);
                float val = ((base_r - jitter) * m_ldf32(m, x19 + 0x5cu)) * m_ldf32(m, sub_p + 0x58u);
                int32_t emit_n = arm_fcvtzs_f32(val);
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)(x19 + 1u);
                c->x[2] = (uint64_t)x19;
                c->x[3] = (uint64_t)(uint32_t)emit_n;
                c->x[4] = (uint64_t)sub_p;
                guest_call(c, 0x028db460ull);
                k++;
            } while (k < (int32_t)m_ld32(m, x25 + 0x26cu));
        }
    }

    // Continuous emission via 0x028d75e0
    if ((w23 & 1u) != 0u && m_ld8(m, x19 + 3u) != 0u) {
        uint8_t cur_b0 = m_ld8(m, x19);
        int can_emit = 0;
        if (cur_b0 != 0u) {
            // fcmp s10, s9; b.hi skips -> proceed if s10 <= s9 && *(a0+0x82c) != 0
            if ((s10 <= s9) && m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x82cu) != 0u) {
                can_emit = 1;
            }
        } else {
            if (s10 <= s9) {
                can_emit = 1;
            }
        }
        if (can_emit) {
            int do_call = 1;
            if (m_ld8(m, x26 + 0x838u) != 0u) {
                if (s11 <= s9) { // b.ls
                    if (m_ld8(m, x19 + 1u) != 0u) do_call = 0;
                }
            } else {
                if (s11 <= s9 && cur_b0 != 0u) { // b.hi calls; cbz w8 calls; else check *(x19+1)
                    if (m_ld8(m, x19 + 1u) != 0u) do_call = 0;
                }
            }
            if (do_call) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)(x19 + 0x50u);
                c->x[2] = (uint64_t)(x19 + 0x54u);
                c->x[3] = (uint64_t)(x19 + 0x58u);
                c->x[4] = (uint64_t)(x19 + 1u);
                c->x[5] = (uint64_t)x19;
                v_set32(&c->v[0], f32_to_u32(s8));
                guest_call(c, 0x028d75e0ull);
            }
        }
    }

    // Particle age advance loop when *(res240 + 0x88) >= 1
    if ((int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x88u) >= 1) {
        int32_t n_ptcl = (int32_t)m_ld32(m, x19 + 0x28u);
        if (n_ptcl >= 1) {
            uint32_t off_b0 = 0u;
            uint32_t off_b8 = 0x80u;
            int32_t  i      = 0;
            do {
                if (m_ld32(m, m_ldp32(m, x19 + 0xb0u) + off_b0) != 0u) {
                    uint32_t p_b8 = m_ldp32(m, x19 + 0xb8u);
                    m_stf32(m, p_b8 + off_b8, m_ldf32(m, p_b8 + off_b8) + s8);
                    n_ptcl = (int32_t)m_ld32(m, x19 + 0x28u);
                }
                i++;
                off_b0 += 0x20u;
                off_b8 += 0x158u;
            } while (i < n_ptcl);
        }
    }

    // Particle simulation via 0x028d8760 (Tier-5 HLE!) or count copy
    {
        uint8_t mode792 = m_ld8(m, x26 + 0x792u);
        if (mode792 == 0u || (mode792 == 2u && (w27 & 1u) != 0u)) {
            c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x98u);
            c->x[1] = (uint64_t)x19;
            guest_call(c, 0x028d8760ull);
        } else {
            m_st32(m, x19 + 0x2cu, m_ld32(m, x19 + 0x28u));
        }
    }

    // Post-calc callbacks 0x028cd990
    c->x[0] = (uint64_t)x19;
    guest_call(c, 0x028cd990ull);

    // Optional 0x028d92f0 update (direct Tier-11 pure-leaf HLE!)
    if ((int32_t)m_ld32(m, x19 + 0x28u) > 0 ||
        m_ld64(m, m_ldp32(m, x19 + 0x240u) + 0x348u) != 0ull) {
        c->x[1] = (uint64_t)x19;
        v_set32(&c->v[0], m_ld32(m, x19 + 0x48u));
        v_set32(&c->v[1], m_ld32(m, x19 + 0x4cu));
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_028d92f0(c);
#else
        guest_call(c, 0x028d92f0ull);
#endif
    }

    // 4 buffer slot updates (inlined 0x028d0810 == *(slot + 0x3c))
    static const uint32_t k_slot_offs[4] = { 0x880u, 0x8c8u, 0x910u, 0x958u };
    for (int s = 0; s < 4; s++) {
        uint32_t slot_va = x19 + k_slot_offs[s];
        if ((m_ld8(m, slot_va + 0x3cu) & 1u) != 0u) {
            c->x[0] = (uint64_t)slot_va;
            c->x[1] = (uint64_t)m_ld32(m, x19 + 0x9a0u);
            guest_call(c, 0x028d0930ull);
        }
    }

    // Advance frame counter & copy current pos -> prev pos
    m_copy_u32s(m, x19 + 0x450u, x19 + 0x400u, 4u);
    uint8_t fin_b0 = m_ld8(m, x19);
    m_stf32(m, x19 + 0x44u, m_ldf32(m, x19 + 0x44u) + s8);

    // Emitter alive / death check
    uint32_t ret_alive = 1u;
    if (fin_b0 != 0u && m_ld8(m, m_ldp32(m, x19 + 0xa0u) + 0x82cu) == 0u) {
        if (m_ld8(m, x19 + 5u) == 1u) {
            float life_f = (float)(int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x420u);
            float lim    = (s10 + m_ldf32(m, x19 + 0x64u)) + life_f;
            if (s9 > lim) ret_alive = 0u;
        }
    } else if (m_ld8(m, x26 + 0x838u) != 0u && m_ld8(m, x25 + 0x1eu) == 0u) {
        if (m_ld8(m, x26 + 0x8f0u) != 1u) {
            uint32_t r240 = m_ldp32(m, x19 + 0x240u);
            float    lim  = s11 + (float)(int32_t)m_ld32(m, r240 + 0x420u);
            uint32_t p10  = m_ldp32(m, r240 + 0x10u);
            if (m_ld8(m, p10 + 0x79bu) != 0u || m_ld8(m, p10 + 0x79cu) != 0u) {
                lim = lim + (float)m_ld32(m, x26 + 0x7a8u);
            }
            int32_t kind = (int32_t)m_ld32(m, r240 + 0x340u);
            if (kind == 2) {
                c->x[0] = (uint64_t)x19;
                guest_call(c, 0x028e9750ull);
                lim = lim + (float)(int32_t)c->x[0];
            } else if (kind == 3) {
                c->x[0] = (uint64_t)x19;
                guest_call(c, 0x028eccf0ull);
                lim = lim + (float)(int32_t)c->x[0];
            }
            // fcmp s9, s8; cset w0, le -> !(s9 > lim)
            ret_alive = (!(s9 > lim)) ? 1u : 0u;
        }
    } else {
        if ((w20 & 1u) != 0u || (m_ld8(m, x19 + 0x68cu) | fin_b0) != 0u) {
            float life_f = (float)(int32_t)m_ld32(m, m_ldp32(m, x19 + 0x240u) + 0x420u);
            float lim    = (s10 + m_ldf32(m, x19 + 0x64u)) + life_f;
            if (s9 > lim) {
                ret_alive = 0u;
            }
        }
        if (ret_alive != 0u && m_ld8(m, x25 + 0x1eu) != 0u && (int32_t)m_ld32(m, x25 + 0x270u) >= 0) {
            if ((helper_028cfd10(m, x19) & 1u) != 0u) {
                ret_alive = 0u;
            }
        }
    }

    c->x[0] = (uint64_t)ret_alive;
    c->sp   = saved_sp;
}

// ============================================================================
// 4. 0x020bf820: World tile rotated grid projection (80 insns -> PURE LEAF!)
// ============================================================================

void hle_game_020bf820(Cpu *c) {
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

    uint32_t sub = m_ldp32(m, x21 + 8u);
    if (sub == 0u) {
        c->x[0] = 0ull;
        return;
    }

    // Inlined 0x020bbf50(sub, w4)
    uint32_t slot_p = (w4 < 9u) ? (sub + 0x70u + (w4 << 3)) : (sub + 0x70u);
    uint32_t ent    = m_ldp32(m, slot_p);
    if (ent == 0u || m_ld8(m, ent + 0x48u) == 0u) {
        c->x[0] = 0ull;
        return;
    }

    // Inlined 0x0156c270(area, x22)
    uint32_t area = (w4 < 9u) ? (x21 + 0x40u + w4 * 0x70u) : (x21 + 0x40u);
    int32_t  tx   = (int32_t)m_ld32(m, x22 + 8u);
    int32_t  tz   = (int32_t)m_ld32(m, x22 + 12u);
    if ((int32_t)m_ld32(m, area + 0x10u) > tx ||
        tx > (int32_t)m_ld32(m, area + 0x20u) ||
        (int32_t)m_ld32(m, area + 0x14u) > tz ||
        tz > (int32_t)m_ld32(m, area + 0x24u)) {
        c->x[0] = 0ull;
        return;
    }

    // Rotate (tx - ox, tz - oz) by angle *(x21 + 0x10) * 2pi/2^32
    int32_t ox = (int32_t)m_ld32(m, area + 0x58u);
    int32_t oz = (int32_t)m_ld32(m, area + 0x5cu);
    float   dx = (float)(int32_t)((uint32_t)tx - (uint32_t)ox);
    float   dz = (float)(int32_t)((uint32_t)tz - (uint32_t)oz);

    float ang = (float)m_ld32(m, x21 + 0x10u) * m_ldf32(m, 0x039d63ccu);
    float sn  = hle_sinf_exact(ang);
    float cs  = hle_cosf_exact(ang);

    float rx = (cs * dx) - (sn * dz);
    float rz = (sn * dx) + (cs * dz);

    int32_t out_x = arm_fcvtzs_f32(rx + ((rx >= 0.0f) ? 0.5f : -0.5f));
    int32_t out_z = arm_fcvtzs_f32(rz + ((rz >= 0.0f) ? 0.5f : -0.5f));

    m_st32(m, x20, (uint32_t)out_x);
    m_st32(m, x19, (uint32_t)out_z);
    c->x[0] = 1ull;
}

// ============================================================================
// 5. 0x015685d0: Field grid AABB/region converter (63 insns + 11 inlined -> PURE LEAF!)
// ============================================================================

void hle_game_015685d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    if (x19 == 0u) return;

    int32_t ix = (int32_t)m_ld32(m, x20 + 8u);
    int32_t iz = (int32_t)m_ld32(m, x20 + 12u);

    float fx0 = ((float)ix * 10.0f) + 2.5f;
    float fz0 = ((float)iz * 10.0f) + 2.5f;
    int32_t ax = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fx0) / 5.0f) - ((fx0 < 0.0f) ? 1 : 0);
    int32_t az = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fz0) / 5.0f) - ((fz0 < 0.0f) ? 1 : 0);

    float fx1 = (((float)ix * 10.0f) + 10.0f) - 2.5f;
    float fz1 = (((float)iz * 10.0f) + 10.0f) - 2.5f;
    int32_t bx = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fx1) / 5.0f) - ((fx1 < 0.0f) ? 1 : 0);
    int32_t bz = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fz1) / 5.0f) - ((fz1 < 0.0f) ? 1 : 0);

    int32_t minx = (ax < bx) ? ax : bx;
    int32_t maxx = (ax < bx) ? bx : ax;
    int32_t minz = (az < bz) ? az : bz;
    int32_t maxz = (az < bz) ? bz : az;

    m_st32(m, x19 + 0x10u, (uint32_t)minx);
    m_st32(m, x19 + 0x14u, (uint32_t)minz);
    m_st32(m, x19 + 0x20u, (uint32_t)maxx);
    m_st32(m, x19 + 0x24u, (uint32_t)maxz);
}

// ============================================================================
// 6. 0x017610f0: Audio/resource pool free-list sweep & CS sync (79 insns)
// ============================================================================

void hle_game_017610f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    // Pass 1: lock, clear circular list (inlined 0x02967dd0), unlock, zero +0xa4
    int32_t n1 = (int32_t)m_ld32(m, x19 + 0x10u);
    if (n1 >= 1) {
        uint32_t idx = 0u;
        uint32_t off = 0u;
        do {
            uint32_t arr1 = m_ldp32(m, x19 + 0x18u);
            uint32_t ent  = (idx < (uint32_t)n1) ? (arr1 + off) : arr1;
            uint32_t cs   = ent + 0x38u;
            uint32_t lst  = ent + 0x20u;

            c->x[0] = (uint64_t)cs;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_sead_cs_lock(c);
#else
            guest_call(c, 0x029a25a0ull); // sead::CriticalSection::lock
#endif

            // Inlined 0x02967dd0(lst)
            uint32_t cur = m_ldp32(m, lst + 8u);
            while (cur != lst) {
                uint32_t nxt = m_ldp32(m, cur + 8u);
                m_st64(m, cur,      0ull);
                m_st64(m, cur + 8u, 0ull);
                cur = nxt;
            }
            m_st32(m, lst + 0x10u, 0u);
            m_st64(m, lst,         (uint64_t)lst);
            m_st64(m, lst + 8u,    (uint64_t)lst);

            c->x[0] = (uint64_t)cs;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_sead_cs_unlock(c);
#else
            guest_call(c, 0x029a25c0ull); // sead::CriticalSection::unlock
#endif

            uint32_t n1_u = m_ld32(m, x19 + 0x10u);
            uint32_t arr_r = m_ldp32(m, x19 + 0x18u);
            uint32_t ent2 = (idx < n1_u) ? (arr_r + off) : arr_r;
            m_st32(m, m_ldp32(m, ent2 + 0x18u) + 0xa4u, 0u);

            n1 = (int32_t)m_ld32(m, x19 + 0x10u);
            idx++;
            off += 0x78u;
        } while ((int32_t)idx < n1);
    }

    // Pass 2: outer lock on x19 + 0x68, reclaim unlinked nodes via inlined 0x02967c40
    uint32_t cs_outer = x19 + 0x68u;
    c->x[0] = (uint64_t)cs_outer;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_lock(c);
#else
    guest_call(c, 0x029a25a0ull); // sead::CriticalSection::lock
#endif

    int32_t n2 = (int32_t)m_ld32(m, x19 + 0x20u);
    if (n2 >= 1) {
        uint32_t list2 = x19 + 0x50u;
        uint32_t idx   = 0u;
        uint32_t off   = 0u;
        do {
            uint32_t arr2 = m_ldp32(m, x19 + 0x28u);
            uint32_t ent  = (idx < (uint32_t)n2) ? (arr2 + off) : arr2;
            if (m_ld64(m, ent + 0x10u) == 0ull && m_ld64(m, ent + 8u) == 0ull) {
                c->x[0] = (uint64_t)cs_outer;
#ifndef GAME_HOT_HLE_STANDALONE
                hle_sead_cs_lock(c);
#else
                guest_call(c, 0x029a25a0ull);
#endif

                int32_t  node_off = (int32_t)m_ld32(m, x19 + 0x64u);
                uint32_t node     = (uint32_t)((int32_t)ent + node_off);

                // Inlined 0x02967c40(list2, node)
                uint32_t old_prev = m_ldp32(m, list2);
                m_st64(m, list2,     (uint64_t)node);
                m_st64(m, node,      (uint64_t)old_prev);
                m_st64(m, node + 8u, (uint64_t)list2);
                if (old_prev != 0u) {
                    m_st64(m, old_prev + 8u, (uint64_t)node);
                }

                m_st32(m, x19 + 0x60u, m_ld32(m, x19 + 0x60u) + 1u);

                c->x[0] = (uint64_t)cs_outer;
#ifndef GAME_HOT_HLE_STANDALONE
                hle_sead_cs_unlock(c);
#else
                guest_call(c, 0x029a25c0ull);
#endif

                n2 = (int32_t)m_ld32(m, x19 + 0x20u);
            }
            idx++;
            off += 0x30u;
        } while ((int32_t)idx < n2);
    }

    c->x[0] = (uint64_t)cs_outer;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_unlock(c);
#else
    guest_call(c, 0x029a25c0ull); // tail sead::CriticalSection::unlock
#endif
}

// ============================================================================
// 7. 0x02b52cd0: VFX/Ptcl camera/view matrix & draw-state setup (171 insns, 52 FP/SIMD)
// ============================================================================

void hle_game_02b52cd0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];
    uint32_t x3  = (uint32_t)c->x[3];
    uint32_t w19 = (uint32_t)c->x[4];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x400ull);
    c->sp = (uint64_t)sp_va;

    // Initialize DrawViewParam struct on guest stack [sp .. sp + 0xd0)
    m_st64(m, sp_va + 0x7cu, 0x3f8000003dcccccduLL);
    m_st64(m, sp_va + 0x84u, 0x3f8000003f800000uLL);
    m_st32(m, sp_va + 0x8cu, 0x3f800000u);
    m_st64(m, sp_va + 0x90u, 0ull);
    m_st64(m, sp_va + 0x98u, 0ull);
    m_st32(m, sp_va + 0xa0u, 0xffffffffu);
    m_st64(m, sp_va + 0xa8u, 0ull);

    uint32_t x8_e  = m_ldp32(m, x2 + 0x3e0u);
    uint32_t idx9  = m_ld8(m, x2 + 8u);
    uint32_t arr11 = m_ldp32(m, x3 + 0x10u);
    uint32_t cnt10 = m_ld32(m, x3 + 8u);
    uint32_t ent9  = (cnt10 > idx9) ? (arr11 + idx9 * 0x2558u) : arr11;
    m_st64(m, x8_e + 8u,     (uint64_t)(ent9 + 0x860u));
    m_st64(m, sp_va + 0xc8u, (uint64_t)x8_e);
    m_st64(m, sp_va + 0xb0u, 0x0000001b00000000ull);
    m_st64(m, sp_va + 0xb8u, 0ull);
    m_st32(m, sp_va + 0xc0u, 0u);

    // Copy 3x4 view matrix ([cam+0..0x2f] -> sp+0..0x2f) & 4x4 proj ([cam+0xc0..0xff] -> sp+0x30..0x6f)
    uint32_t cam = m_ldp32(m, x2 + 0x18u);
    m_copy_u32s(m, sp_va + 0x00u, cam + 0x00u, 12u);
    m_copy_u32s(m, sp_va + 0x30u, cam + 0xc0u, 16u);

    // Compute camera world position: -R^T * t (0-ULP exact instruction order)
    float m00 = m_ldf32(m, cam + 0x00u), m01 = m_ldf32(m, cam + 0x04u);
    float m02 = m_ldf32(m, cam + 0x08u), m03 = m_ldf32(m, cam + 0x0cu);
    float m10 = m_ldf32(m, cam + 0x10u), m11 = m_ldf32(m, cam + 0x14u);
    float m12 = m_ldf32(m, cam + 0x18u), m13 = m_ldf32(m, cam + 0x1cu);
    float m20 = m_ldf32(m, cam + 0x20u), m21 = m_ldf32(m, cam + 0x24u);
    float m22 = m_ldf32(m, cam + 0x28u), m23 = m_ldf32(m, cam + 0x2cu);

    float cx = (arm_fnmul_f32(m00, m03) - (m10 * m13)) - (m20 * m23);
    float cy = (arm_fnmul_f32(m03, m01) - (m13 * m11)) - (m23 * m21);
    float cz = (arm_fnmul_f32(m03, m02) - (m13 * m12)) - (m23 * m22);

    m_stf32(m, sp_va + 0x70u, cx);
    m_stf32(m, sp_va + 0x74u, cy);
    m_stf32(m, sp_va + 0x78u, cz);
    m_st64(m,  sp_va + 0x98u, (uint64_t)(cam + 0x60u));

    uint32_t u7c = m_ld32(m, cam + 0x140u);
    uint32_t u80 = m_ld32(m, cam + 0x144u);
    uint32_t u84 = m_ld32(m, cam + 0x14cu);
    uint32_t u88 = m_ld32(m, cam + 0x148u);
    uint32_t u8c = m_ld32(m, cam + 0x154u);
    uint32_t u90 = m_ld32(m, cam + 0x15cu);
    uint32_t u94 = m_ld32(m, cam + 0x160u);
    m_st32(m, sp_va + 0x7cu, u7c);
    m_st32(m, sp_va + 0x80u, u80);
    m_st32(m, sp_va + 0x84u, u84);
    m_st32(m, sp_va + 0x88u, u88);
    m_st32(m, sp_va + 0x8cu, u8c);
    m_st32(m, sp_va + 0x90u, u90);
    m_st32(m, sp_va + 0x94u, u94);
    m_st64(m, sp_va + 0xa8u, (uint64_t)x21);

    // Optional callback *(x20 + 0x3a0)
    uint32_t s0_bits, s1_bits, s3_bits, cz_bits;
    uint64_t cb_fn = m_ld64(m, x20 + 0x3a0u);
    if (cb_fn != 0ull) {
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x18u);
        c->x[1] = (uint64_t)sp_va;
        guest_call(c, cb_fn);
        s0_bits = m_ld32(m, sp_va + 0x7cu);
        s1_bits = m_ld32(m, sp_va + 0x80u);
        s3_bits = m_ld32(m, sp_va + 0x88u);
        cz_bits = m_ld32(m, sp_va + 0x78u);
    } else {
        s0_bits = u7c;
        s1_bits = u80;
        s3_bits = u88;
        cz_bits = f32_to_u32(cz);
    }

    // Transpose 3x4 view -> sp+0x130, 4x4 proj -> sp+0xf0, cam pos -> sp+0xe0
    uint32_t x22 = m_ldp32(m, x20 + 0x18u);
    helper_transpose_3x4_to_4x4(m, sp_va + 0x130u, sp_va);
    helper_transpose_4x4(m, sp_va + 0xf0u, sp_va + 0x30u);

    m_st64(m, sp_va + 0xe0u, m_ld64(m, sp_va + 0x70u));
    m_st32(m, sp_va + 0xe8u, cz_bits);
    m_st32(m, sp_va + 0xecu, 0u);

    uint32_t s2_bits = m_ld32(m, 0x039d6178u);
    uint32_t s4_bits = m_ld32(m, m_ldp32(m, 0x0431b090u));

    c->x[0] = (uint64_t)(sp_va + 0x170u);
    c->x[1] = (uint64_t)(sp_va + 0x130u);
    c->x[2] = (uint64_t)(sp_va + 0xf0u);
    c->x[3] = (uint64_t)(sp_va + 0xe0u);
    v_set32(&c->v[0], s0_bits);
    v_set32(&c->v[1], s1_bits);
    v_set32(&c->v[2], s2_bits);
    v_set32(&c->v[3], s3_bits);
    v_set32(&c->v[4], s4_bits);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02b54cb0(c);
#else
    guest_call(c, 0x02b54cb0ull);
#endif

    uint32_t core = helper_get_tls_core(c, m_ldp32(m, 0x042d2198u));
    uint32_t cmd  = x21 + 8u;

    c->x[0] = (uint64_t)x22;
    c->x[1] = (uint64_t)core;
    c->x[2] = (uint64_t)cmd;
    c->x[3] = (uint64_t)(sp_va + 0x170u);
    guest_call(c, 0x028f04a0ull);

    c->x[0] = (uint64_t)x21;
    c->x[1] = 1ull;
    c->x[2] = 1ull;
    guest_call(c, 0x029c36d0ull);

    c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x18u);
    c->x[1] = 0xffffffffull;
    c->x[2] = (uint64_t)cmd;
    c->x[3] = (uint64_t)sp_va;
    c->x[4] = (uint64_t)w19;
    guest_call(c, 0x028f0cf0ull);

    c->sp = saved_sp;
}

// ============================================================================
// 8. 0x02af9640: Model/draw-list culling & atomic draw-queue builder (240 insns)
// ============================================================================

// Inlined 0x02ab8460 (29 insns)
static inline uint32_t helper_02ab8460(Cpu *c, uint32_t obj) {
    uint8_t *m  = c->mem;
    uint8_t b81 = m_ld8(m, obj + 0x281u);
    if ((b81 & 1u) != 0u || (m_ld8(m, obj + 0x280u) & 0x10u) != 0u) {
        m_st8(m, obj + 0x281u, (uint8_t)(b81 & 0xf9u));
        return 0u;
    }
    uint8_t b9 = (uint8_t)(b81 & 0xfdu);
    m_st8(m, obj + 0x281u, b9);
    if ((b81 & 4u) != 0u) {
        c->x[0] = (uint64_t)obj;
        guest_call(c, 0x02ab84e0ull);
        b9 = (uint8_t)(m_ld8(m, obj + 0x281u) & 0xfbu);
        m_st8(m, obj + 0x281u, b9);
    }
    m_st8(m, obj + 0x281u, (uint8_t)(b9 | 0x28u));
    return 1u;
}

void hle_game_02af9640(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    int32_t  w20 = (int32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];
    uint32_t w23 = (uint32_t)c->x[4];

    if (w1 == 0u) {
        uint32_t cnt = m_ld32(m, x19 + 0x108u);
        uint32_t arr = m_ldp32(m, x19 + 0x110u);
        uint32_t st  = (cnt < w21) ? cnt : w21;
        uint32_t en  = (cnt < w23) ? cnt : w23;
        if (st == en) return;

        uint32_t cur_p  = arr + (uint32_t)((int32_t)st << 3);
        uint32_t end_p  = arr + (uint32_t)((int32_t)en << 3);
        uint32_t cnt_va = x19 + 0x130u;
        int32_t  mod_i  = (int32_t)w21;

        do {
            int run_item = 1;
            if (w20 != -1) {
                int32_t rem = mod_i % 3;
                mod_i++;
                if (rem != w20) run_item = 0;
            }
            if (run_item) {
                uint32_t obj = m_ldp32(m, cur_p);
                if ((helper_02ab8460(c, obj) & 1u) != 0u) {
                    int32_t n_shapes = (int32_t)m_ld32(m, obj + 0x30u);
                    if (n_shapes >= 1) {
                        for (uint32_t si = 0u; si < (uint32_t)n_shapes; si++) {
                            uint32_t shape_arr = m_ldp32(m, obj + 0x38u);
                            uint32_t node      = m_ldp32(m, shape_arr + (si << 3));
                            if ((m_ld8(m, node + 0x1eu) & 8u) != 0u) continue;

                            uint32_t head = 0u, tail = 0u;
                            uint32_t cur  = node;
                            do {
                                if ((m_ld8(m, cur + 0x1eu) & 0x20u) != 0u) {
                                    if (tail == 0u) {
                                        head = cur;
                                    } else {
                                        m_st64(m, tail + 0x10u, (uint64_t)cur);
                                    }
                                    tail = cur;
                                }
                                cur = m_ldp32(m, cur + 8u);
                            } while (cur != 0u);

                            if (tail != 0u) {
                                m_st64(m, tail + 0x10u, 0ull);
                                int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, cnt_va, 1u);
                                uint32_t q_arr = m_ldp32(m, x19 + 0x138u);
                                m_st64(m, q_arr + (uint32_t)(slot << 3), (uint64_t)head);
                                m_st8(m, head + 0x1eu, (uint8_t)(m_ld8(m, head + 0x1eu) | 4u));
                            }
                        }
                    }
                }
            }
            cur_p += 8u;
        } while (cur_p != end_p);
    } else if (w1 == 1u) {
        uint32_t core = helper_get_tls_core(c, m_ldp32(m, 0x042d2198u));
        uint32_t cnt  = m_ld32(m, x19 + 0x130u);
        uint32_t arr  = m_ldp32(m, x19 + 0x138u);
        uint32_t st   = (cnt < w21) ? cnt : w21;
        uint32_t en   = (cnt < w23) ? cnt : w23;
        if (st == en) return;

        uint32_t cur_p = arr + (uint32_t)((int32_t)st << 3);
        uint32_t end_p = arr + (uint32_t)((int32_t)en << 3);
        int32_t  mod_i = (int32_t)w21;

        do {
            int run_item = 1;
            if (w20 != -1) {
                int32_t rem = mod_i % 3;
                mod_i++;
                if (rem != w20) run_item = 0;
            }
            if (run_item) {
                uint32_t head = m_ldp32(m, cur_p);
                uint32_t cur  = head;
                do {
                    m_st8(m, head + 0x1eu, (uint8_t)(m_ld8(m, head + 0x1eu) & 0xfbu));
                    c->x[0] = m_ld64(m, cur);
                    c->x[1] = (uint64_t)m_ld32(m, x19 + 0x140u);
                    c->x[2] = m_ld64(m, x19 + 0x128u);
                    c->x[3] = (uint64_t)m_ld16(m, x19 + 0x144u);
                    c->x[4] = m_ld64(m, x19 + 0x118u);
                    c->x[5] = (uint64_t)(cur + 0x20u);
                    c->x[6] = (uint64_t)core;
#ifndef GAME_HOT_HLE_STANDALONE
                    hle_game_02b31460(c);
#else
                    guest_call(c, 0x02b31460ull);
#endif
                    cur = m_ldp32(m, cur + 0x10u);
                } while (cur != 0u);
            }
            cur_p += 8u;
        } while (cur_p != end_p);
    }
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t7_table[] = {
    { 0x01493dc0u, hle_game_01493dc0, "game_01493dc0" }, // Field item/tile visibility & dirty-bitset manager
    { 0x02b52790u, hle_game_02b52790, "game_02b52790" }, // VFX/Ptcl pass draw submission & 4x4 matrix transpose
    { 0x028d7d70u, hle_game_028d7d70, "game_028d7d70" }, // Ptcl Emitter CalcEmitter (NEON 3x3 inverse + SIMD)
    { 0x020bf820u, hle_game_020bf820, "game_020bf820" }, // World tile rotated grid projection (pure leaf)
    { 0x015685d0u, hle_game_015685d0, "game_015685d0" }, // Field grid AABB/region converter (pure leaf)
    { 0x017610f0u, hle_game_017610f0, "game_017610f0" }, // Audio/resource pool free-list sweep & CS sync
    { 0x02b52cd0u, hle_game_02b52cd0, "game_02b52cd0" }, // VFX/Ptcl camera/view matrix & draw-state setup
    { 0x02af9640u, hle_game_02af9640, "game_02af9640" }, // Model/draw-list culling & atomic draw-queue builder
};

const GameHotHleEntry *game_hot_hle_t7_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t7_table) / sizeof(g_game_hot_hle_t7_table[0]));
    }
    return g_game_hot_hle_t7_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t7_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t7_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
