// Native C HLE implementations of Tier-6 ACNH v1.0.0 heavy-compute gameplay hotspots.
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
#include "game_hot_hle_t6.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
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

static inline int is_f32_nan_bits(uint32_t bits) {
    return (bits & 0x7fffffffu) > 0x7f800000u;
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
    int32_t  i   = arm_fcvtzs_f32(x);
    float    fi  = (float)i;
    uint32_t adj = ((x != fi) && (x < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)i - adj);
}

// Exact AArch64 FMAX (propagates NaN, +0.0 > -0.0)
static inline float arm_fmax_f32(float a, float b) {
    if (isnan(a)) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (isnan(b)) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a > b) return a;
    if (b > a) return b;
    return (f32_to_u32(a) == 0u) ? a : b;
}

// Exact AArch64 FMIN (propagates NaN, -0.0 < +0.0)
static inline float arm_fmin_f32(float a, float b) {
    if (isnan(a)) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (isnan(b)) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a < b) return a;
    if (b < a) return b;
    return (f32_to_u32(a) == 0x80000000u) ? a : b;
}

// Exact AArch64 FMINNM (returns non-NaN if one is NaN, -0.0 < +0.0)
static inline float arm_fminnm_f32(float a, float b) {
    int na = isnan(a);
    int nb = isnan(b);
    if (na && nb) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (na) return b;
    if (nb) return a;
    if (a < b) return a;
    if (b < a) return b;
    return (f32_to_u32(a) == 0x80000000u) ? a : b;
}

// Exact AArch64 FNMUL: -(a * b), matching ARM64 default NaN sign behavior
static inline float arm_fnmul_f32(float a, float b) {
    float p = a * b;
    if (isnan(p)) return p;
    return u32_to_f32(f32_to_u32(p) ^ 0x80000000u);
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
// Shared inline helpers for Field Grid / PBC ground-attribute queries
// ============================================================================

// Inlined 0x01880740 (13 insns)
static inline uint32_t helper_01880740(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d71a0u));
    if (g == 0u) return 0u;
    guest_call(c, 0x01fef6b0ull);
    return ((uint32_t)c->x[0] != 0u) ? 1u : 0u;
}

// Inlined 0x0152b280 (25 insns): world Vec3f (x, *, z) -> tile grid (gx, gz)
static inline void helper_0152b280_pos_to_grid(const uint8_t *m, uint32_t pos_va,
                                               int32_t *out_gx, int32_t *out_gz) {
    float fx = m_ldf32(m, pos_va + 0u);
    float fz = m_ldf32(m, pos_va + 8u);
    int32_t gx = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fx) / 5.0f) - ((fx < 0.0f) ? 1 : 0);
    int32_t gz = arm_fcvtzs_f32((float)arm_fcvtzs_f32(fz) / 5.0f) - ((fz < 0.0f) ? 1 : 0);
    *out_gx = gx;
    *out_gz = gz;
}

// Inlined 0x0156d800 + 0x01565070 + 0x0154f3b0 + 0x015680b0 + 0x0156b100 + 0x01568070 (pure leaf!)
static inline uint32_t helper_0156d800_is_special_tile(const uint8_t *m, int32_t gx, int32_t gz) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    // 0x01565070(mgr, 0) -> 0x0154f3b0(mgr + 0x28, 0) -> *(mgr + 0x28 + 0x198) = *(mgr + 0x1c0)
    uint32_t lay = m_ldp32(m, mgr + 0x1c0u);
    if (lay == 0u) return 0u;
    uint32_t tbl = m_ldp32(m, lay + 0xb0u);
    if (tbl == 0u) return 0u;

    // 0x015680b0: half-grid floor(gx * 0.5f), floor(gz * 0.5f)
    int32_t hx = arm_floor_f32_i32((float)gx * 0.5f);
    int32_t hz = arm_floor_f32_i32((float)gz * 0.5f);

    // 0x0156b100: lookup cell in tbl
    uint32_t ux = (uint32_t)(hx - (int32_t)m_ld32(m, tbl + 0x28u));
    uint32_t uz = (uint32_t)(hz - (int32_t)m_ld32(m, tbl + 0x2cu));
    uint32_t w  = m_ld32(m, tbl + 0x18u);
    uint32_t h  = m_ld32(m, tbl + 0x1cu);
    uint32_t cell;
    if (w > ux && h > uz) {
        int32_t  idx = (int32_t)(w * uz + ux);
        uint32_t cap = m_ld32(m, tbl + 0x30u);
        uint32_t arr = m_ldp32(m, tbl + 0x38u);
        cell = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x68LL)) : arr;
    } else {
        cell = 0x04460d30u;
    }
    return (m_ld8(m, cell + 0x1eu) != 0xffu) ? 1u : 0u;
}

// Inlined 0x0118b570 (28 insns): ground-attribute overlay lookup
static inline uint32_t helper_0118b570(Cpu *c, uint32_t pos_va) {
    if (helper_01880740(c) == 0u) return 7u;
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull && m_ld8(m, mgr + 0xf60u) == 0u) {
        c->x[0] = (uint64_t)(mgr + 0x28u);
        c->x[1] = (uint64_t)pos_va;
        guest_call(c, 0x01157ab0ull);
        return (uint32_t)c->x[0];
    }
    return 7u;
}

// Inlined 0x0118b5e0 (40 insns): ground-attribute lookup
static inline uint32_t helper_0118b5e0(Cpu *c, uint32_t pos_va) {
    const uint8_t *m = c->mem;
    int32_t gx, gz;
    helper_0152b280_pos_to_grid(m, pos_va, &gx, &gz);
    uint32_t w20 = (helper_0156d800_is_special_tile(m, gx, gz) != 0u) ? 0x34u : 7u;

    if (helper_01880740(c) != 0u) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
        uint32_t w8  = 7u;
        if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull && m_ld8(m, mgr + 0xf60u) == 0u) {
            c->x[0] = (uint64_t)(mgr + 0x28u);
            c->x[1] = (uint64_t)pos_va;
            guest_call(c, 0x011578a0ull);
            w8 = (uint32_t)c->x[0];
        }
        if (w8 != 7u) w20 = w8;
    }
    return w20;
}

// Inlined 0x01181cd0 (63 insns, pure leaf): read 4 corner bytes from PBC cell + overlay
static inline uint32_t helper_01181cd0(uint8_t *m, uint32_t pbc, uint32_t tile_va,
                                       uint32_t out0, uint32_t out1, uint32_t out2, uint32_t out3) {
    int32_t tx = (int32_t)m_ld32(m, tile_va + 8u);
    if (tx < 0) return 0u;
    int32_t ty = (int32_t)m_ld32(m, tile_va + 0xcu);
    if (ty < 0) return 0u;
    uint32_t w = m_ld32(m, pbc + 0x30u);
    if (w <= (uint32_t)tx) return 0u;
    uint32_t h = m_ld32(m, pbc + 0x34u);
    if (h <= (uint32_t)ty) return 0u;

    int32_t  idx    = (int32_t)(w * (uint32_t)ty + (uint32_t)tx);
    uint32_t ov_arr = m_ldp32(m, pbc + 0x58u);
    uint32_t ov_ptr = 0u;
    if (ov_arr != 0u && m_ld32(m, pbc + 0x50u) > (uint32_t)idx) {
        ov_ptr = ov_arr + (uint32_t)((int64_t)idx * 0x34LL);
    }
    uint32_t base_ptr = 0u;
    if (m_ld32(m, pbc + 0x40u) > (uint32_t)idx) {
        base_ptr = m_ldp32(m, pbc + 0x48u) + (uint32_t)((int64_t)idx * 0x34LL);
    }

    uint32_t b0, b1, b2, b3;
    if (ov_ptr != 0u) {
        uint8_t c0 = m_ld8(m, ov_ptr + 0x30u);
        uint8_t c1 = m_ld8(m, ov_ptr + 0x31u);
        uint8_t c2 = m_ld8(m, ov_ptr + 0x32u);
        uint8_t c3 = m_ld8(m, ov_ptr + 0x33u);
        b0 = (c0 == 7u) ? m_ld8(m, base_ptr + 0x30u) : c0;
        b1 = (c1 == 7u) ? m_ld8(m, base_ptr + 0x31u) : c1;
        b2 = (c2 == 7u) ? m_ld8(m, base_ptr + 0x32u) : c2;
        b3 = (c3 == 7u) ? m_ld8(m, base_ptr + 0x33u) : c3;
    } else {
        b0 = m_ld8(m, base_ptr + 0x30u);
        b1 = m_ld8(m, base_ptr + 0x31u);
        b2 = m_ld8(m, base_ptr + 0x32u);
        b3 = m_ld8(m, base_ptr + 0x33u);
    }

    m_st32(m, out0, b0);
    m_st32(m, out1, b1);
    m_st32(m, out2, b2);
    m_st32(m, out3, b3);
    return 1u;
}

// Inlined core of 0x01162ab0 (109 insns): 4-corner field .pbc ground-attribute sampler
static inline uint32_t helper_01162ab0(Cpu *c, uint32_t self, uint32_t tile_va,
                                       uint32_t out0, uint32_t out1, uint32_t out2, uint32_t out3) {
    uint8_t *m   = c->mem;
    uint32_t pbc = m_ldp32(m, self + 0x78u);
    uint32_t w20 = helper_01181cd0(m, pbc, tile_va, out0, out1, out2, out3);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp_va;

    // Inlined 0x0152b5a0(tile_va, sp + 0x20)
    float cx = ((float)(int32_t)m_ld32(m, tile_va + 8u) * 5.0f) + 2.5f;
    float cz = ((float)(int32_t)m_ld32(m, tile_va + 0xcu) * 5.0f) + 2.5f;
    uint32_t y_bits = m_ld32(m, sp_va + 0x24u);

    uint32_t pos_va = sp_va + 0x10u;
    float px = cx;
    float pz = cz + (-1.25f);
    m_stf32(m, pos_va + 0u, px);
    m_st32(m,  pos_va + 4u, y_bits);
    m_stf32(m, pos_va + 8u, pz);

    // Corner 0: (cx, cz - 1.25) -> out0
    uint32_t v = helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out0, v);
    v = helper_0118b5e0(c, pos_va);
    if (v != 7u) m_st32(m, out0, v);

    // Corner 1: (px - 1.25, pz + 1.25) -> out1
    pz = m_ldf32(m, pos_va + 8u) + 1.25f;
    px = m_ldf32(m, pos_va + 0u) + (-1.25f);
    m_stf32(m, pos_va + 8u, pz);
    m_stf32(m, pos_va + 0u, px);
    v = helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out1, v);
    v = helper_0118b5e0(c, pos_va);
    if (v != 7u) m_st32(m, out1, v);

    // Corner 2: (px + 1.25, pz + 1.25) -> out2
    pz = m_ldf32(m, pos_va + 8u) + 1.25f;
    px = m_ldf32(m, pos_va + 0u) + 1.25f;
    m_stf32(m, pos_va + 0u, px);
    m_stf32(m, pos_va + 8u, pz);
    v = helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out2, v);
    v = helper_0118b5e0(c, pos_va);
    if (v != 7u) m_st32(m, out2, v);

    // Corner 3: (px + 1.25, pz - 1.25) -> out3
    pz = m_ldf32(m, pos_va + 8u) + (-1.25f);
    px = m_ldf32(m, pos_va + 0u) + 1.25f;
    m_stf32(m, pos_va + 8u, pz);
    m_stf32(m, pos_va + 0u, px);
    v = helper_0118b570(c, pos_va);
    if (v != 7u) m_st32(m, out3, v);
    v = helper_0118b5e0(c, pos_va);
    if (v != 7u) m_st32(m, out3, v);

    c->sp = saved_sp;
    return w20 & 1u;
}

// ============================================================================
// 1. 0x01162ab0: Field .pbc 4-corner ground-attribute sampler
// ============================================================================

void hle_game_01162ab0(Cpu *c) {
    uint32_t ret = helper_01162ab0(
        c,
        (uint32_t)c->x[0], (uint32_t)c->x[1],
        (uint32_t)c->x[2], (uint32_t)c->x[3],
        (uint32_t)c->x[4], (uint32_t)c->x[5]);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 2. 0x0118b5e0: Ground-attribute lookup (standalone export)
// ============================================================================

void hle_game_0118b5e0(Cpu *c) {
    uint32_t ret = helper_0118b5e0(c, (uint32_t)c->x[0]);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 3. 0x0118b570: Ground-attribute overlay lookup (standalone export)
// ============================================================================

void hle_game_0118b570(Cpu *c) {
    uint32_t ret = helper_0118b570(c, (uint32_t)c->x[0]);
    c->x[0] = (uint64_t)ret;
}

// ============================================================================
// 4. 0x02f5fe70: Phive rigid-body / bone transform & AABB updater (822 insns)
// ============================================================================

// Inlined 0x02a3bbb0 (135 insns): 3x4 rotation matrix -> quaternion (x, y, z, w)
static inline void helper_02a3bbb0_mat34_to_quat(Cpu *c, const float mat[12], float q[4]) {
    float m00 = mat[0], m01 = mat[1], m02 = mat[2];
    float m10 = mat[4], m11 = mat[5], m12 = mat[6];
    float m20 = mat[8], m21 = mat[9], m22 = mat[10];

    float s4 = m00 + m11;
    float s2 = ((s4 + m22) + 1.0f) * 0.25f;
    float s1_sum = (m11 + m22) * 0.5f;
    float s0_sum = (m00 + m22) * 0.5f;
    float s5_sum = s4 * 0.5f;

    float s3 = s2 - s1_sum; // x^2
    float s1 = s2 - s0_sum; // y^2
    float s0 = s2 - s5_sum; // z^2

    if (s2 > s3 && s2 > s1 && s2 > s0) {
        float w = arm_sqrtf_fallback(c, s2);
        q[3] = w;
        float k = 0.25f / w;
        q[0] = k * (m21 - m12);
        q[1] = k * (m02 - m20);
        q[2] = k * (m10 - m01);
    } else if (s3 > s1 && s3 > s0 && !(s2 > s3)) {
        float x = arm_sqrtf_fallback(c, s3);
        q[0] = x;
        float k = 0.25f / x;
        q[3] = k * (m21 - m12);
        q[1] = k * (m01 + m10);
        q[2] = k * (m02 + m20);
    } else if (s1 > s0) {
        float y = arm_sqrtf_fallback(c, s1);
        q[1] = y;
        float k = 0.25f / y;
        q[3] = k * (m02 - m20);
        q[2] = k * (m12 + m21);
        q[0] = k * (m10 + m01);
    } else {
        float z = arm_sqrtf_fallback(c, s0);
        q[2] = z;
        float k = 0.25f / z;
        q[3] = k * (m10 - m01);
        q[0] = k * (m20 + m02);
        q[1] = k * (m21 + m12);
    }
}

// Inlined 0x02f833f0 (45 insns, pure leaf): quaternion -> 3x4 basis matrix (3x Vec4f)
static inline void helper_02f833f0_quat_to_mat34(uint8_t *m, uint32_t dst_va, const float q[4]) {
    float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    float tx = qx + qx, ty = qy + qy, tz = qz + qz;
    float xx = tx * qx, xy = ty * qx, xz = tz * qx;
    float yy = ty * qy, yz = tz * qy;
    float wx = tx * qw, wy = ty * qw, wz = tz * qw;
    float zz = qz * tz;

    uint32_t g_tbl = m_ldp32(m, 0x043275e0u);
    float    one   = m_ldf32(m, g_tbl + 0x60u);

    Vec4f r0 = { one - (yy + zz), xy + wz, xz - wy, 0.0f };
    Vec4f r1 = { xy - wz, one - (xx + zz), yz + wx, 0.0f };
    Vec4f r2 = { xz + wy, yz - wx, one - (xx + yy), 0.0f };
    m_st_f4(m, dst_va + 0x00u, r0);
    m_st_f4(m, dst_va + 0x10u, r1);
    m_st_f4(m, dst_va + 0x20u, r2);
}

void hle_game_02f5fe70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x26 = (uint32_t)c->x[0];
    uint32_t w24 = (uint32_t)c->x[1];
    int64_t  x28 = (int64_t)(int32_t)w24;
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t x22 = (uint32_t)c->x[3];

    uint32_t x27 = m_ldp32(m, x26 + 0x50u);
    if (x27 == 0u) return;
    uint32_t x8_a = m_ldp32(m, x27 + 0x28u);
    if (x8_a == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x260ull);
    uint32_t fp_va    = (uint32_t)(saved_sp - 0x10ull); // x29 = saved_sp - 0x10
    c->sp = (uint64_t)sp_va;

    // Look up bone descriptor and optionally invoke vtable[0x70]
    uint32_t arr1 = m_ldp32(m, x27 + 0x20u);
    uint32_t cnt1 = m_ld32(m, x27 + 0x18u);
    uint32_t x1_d = (cnt1 > w24) ? (arr1 + (uint32_t)((int64_t)(int32_t)w24 * 0x38LL)) : arr1;

    uint32_t arr2 = m_ldp32(m, x27 + 0x10u);
    uint32_t cnt2 = m_ld32(m, x27 + 8u);
    uint32_t x11_d = (cnt2 > w24) ? (arr2 + (uint32_t)(x28 << 4)) : arr2;

    int32_t  i9  = (int32_t)m_ld32(m, x1_d + 0x30u);
    int32_t  i10 = (int32_t)m_ld32(m, x1_d + 0x34u);
    uint32_t c9  = m_ld32(m, x11_d);
    uint32_t p9  = m_ldp32(m, x11_d + 8u);
    uint32_t e9  = (c9 > (uint32_t)i9) ? (p9 + (uint32_t)((int64_t)i9 << 4)) : p9;

    uint32_t c10 = m_ld32(m, e9);
    uint32_t p10 = m_ldp32(m, e9 + 8u);
    uint32_t e10 = (c10 > (uint32_t)i10) ? (p10 + (uint32_t)((int64_t)i10 * 0xa8LL)) : p10;

    int32_t bone_a = (int32_t)(int16_t)m_ld16(m, e10 + 0x70u);
    if (bone_a != -1) {
        int32_t bone_b = (int32_t)(int16_t)m_ld16(m, e10 + 0x72u);
        if (bone_b != -1) {
            uint32_t b_arr = m_ldp32(m, x8_a + 0x38u);
            uint32_t b_ent = m_ldp32(m, b_arr + (uint32_t)((int64_t)bone_a << 3));
            uint32_t obj   = m_ldp32(m, b_ent);
            uint32_t vtbl  = m_ldp32(m, obj);
            uint64_t fn    = m_ld64(m, vtbl + 0x70u);
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)x1_d;
            c->x[2] = (uint64_t)(uint32_t)bone_b;
            guest_call(c, fn);
        }
    }

    uint32_t arr18 = m_ldp32(m, x26 + 0x18u);
    uint32_t cnt10 = m_ld32(m, x26 + 0x10u);
    uint32_t ent25 = (cnt10 > w24) ? (arr18 + (uint32_t)(x28 * 0x48LL)) : arr18;
    uint32_t x25   = m_ldp32(m, ent25);
    if (x25 == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t flags48 = m_ld32(m, x26 + 0x48u);
    if (x22 != 0u) {
        if ((m_ld8(m, x22 + 0x4au) & 1u) != 0u) {
            flags48 |= 0x10000u;
        } else {
            flags48 &= 0xfffeffffu;
        }
        m_st32(m, x26 + 0x48u, flags48);
    }

    if ((flags48 & 0x10000u) == 0u) {
        int32_t n_bodies = (int32_t)m_ld32(m, x25 + 0x48u);
        for (int32_t bi = 0; bi < n_bodies; bi++) {
            uint32_t body = m_ldp32(m, m_ldp32(m, x25 + 0x40u) + (uint32_t)(bi << 3));
            if (m_ld8(m, m_ldp32(m, body + 0x18u) + 0x13du) != 0u) {
                c->x[0] = (uint64_t)body;
                c->x[1] = 0ull;
                guest_call(c, 0x030853a0ull);
            }
        }
    } else {
        float vx, vy, vz;
        if (x22 != 0u) {
            uint32_t u0 = m_ld32(m, x22 + 0xccu);
            uint32_t u1 = m_ld32(m, x22 + 0xd0u);
            uint32_t u2 = m_ld32(m, x22 + 0xd4u);
            uint32_t u3 = m_ld32(m, x22 + 0xd8u);
            uint32_t u4 = m_ld32(m, x22 + 0xdcu);
            uint32_t u5 = m_ld32(m, x22 + 0xe0u);
            m_st32(m, x26 + 0xccu, u0);
            m_st32(m, x26 + 0xd0u, u1);
            m_st32(m, x26 + 0xd4u, u2);
            m_st32(m, x26 + 0xd8u, u3);
            m_st32(m, x26 + 0xdcu, u4);
            m_st32(m, x26 + 0xe0u, u5);
            vx = u32_to_f32(u0);
            vy = u32_to_f32(u1);
            vz = u32_to_f32(u2);
        } else {
            vx = m_ldf32(m, x26 + 0xccu);
            vy = m_ldf32(m, x26 + 0xd0u);
            vz = m_ldf32(m, x26 + 0xd4u);
        }

        float len2 = ((vx * vx) + (vy * vy)) + (vz * vz);
        float len  = arm_sqrtf_fallback(c, len2);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            float n0 = inv * m_ldf32(m, x26 + 0xccu);
            float n1 = inv * m_ldf32(m, x26 + 0xd0u);
            float n2 = inv * m_ldf32(m, x26 + 0xd4u);
            m_stf32(m, x26 + 0xccu, n0);
            m_stf32(m, x26 + 0xd0u, n1);
            m_stf32(m, x26 + 0xd4u, n2);
        } else if (len == 0.0f) {
            uint32_t up_p = m_ldp32(m, 0x042e5f18u);
            m_st64(m, x26 + 0xccu, m_ld64(m, up_p));
            m_st32(m, x26 + 0xd4u, m_ld32(m, up_p + 8u));
        }

        float s0 = m_ldf32(m, x26 + 0xccu);
        float s1 = m_ldf32(m, x26 + 0xd0u);
        float s2 = m_ldf32(m, x26 + 0xd4u);
        float s3 = (s2 * s2) - (s1 * s0);
        float s4 = (s0 * s0) - (s1 * s2);
        float s5 = (s1 * s1) - (s2 * s0);
        float tx_p = m_ldf32(m, x26 + 0xd8u);
        float ty_p = m_ldf32(m, x26 + 0xdcu);
        float tz_p = m_ldf32(m, x26 + 0xe0u);

        float mat34[12] = {
            s1, s0, s3, tx_p,
            s2, s1, s4, ty_p,
            s0, s2, s5, tz_p,
        };
        uint32_t x19_e = m_ldp32(m, m_ldp32(m, x26 + 0xe8u) + 0x18u);
        Vec4f q;
        helper_02a3bbb0_mat34_to_quat(c, mat34, q);
        float qlen2 = (((q[3] * q[3]) + (q[0] * q[0])) + (q[1] * q[1])) + (q[2] * q[2]);
        float qlen  = arm_sqrtf_fallback(c, qlen2);
        if (qlen > 0.0f) {
            float inv = 1.0f / qlen;
            q[0] = inv * q[0];
            q[1] = inv * q[1];
            q[2] = inv * q[2];
            q[3] = inv * q[3];
        }
        helper_02f833f0_quat_to_mat34(m, x19_e + 0x10u, q);

        Vec4f pos4 = { tx_p, ty_p, tz_p, 0.0f };
        m_st_f4(m, x19_e + 0x40u, pos4);

        uint32_t x19_e2 = m_ldp32(m, m_ldp32(m, x26 + 0xe8u) + 0x18u);
        Vec4f cur_pos = {
            m_ldf32(m, x26 + 0xd8u),
            m_ldf32(m, x26 + 0xdcu),
            m_ldf32(m, x26 + 0xe0u),
            0.0f,
        };
        // Inlined 0x02a01070(1000.0f): m_ldf32(0x041a9980) * 1000.0f
        float rad = m_ldf32(m, 0x041a9980u) * m_ldf32(m, 0x039d5e84u);
        Vec4f vrad = { rad, rad, rad, rad };
        Vec4f bmin, bmax;
        v4_sub(bmin, cur_pos, vrad);
        v4_add(bmax, cur_pos, vrad);
        m_st_f4(m, x19_e2 + 0x50u, bmin);
        m_st_f4(m, x19_e2 + 0x60u, bmax);

        // Recompute aggregate AABB on *(x26 + 0xe8)
        uint32_t obj_e8 = m_ldp32(m, x26 + 0xe8u);
        uint32_t g_tbl  = m_ldp32(m, 0x043275e0u);
        Vec4f amin, amax;
        m_ld_f4(m, g_tbl + 0x240u, amin);
        for (int k = 0; k < 4; k++) amax[k] = -amin[k];
        m_st_f4(m, obj_e8 + 0x30u, amin);
        m_st_f4(m, obj_e8 + 0x40u, amax);

        int32_t n_boxes = (int32_t)m_ld32(m, obj_e8 + 0x20u);
        if (n_boxes != 0) {
            uint32_t box_p = m_ldp32(m, obj_e8 + 0x18u) + 0x60u;
            int64_t  rem   = (int64_t)n_boxes * 0x70LL;
            do {
                Vec4f cmin, cmax;
                m_ld_f4(m, box_p - 0x10u, cmin);
                for (int k = 0; k < 4; k++) amin[k] = arm_fmin_f32(amin[k], cmin[k]);
                m_st_f4(m, obj_e8 + 0x30u, amin);
                m_ld_f4(m, box_p, cmax);
                for (int k = 0; k < 4; k++) amax[k] = arm_fmax_f32(amax[k], cmax[k]);
                m_st_f4(m, obj_e8 + 0x40u, amax);
                box_p += 0x70u;
                rem   -= 0x70LL;
            } while (rem != 0LL);
        }
        float eps_p = u32_to_f32(0x3a83126fu);
        float eps_n = u32_to_f32(0xba83126fu);
        Vec4f vepsp = { eps_p, eps_p, eps_p, eps_p };
        Vec4f vepsn = { eps_n, eps_n, eps_n, eps_n };
        v4_add(amax, amax, vepsp);
        v4_add(amin, amin, vepsn);
        m_st_f4(m, obj_e8 + 0x30u, amin);
        m_st_f4(m, obj_e8 + 0x40u, amax);

        int32_t n_bodies = (int32_t)m_ld32(m, x25 + 0x48u);
        for (int32_t bi = 0; bi < n_bodies; bi++) {
            uint32_t body = m_ldp32(m, m_ldp32(m, x25 + 0x40u) + (uint32_t)(bi << 3));
            if (m_ld8(m, m_ldp32(m, body + 0x18u) + 0x13du) != 0u) {
                c->x[0] = (uint64_t)body;
                c->x[1] = 1ull;
                guest_call(c, 0x030853a0ull);
            }
        }

        if (x22 != 0u && (m_ld8(m, x22 + 0x4bu) & 4u) != 0u) {
            // Inlined 0x03082980(fp - 0xf8)
            uint32_t param_va = fp_va - 0xf8u;
            m_st32(m, param_va + 0x00u, 0x3d4ccccdu);
            m_st8(m,  param_va + 0x04u, 0u);
            m_st32(m, param_va + 0x08u, 0x41100000u);
            m_st16(m, param_va + 0x0cu, 0u);
            m_st64(m, param_va + 0x10u, 0x3e4ccccd00000000ull);

            float scale_g = m_ldf32(m, 0x041a9980u);
            m_stf32(m, param_va + 0x00u, scale_g * m_ldf32(m, 0x041fba68u));
            m_stf32(m, param_va + 0x14u, scale_g * m_ldf32(m, 0x041fba6cu));
            for (int32_t bi = 0; bi < n_bodies; bi++) {
                uint32_t body = m_ldp32(m, m_ldp32(m, x25 + 0x40u) + (uint32_t)(bi << 3));
                c->x[0] = (uint64_t)body;
                c->x[1] = (uint64_t)param_va;
                guest_call(c, 0x030844a0ull);
            }
        }
    }

    // Origin offset selection (0x2f6033c..0x2f60414)
    uint32_t ent_chk = (m_ld32(m, x26 + 0x10u) > w24)
                     ? (m_ldp32(m, x26 + 0x18u) + (uint32_t)(x28 * 0x48LL))
                     : m_ldp32(m, x26 + 0x18u);
    float org_x, org_y, org_z;
    uint32_t mat_va = fp_va - 0xe0u;
    if ((m_ld8(m, ent_chk + 0x1bu) & 0x10u) == 0u) {
        uint32_t z_p = m_ldp32(m, 0x042d06b0u);
        org_x = m_ldf32(m, z_p + 0u);
        org_y = m_ldf32(m, z_p + 4u);
        org_z = m_ldf32(m, z_p + 8u);
    } else {
        uint32_t src_owner = (x22 != 0u) ? x22 : x26;
        uint32_t p50 = m_ldp32(m, src_owner + 0x50u);
        uint32_t p28 = (p50 != 0u) ? m_ldp32(m, p50 + 0x28u) : 0u;
        if (p28 != 0u) {
            uint32_t obj  = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
            uint64_t fn   = m_ld64(m, m_ldp32(m, obj) + 0x70u);
            c->x[0] = (uint64_t)obj;
            c->x[1] = (uint64_t)mat_va;
            c->x[2] = 0ull;
            guest_call(c, fn);
            org_x = m_ldf32(m, fp_va - 0xd4u);
            org_y = m_ldf32(m, fp_va - 0xc4u);
            org_z = m_ldf32(m, fp_va - 0xb4u);
        } else {
            Vec4f id0, id1, id2;
            m_ld_f4(m, 0x039d5680u, id0);
            m_ld_f4(m, 0x039d59a0u, id1);
            m_ld_f4(m, 0x039d50f0u, id2);
            m_st_f4(m, mat_va + 0x00u, id0);
            m_st_f4(m, mat_va + 0x10u, id1);
            m_st_f4(m, mat_va + 0x20u, id2);
            org_x = 0.0f;
            org_y = 0.0f;
            org_z = 0.0f;
        }
    }

    int32_t n_groups = (int32_t)m_ld32(m, x25 + 0x38u);
    if (n_groups < 1) {
        c->sp = saved_sp;
        return;
    }

    Vec4f id0, id1, id2;
    m_ld_f4(m, 0x039d5680u, id0);
    m_ld_f4(m, 0x039d59a0u, id1);
    m_ld_f4(m, 0x039d50f0u, id2);

    for (int64_t x20 = 0; x20 < (int64_t)n_groups; x20++) {
        uint32_t x19_g = m_ldp32(m, m_ldp32(m, x25 + 0x30u) + (uint32_t)(x20 << 3));
        if (x19_g == 0u) {
            c->sp = saved_sp;
            return;
        }
        int32_t n_bones = (int32_t)m_ld32(m, x19_g + 0x20u);
        uint32_t off_a8 = 0u;
        uint32_t off_40 = 0u;
        for (int64_t bi = 0; bi < (int64_t)n_bones; bi++, off_a8 += 0xa8u, off_40 += 0x40u) {
            uint32_t p10_g = m_ldp32(m, x27 + 0x10u);
            uint32_t c8_g  = m_ld32(m, x27 + 8u);
            uint32_t e0    = (c8_g > w24) ? (p10_g + (uint32_t)(x28 << 4)) : p10_g;
            uint32_t c1_g  = m_ld32(m, e0);
            uint32_t p1_g  = m_ldp32(m, e0 + 8u);
            uint32_t e1    = ((uint64_t)x20 < (uint64_t)c1_g) ? (p1_g + (uint32_t)(x20 << 4)) : p1_g;
            uint32_t c2_g  = m_ld32(m, e1);
            uint32_t p2_g  = m_ldp32(m, e1 + 8u);
            uint32_t x23   = ((uint64_t)bi < (uint64_t)c2_g) ? (p2_g + off_a8) : p2_g;

            int32_t ba = (int32_t)(int16_t)m_ld16(m, x23 + 0x70u);
            int32_t bb = (ba != -1) ? (int32_t)(int16_t)m_ld16(m, x23 + 0x72u) : -1;

            uint32_t b_m00;
            if (ba != -1 && bb != -1) {
                uint32_t b_arr = m_ldp32(m, m_ldp32(m, x27 + 0x28u) + 0x38u);
                uint32_t obj   = m_ldp32(m, m_ldp32(m, b_arr + (uint32_t)((int64_t)ba << 3)));
                uint64_t fn    = m_ld64(m, m_ldp32(m, obj) + 0x70u);
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)mat_va;
                c->x[2] = (uint64_t)(uint32_t)bb;
                guest_call(c, fn);
                b_m00 = m_ld32(m, mat_va + 0x00u);
                if (is_f32_nan_bits(b_m00)) { c->sp = saved_sp; return; }
            } else {
                m_st_f4(m, mat_va + 0x00u, id0);
                m_st_f4(m, mat_va + 0x10u, id1);
                m_st_f4(m, mat_va + 0x20u, id2);
                b_m00 = 0x3f800000u;
            }

            uint32_t b_m01 = m_ld32(m, mat_va + 0x04u); if (is_f32_nan_bits(b_m01)) { c->sp = saved_sp; return; }
            uint32_t b_m02 = m_ld32(m, mat_va + 0x08u); if (is_f32_nan_bits(b_m02)) { c->sp = saved_sp; return; }
            uint32_t b_m03 = m_ld32(m, mat_va + 0x0cu); if (is_f32_nan_bits(b_m03)) { c->sp = saved_sp; return; }
            uint32_t b_m10 = m_ld32(m, mat_va + 0x10u); if (is_f32_nan_bits(b_m10)) { c->sp = saved_sp; return; }
            uint32_t b_m11 = m_ld32(m, mat_va + 0x14u); if (is_f32_nan_bits(b_m11)) { c->sp = saved_sp; return; }
            uint32_t b_m12 = m_ld32(m, mat_va + 0x18u); if (is_f32_nan_bits(b_m12)) { c->sp = saved_sp; return; }
            uint32_t b_m13 = m_ld32(m, mat_va + 0x1cu); if (is_f32_nan_bits(b_m13)) { c->sp = saved_sp; return; }
            uint32_t b_m20 = m_ld32(m, mat_va + 0x20u); if (is_f32_nan_bits(b_m20)) { c->sp = saved_sp; return; }
            uint32_t b_m21 = m_ld32(m, mat_va + 0x24u); if (is_f32_nan_bits(b_m21)) { c->sp = saved_sp; return; }
            uint32_t b_m22 = m_ld32(m, mat_va + 0x28u); if (is_f32_nan_bits(b_m22)) { c->sp = saved_sp; return; }
            uint32_t b_m23 = m_ld32(m, mat_va + 0x2cu); if (is_f32_nan_bits(b_m23)) { c->sp = saved_sp; return; }

            float s21 = u32_to_f32(b_m00), s23 = u32_to_f32(b_m10), s22 = u32_to_f32(b_m20);
            float l0 = arm_sqrtf_fallback(c, ((s21 * s21) + (s23 * s23)) + (s22 * s22));
            if (l0 > 0.0f) {
                float inv = 1.0f / l0;
                s21 = inv * s21;
                s23 = inv * s23;
                s22 = inv * s22;
            }
            m_stf32(m, x23 + 0x30u, l0);

            float s12 = u32_to_f32(b_m01), s13 = u32_to_f32(b_m11), s14 = u32_to_f32(b_m21);
            float l1 = arm_sqrtf_fallback(c, ((s12 * s12) + (s13 * s13)) + (s14 * s14));
            m_stf32(m, x23 + 0x34u, l1);

            float s11 = u32_to_f32(b_m02), s9 = u32_to_f32(b_m12), s15 = u32_to_f32(b_m22);
            float l2 = arm_sqrtf_fallback(c, ((s11 * s11) + (s9 * s9)) + (s15 * s15));
            m_stf32(m, x23 + 0x38u, l2);

            float s24 = (s23 * s14) - (s22 * s13);
            float s26 = (s22 * s12) - (s21 * s14);
            float s25 = (s21 * s13) - (s23 * s12);
            float lz = arm_sqrtf_fallback(c, (s25 * s25) + ((s24 * s24) + (s26 * s26)));
            if (lz > 0.0f) {
                float inv = 1.0f / lz;
                s24 = s24 * inv;
                s26 = s26 * inv;
                s25 = s25 * inv;
            }

            float s27 = (s26 * s22) - (s25 * s23);
            float s29 = (s25 * s21) - (s24 * s22);
            float s28 = (s24 * s23) - (s26 * s21);
            float ly = arm_sqrtf_fallback(c, (s28 * s28) + ((s27 * s27) + (s29 * s29)));
            if (ly > 0.0f) {
                float inv = 1.0f / ly;
                s27 = s27 * inv;
                s29 = inv * s29;
                s28 = inv * s28;
            }

            if (is_f32_nan_bits(f32_to_u32(s25)) || is_f32_nan_bits(f32_to_u32(s26)) ||
                is_f32_nan_bits(f32_to_u32(s24)) || is_f32_nan_bits(f32_to_u32(s21)) ||
                is_f32_nan_bits(f32_to_u32(s23)) || is_f32_nan_bits(f32_to_u32(s22)) ||
                is_f32_nan_bits(f32_to_u32(s27)) || is_f32_nan_bits(f32_to_u32(s29)) ||
                is_f32_nan_bits(f32_to_u32(s28))) {
                c->sp = saved_sp;
                return;
            }

            float tx = u32_to_f32(b_m03);
            float ty = u32_to_f32(b_m13);
            float tz = u32_to_f32(b_m23);
            if ((m_ld8(m, x26 + 0x4au) & 2u) != 0u) {
                float p00 = m_ldf32(m, x21 + 0x00u), p01 = m_ldf32(m, x21 + 0x04u);
                float p02 = m_ldf32(m, x21 + 0x08u), p03 = m_ldf32(m, x21 + 0x0cu);
                float p10 = m_ldf32(m, x21 + 0x10u), p11 = m_ldf32(m, x21 + 0x14u);
                float p12 = m_ldf32(m, x21 + 0x18u), p13 = m_ldf32(m, x21 + 0x1cu);
                float p20 = m_ldf32(m, x21 + 0x20u), p21 = m_ldf32(m, x21 + 0x24u);
                float p22 = m_ldf32(m, x21 + 0x28u), p23 = m_ldf32(m, x21 + 0x2cu);
                float ntx = p03 + (((p00 * tx) + (p01 * ty)) + (p02 * tz));
                float nty = p13 + (((p10 * tx) + (p11 * ty)) + (p12 * tz));
                float ntz = p23 + (((p20 * tx) + (p21 * ty)) + (p22 * tz));
                tx = ntx; ty = nty; tz = ntz;
            }

            uint32_t dst_m = m_ldp32(m, x19_g + 0x18u) + off_40;
            Vec4f o0 = { s21, s23, s22, 0.0f };
            Vec4f o1 = { s27, s29, s28, 0.0f };
            Vec4f o2 = { s24, s26, s25, 0.0f };
            Vec4f o3 = { tx - org_x, ty - org_y, tz - org_z, 1.0f };
            m_st_f4(m, dst_m + 0x00u, o0);
            m_st_f4(m, dst_m + 0x10u, o1);
            m_st_f4(m, dst_m + 0x20u, o2);
            m_st_f4(m, dst_m + 0x30u, o3);

            uint32_t ent_b = (m_ld32(m, x26 + 0x10u) > w24)
                           ? (m_ldp32(m, x26 + 0x18u) + (uint32_t)(x28 * 0x48LL))
                           : m_ldp32(m, x26 + 0x18u);
            if ((m_ld8(m, ent_b + 0x18u) & 0x10u) != 0u) {
                Vec4f r0_a, r1_a, r2_a, r0_b, r1_b, r2_b;
                m_ld_f4(m, x21 + 0x00u, r0_a);
                m_ld_f4(m, x21 + 0x10u, r1_a);
                m_ld_f4(m, x21 + 0x20u, r2_a);
                m_ld_f4(m, mat_va + 0x00u, r0_b);
                m_ld_f4(m, mat_va + 0x10u, r1_b);
                m_ld_f4(m, mat_va + 0x20u, r2_b);

                Vec4f res0, res1, res2;
                Vec4f t0 = { 0.0f, 0.0f, 0.0f, r0_a[3] };
                Vec4f t1 = { 0.0f, 0.0f, 0.0f, r1_a[3] };
                Vec4f t2 = { 0.0f, 0.0f, 0.0f, r2_a[3] };

                v4_mul_s(res0, r0_b, r0_a[0]);
                v4_mla_s(res0, r1_b, r0_a[1]);
                v4_mla_s(res0, r2_b, r0_a[2]);
                v4_add(res0, t0, res0);

                v4_mul_s(res1, r0_b, r1_a[0]);
                v4_mla_s(res1, r1_b, r1_a[1]);
                v4_mla_s(res1, r2_b, r1_a[2]);
                v4_add(res1, t1, res1);

                v4_mul_s(res2, r0_b, r2_a[0]);
                v4_mla_s(res2, r1_b, r2_a[1]);
                v4_mla_s(res2, r2_b, r2_a[2]);
                v4_add(res2, t2, res2);

                m_st_f4(m, mat_va + 0x00u, res0);
                m_st_f4(m, mat_va + 0x10u, res1);
                m_st_f4(m, mat_va + 0x20u, res2);

                uint32_t p50 = m_ldp32(m, x26 + 0x50u);
                if (p50 != 0u) {
                    uint32_t p28 = m_ldp32(m, p50 + 0x28u);
                    if (p28 != 0u) {
                        uint32_t obj = m_ldp32(m, m_ldp32(m, m_ldp32(m, p28 + 0x38u)));
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)mat_va;
                        c->x[2] = 0ull;
                        guest_call(c, 0x02b2c160ull);
                    }
                }
            }
        }
        c->x[0] = (uint64_t)x19_g;
        guest_call(c, 0x0311cc80ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// 5. 0x019f0c80: Insect/actor 2x2 tile-area walkability check (186 insns)
// ============================================================================

void hle_game_019f0c80(Cpu *c) {
    uint8_t *m  = c->mem;
    int32_t  tx = (int32_t)c->x[0];
    int32_t  ty = (int32_t)c->x[1];
    float    s8 = v_getf32(&c->v[0], 0);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x120ull);
    uint32_t fp_va    = sp_va + 0x110u; // x29 = sp + 0x110
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl_coord = m_ld64(m, 0x042e4368u) + 0x10ull;

    // sp+0x08: GridCoord(tx, ty)
    m_st64(m, sp_va + 0x08u, vtbl_coord);
    m_st32(m, sp_va + 0x10u, (uint32_t)tx);
    m_st32(m, sp_va + 0x14u, (uint32_t)ty);

    c->x[0] = (uint64_t)(sp_va + 0x08u);
    guest_call(c, 0x019f0730ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    // Align (tx, ty) down to even (for positive odd: x-1; matches ARM64 cmp/cinc/and/sub/cmp#1)
    int32_t rx = (int32_t)m_ld32(m, sp_va + 0x10u);
    int32_t ry = (int32_t)m_ld32(m, sp_va + 0x14u);
    int32_t ax = rx - (((rx < 0) ? (rx + 1) : rx) & ~1);
    int32_t ay = ry - (((ry < 0) ? (ry + 1) : ry) & ~1);
    int32_t bx = (ax == 1) ? (rx - 1) : rx;
    int32_t by = (ay == 1) ? (ry - 1) : ry;

    // 2x2 rect: [bx .. bx+1] x [by .. by+1]
    int32_t min_x = bx, max_x = bx + 1;
    int32_t min_y = by, max_y = by + 1;

    uint32_t g_item_default = m_ldp32(m, 0x042d25e0u);
    uint64_t vtbl_flag      = m_ld64(m, 0x042d6df0u) + 0x10ull;
    uint32_t g_field_mgr_p  = m_ldp32(m, 0x042d0de8u);
    uint32_t g_attr_mgr_p   = m_ldp32(m, 0x042d3d88u);

    // Current tile coord struct at sp + 0x48 (iterator + 0x10 = sp + 0x38 + 0x10)
    uint32_t cur_coord_va = sp_va + 0x48u;
    uint32_t tmp80_va     = sp_va + 0x80u;
    uint32_t item_va      = fp_va - 0x70u; // sp + 0xa0
    m_st64(m, cur_coord_va, vtbl_coord);

    uint32_t result = 1u;
    int32_t  cx = min_x;
    int32_t  cy = min_y;
    for (;;) {
        if (cx == min_x && cy == max_y + 1) break;

        m_st32(m, cur_coord_va + 8u,  (uint32_t)cx);
        m_st32(m, cur_coord_va + 12u, (uint32_t)cy);

        // 0x0118b2f0(cur_coord, tmp80) with mask 0x0000040010000000
        m_st64(m, tmp80_va, 0x0000040010000000ull);
        uint32_t fmgr = m_ldp32(m, g_field_mgr_p);
        uint32_t hit_mask = 0u;
        if (fmgr != 0u && m_ld64(m, fmgr + 0xa0u) != 0ull) {
            c->x[0] = (uint64_t)(fmgr + 0x28u);
            c->x[1] = (uint64_t)cur_coord_va;
            c->x[2] = (uint64_t)tmp80_va;
            guest_call(c, 0x01163250ull);
            hit_mask = (uint32_t)c->x[0];
        }
        if ((hit_mask & 1u) != 0u) { result = 0u; break; }

        // Copy default item (8 bytes) -> item_va
        m_st16(m, item_va + 0u, m_ld16(m, g_item_default + 0u));
        m_st8(m,  item_va + 2u, m_ld8(m,  g_item_default + 2u));
        m_st8(m,  item_va + 3u, m_ld8(m,  g_item_default + 3u));
        m_st32(m, item_va + 4u, m_ld32(m, g_item_default + 4u));

        c->x[0] = (uint64_t)tmp80_va;
        guest_call(c, 0x01a13760ull);

        c->x[0] = (uint64_t)tmp80_va;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)cur_coord_va;
        c->x[3] = 0ull;
        guest_call(c, 0x01a14d00ull);
        uint32_t got_item = (uint32_t)c->x[0];

        m_st16(m, item_va + 0u, m_ld16(m, got_item + 0u));
        m_st8(m,  item_va + 2u, m_ld8(m,  got_item + 2u));
        m_st8(m,  item_va + 3u, m_ld8(m,  got_item + 3u));
        m_st32(m, item_va + 4u, m_ld32(m, got_item + 4u));

        c->x[0] = (uint64_t)item_va;
        guest_call(c, 0x01f59aa0ull);
        if ((uint32_t)c->x[0] != 0u) { result = 0u; break; }

        // 0x011879a0(cur_coord) -> height s0
        fmgr = m_ldp32(m, g_field_mgr_p);
        float h_tile = 0.0f;
        if (fmgr != 0u && m_ld64(m, fmgr + 0xa0u) != 0ull) {
            c->x[0] = (uint64_t)(fmgr + 0x28u);
            c->x[1] = (uint64_t)cur_coord_va;
            guest_call(c, 0x01157860ull);
            h_tile = v_getf32(&c->v[0], 0);
        }
        // fadd s1, s0, 9.0f; fcmp s1, s8; b.mi fail
        // fadd s0, s0, -15.0f; fcmp s0, s8; b.gt fail
        if ((h_tile + 9.0f) < s8) { result = 0u; break; }
        if ((h_tile + (-15.0f)) > s8) { result = 0u; break; }

        // 0x0118b740(cur_coord, tmp80)
        m_st64(m, tmp80_va, vtbl_flag);
        m_st8(m, tmp80_va + 8u, 0u);
        fmgr = m_ldp32(m, g_field_mgr_p);
        if (fmgr != 0u && m_ld64(m, fmgr + 0xa0u) != 0ull) {
            c->x[0] = (uint64_t)(fmgr + 0x28u);
            c->x[1] = (uint64_t)cur_coord_va;
            c->x[2] = (uint64_t)tmp80_va;
            guest_call(c, 0x01164b00ull);
        }

        if ((m_ld8(m, tmp80_va + 8u) & 0x60u) != 0u) {
            uint32_t o0 = fp_va - 0x70u;
            uint32_t o1 = fp_va - 0x58u;
            uint32_t o2 = fp_va - 0x60u;
            uint32_t o3 = fp_va - 0x68u;
            m_st32(m, o0, 0u);
            m_st32(m, o1, 0u);
            m_st32(m, o2, 0u);
            m_st32(m, o3, 0u);

            uint32_t fmgr2 = m_ldp32(m, g_field_mgr_p);
            (void)helper_01162ab0(c, fmgr2 + 0x28u, cur_coord_va, o0, o1, o2, o3);

            // 4x inlined 0x01186960(o_k) -> 0x0118ef20(*(0x042d3d88), *o_k)
            uint32_t outs[4] = { o0, o1, o2, o3 };
            int ok_corner = 0;
            for (int k = 0; k < 4; k++) {
                c->x[0] = (uint64_t)m_ldp32(m, g_attr_mgr_p);
                c->x[1] = (uint64_t)m_ld32(m, outs[k]);
                guest_call(c, 0x0118ef20ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    ok_corner = 1;
                    break;
                }
            }
            if (!ok_corner) { result = 0u; break; }
        }

        // Advance iterator (0x0152c970)
        if (cx < max_x) {
            cx++;
        } else {
            cx = min_x;
            cy++;
        }
    }

    c->sp   = saved_sp;
    c->x[0] = (uint64_t)result;
}

// ============================================================================
// 6. 0x01173690: Field .pbc grid-area tile & neighbor updater (631 insns)
// ============================================================================

static inline void helper_copy12(uint8_t *m, uint32_t dst, uint32_t src) {
    m_st64(m, dst + 0u, m_ld64(m, src + 0u));
    m_st32(m, dst + 8u, m_ld32(m, src + 8u));
}

void hle_game_01173690(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x1a0ull);
    c->sp = (uint64_t)sp_va;

    int32_t ax, az, bx, bz;
    helper_0152b280_pos_to_grid(m, x19 + 0x4ca4u, &ax, &az);
    helper_0152b280_pos_to_grid(m, x19 + 0x4cb0u, &bx, &bz);

    int32_t min_x = (ax < bx) ? ax : bx;
    int32_t max_x = (ax < bx) ? bx : ax;
    int32_t min_z = (az < bz) ? az : bz;
    int32_t max_z = (az < bz) ? bz : az;

    uint32_t def_h_bits = m_ld32(m, m_ldp32(m, 0x042d7198u));
    uint64_t vtbl_coord = m_ld64(m, 0x042e4368u) + 0x10ull;

    uint32_t cur_va   = sp_va + 0xa0u; // GridCoord for current cell
    uint32_t nbr_va   = sp_va + 0x58u; // GridCoord for neighbor / 52-byte merged cell copy
    uint32_t tmp90_va = sp_va + 0x90u; // temp u32 / 3x float default height
    uint32_t flag_va  = x19 + 0x4cc0u;

    int32_t cx = min_x;
    int32_t cz = min_z;
    for (;;) {
        if (cx == min_x && cz == max_z + 1) break;

        m_st64(m, cur_va, vtbl_coord);
        m_st32(m, cur_va + 8u,  (uint32_t)cx);
        m_st32(m, cur_va + 12u, (uint32_t)cz);

        int32_t w25 = cx;
        int32_t w26 = cz;
        if (w25 >= 0 && w26 >= 0) {
            uint32_t gw = m_ld32(m, x20 + 0x30u);
            uint32_t gh = m_ld32(m, x20 + 0x34u);
            if (gw > (uint32_t)w25 && gh > (uint32_t)w26) {
                int32_t  idx      = (int32_t)(gw * (uint32_t)w26 + (uint32_t)w25);
                uint32_t ov_arr   = m_ldp32(m, x20 + 0x58u);
                uint32_t ov_cnt   = m_ld32(m, x20 + 0x50u);
                uint32_t base_cnt = m_ld32(m, x20 + 0x40u);
                uint32_t base_arr = m_ldp32(m, x20 + 0x48u);
                uint32_t ov_cell  = (ov_arr != 0u && ov_cnt > (uint32_t)idx)
                                  ? (ov_arr + (uint32_t)((int64_t)idx * 0x34LL)) : 0u;
                uint32_t bs_cell  = (base_cnt > (uint32_t)idx)
                                  ? (base_arr + (uint32_t)((int64_t)idx * 0x34LL)) : 0u;
                uint32_t bs_direct = base_arr + (uint32_t)((int64_t)idx * 0x34LL);

                uint32_t p_q0, a_q0, p_q1, a_q1, p_q2, a_q2, p_q3, a_q3;
                if (ov_cell != 0u && m_ld8(m, ov_cell + 0x30u) != 7u) {
                    p_q0 = ov_cell + 0x00u; a_q0 = m_ld8(m, ov_cell + 0x30u);
                } else {
                    p_q0 = bs_cell + 0x00u; a_q0 = m_ld8(m, bs_cell + 0x30u);
                }
                if (ov_cell != 0u && m_ld8(m, ov_cell + 0x31u) != 7u) {
                    p_q1 = ov_cell + 0x0cu; a_q1 = m_ld8(m, ov_cell + 0x31u);
                } else {
                    p_q1 = bs_cell + 0x0cu; a_q1 = m_ld8(m, bs_cell + 0x31u);
                }
                if (ov_cell != 0u && m_ld8(m, ov_cell + 0x32u) != 7u) {
                    p_q2 = ov_cell + 0x18u; a_q2 = m_ld8(m, ov_cell + 0x32u);
                } else {
                    p_q2 = bs_cell + 0x18u; a_q2 = m_ld8(m, bs_cell + 0x32u);
                }
                if (ov_cell != 0u && m_ld8(m, ov_cell + 0x33u) != 7u) {
                    p_q3 = ov_cell + 0x24u; a_q3 = m_ld8(m, ov_cell + 0x33u);
                } else {
                    p_q3 = bs_direct + 0x24u; a_q3 = m_ld8(m, bs_direct + 0x33u);
                }

                // --- Neighbor 0: (w25, w26 - 1), quad 0 vs neighbor quad 2 (+0x18, +0x32) ---
                {
                    int32_t nx = w25, nz = w26 - 1;
                    m_st64(m, nbr_va, vtbl_coord);
                    m_st32(m, nbr_va + 8u,  (uint32_t)nx);
                    m_st32(m, nbr_va + 12u, (uint32_t)nz);
                    uint32_t ngw = m_ld32(m, x20 + 0x30u);
                    uint32_t ngh = m_ld32(m, x20 + 0x34u);
                    if (nx >= 0 && nz >= 0 && ngw > (uint32_t)nx && ngh > (uint32_t)nz) {
                        int32_t  nidx = (int32_t)(ngw * (uint32_t)nz + (uint32_t)nx);
                        uint32_t nov  = m_ldp32(m, x20 + 0x58u);
                        uint32_t nptr, nattr;
                        if (nov != 0u && m_ld32(m, x20 + 0x50u) > (uint32_t)nidx &&
                            m_ld8(m, nov + (uint32_t)((int64_t)nidx * 0x34LL) + 0x32u) != 7u) {
                            uint32_t c0 = nov + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x32u);
                            nptr  = c0 + 0x18u;
                        } else {
                            uint32_t c0 = m_ldp32(m, x20 + 0x48u) + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x32u);
                            nptr  = c0 + 0x18u;
                        }
                        c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)a_q0; c->x[2] = (uint64_t)nattr;
                        c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)nbr_va; c->x[5] = (uint64_t)m_ld8(m, flag_va);
                        guest_call(c, 0x01174070ull);
                        uint32_t r5 = (uint32_t)c->x[0];
                        m_st32(m, tmp90_va, a_q0);
                        c->x[0] = (uint64_t)tmp90_va;
                        guest_call(c, 0x01186ba0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q0;
                            c->x[3] = (uint64_t)nptr; c->x[4] = (uint64_t)cur_va; c->x[5] = (uint64_t)r5; c->x[6] = (uint64_t)nattr;
                            guest_call(c, 0x011743b0ull);
                        }
                    } else {
                        guest_call(c, 0x0118ba40ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st32(m, tmp90_va + 0u, def_h_bits);
                            m_st32(m, tmp90_va + 4u, def_h_bits);
                            m_st32(m, tmp90_va + 8u, def_h_bits);
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q0;
                            c->x[3] = (uint64_t)tmp90_va; c->x[4] = (uint64_t)cur_va; c->x[5] = 0ull; c->x[6] = 7ull;
                            guest_call(c, 0x011743b0ull);
                        }
                    }
                }

                // --- Neighbor 1: (w25 - 1, w26), quad 1 vs neighbor quad 3 (+0x24, +0x33) ---
                {
                    int32_t nx = w25 - 1, nz = w26;
                    m_st64(m, nbr_va, vtbl_coord);
                    m_st32(m, nbr_va + 8u,  (uint32_t)nx);
                    m_st32(m, nbr_va + 12u, (uint32_t)nz);
                    uint32_t ngw = m_ld32(m, x20 + 0x30u);
                    uint32_t ngh = m_ld32(m, x20 + 0x34u);
                    if (nx >= 0 && nz >= 0 && ngw > (uint32_t)nx && ngh > (uint32_t)nz) {
                        int32_t  nidx = (int32_t)(ngw * (uint32_t)nz + (uint32_t)nx);
                        uint32_t nov  = m_ldp32(m, x20 + 0x58u);
                        uint32_t nptr, nattr;
                        if (nov != 0u && m_ld32(m, x20 + 0x50u) > (uint32_t)nidx &&
                            m_ld8(m, nov + (uint32_t)((int64_t)nidx * 0x34LL) + 0x33u) != 7u) {
                            uint32_t c0 = nov + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x33u);
                            nptr  = c0 + 0x24u;
                        } else {
                            uint32_t c0 = m_ldp32(m, x20 + 0x48u) + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x33u);
                            nptr  = c0 + 0x24u;
                        }
                        c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)a_q1; c->x[2] = (uint64_t)nattr;
                        c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)nbr_va; c->x[5] = (uint64_t)m_ld8(m, flag_va);
                        guest_call(c, 0x01174680ull);
                        uint32_t r5 = (uint32_t)c->x[0];
                        m_st32(m, tmp90_va, a_q1);
                        c->x[0] = (uint64_t)tmp90_va;
                        guest_call(c, 0x01186ba0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q1;
                            c->x[3] = (uint64_t)nptr; c->x[4] = (uint64_t)cur_va; c->x[5] = (uint64_t)r5; c->x[6] = (uint64_t)nattr;
                            guest_call(c, 0x011749c0ull);
                        }
                    } else {
                        guest_call(c, 0x0118ba40ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st32(m, tmp90_va + 0u, def_h_bits);
                            m_st32(m, tmp90_va + 4u, def_h_bits);
                            m_st32(m, tmp90_va + 8u, def_h_bits);
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q1;
                            c->x[3] = (uint64_t)tmp90_va; c->x[4] = (uint64_t)cur_va; c->x[5] = 0ull; c->x[6] = 7ull;
                            guest_call(c, 0x011749c0ull);
                        }
                    }
                }

                // --- Neighbor 2: (w25, w26 + 1), quad 2 vs neighbor quad 0 (+0x00, +0x30) ---
                {
                    int32_t nx = w25, nz = w26 + 1;
                    m_st64(m, nbr_va, vtbl_coord);
                    m_st32(m, nbr_va + 8u,  (uint32_t)nx);
                    m_st32(m, nbr_va + 12u, (uint32_t)nz);
                    uint32_t ngw = m_ld32(m, x20 + 0x30u);
                    uint32_t ngh = m_ld32(m, x20 + 0x34u);
                    if (nx >= 0 && nz >= 0 && ngw > (uint32_t)nx && ngh > (uint32_t)nz) {
                        int32_t  nidx = (int32_t)(ngw * (uint32_t)nz + (uint32_t)nx);
                        uint32_t nov  = m_ldp32(m, x20 + 0x58u);
                        uint32_t nptr, nattr;
                        if (nov != 0u && m_ld32(m, x20 + 0x50u) > (uint32_t)nidx &&
                            m_ld8(m, nov + (uint32_t)((int64_t)nidx * 0x34LL) + 0x30u) != 7u) {
                            uint32_t c0 = nov + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x30u);
                            nptr  = c0;
                        } else {
                            uint32_t c0 = m_ldp32(m, x20 + 0x48u) + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x30u);
                            nptr  = c0;
                        }
                        c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)a_q2; c->x[2] = (uint64_t)nattr;
                        c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)nbr_va; c->x[5] = (uint64_t)m_ld8(m, flag_va);
                        guest_call(c, 0x01174c90ull);
                        uint32_t r5 = (uint32_t)c->x[0];
                        m_st32(m, tmp90_va, a_q2);
                        c->x[0] = (uint64_t)tmp90_va;
                        guest_call(c, 0x01186ba0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q2;
                            c->x[3] = (uint64_t)nptr; c->x[4] = (uint64_t)cur_va; c->x[5] = (uint64_t)r5; c->x[6] = (uint64_t)nattr;
                            guest_call(c, 0x01174fd0ull);
                        }
                    } else {
                        guest_call(c, 0x0118ba40ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st32(m, tmp90_va + 0u, def_h_bits);
                            m_st32(m, tmp90_va + 4u, def_h_bits);
                            m_st32(m, tmp90_va + 8u, def_h_bits);
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q2;
                            c->x[3] = (uint64_t)tmp90_va; c->x[4] = (uint64_t)cur_va; c->x[5] = 0ull; c->x[6] = 7ull;
                            guest_call(c, 0x01174fd0ull);
                        }
                    }
                }

                // --- Neighbor 3: (w25 + 1, w26), quad 3 vs neighbor quad 1 (+0x0c, +0x31) ---
                {
                    int32_t nx = w25 + 1, nz = w26;
                    m_st64(m, nbr_va, vtbl_coord);
                    m_st32(m, nbr_va + 8u,  (uint32_t)nx);
                    m_st32(m, nbr_va + 12u, (uint32_t)nz);
                    uint32_t ngw = m_ld32(m, x20 + 0x30u);
                    uint32_t ngh = m_ld32(m, x20 + 0x34u);
                    if (nx >= 0 && nz >= 0 && ngw > (uint32_t)nx && ngh > (uint32_t)nz) {
                        int32_t  nidx = (int32_t)(ngw * (uint32_t)nz + (uint32_t)nx);
                        uint32_t nov  = m_ldp32(m, x20 + 0x58u);
                        uint32_t nptr, nattr;
                        if (nov != 0u && m_ld32(m, x20 + 0x50u) > (uint32_t)nidx &&
                            m_ld8(m, nov + (uint32_t)((int64_t)nidx * 0x34LL) + 0x31u) != 7u) {
                            uint32_t c0 = nov + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x31u);
                            nptr  = c0 + 0x0cu;
                        } else {
                            uint32_t c0 = m_ldp32(m, x20 + 0x48u) + (uint32_t)((int64_t)nidx * 0x34LL);
                            nattr = m_ld8(m, c0 + 0x31u);
                            nptr  = c0 + 0x0cu;
                        }
                        c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)a_q3; c->x[2] = (uint64_t)nattr;
                        c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)nbr_va; c->x[5] = (uint64_t)m_ld8(m, flag_va);
                        guest_call(c, 0x011752c0ull);
                        uint32_t r5 = (uint32_t)c->x[0];
                        m_st32(m, tmp90_va, a_q3);
                        c->x[0] = (uint64_t)tmp90_va;
                        guest_call(c, 0x01186ba0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q3;
                            c->x[3] = (uint64_t)nptr; c->x[4] = (uint64_t)cur_va; c->x[5] = (uint64_t)r5; c->x[6] = (uint64_t)nattr;
                            guest_call(c, 0x01175600ull);
                        }
                    } else {
                        guest_call(c, 0x0118ba40ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            m_st32(m, tmp90_va + 0u, def_h_bits);
                            m_st32(m, tmp90_va + 4u, def_h_bits);
                            m_st32(m, tmp90_va + 8u, def_h_bits);
                            c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)p_q3;
                            c->x[3] = (uint64_t)tmp90_va; c->x[4] = (uint64_t)cur_va; c->x[5] = 0ull; c->x[6] = 7ull;
                            guest_call(c, 0x01175600ull);
                        }
                    }
                }

                // --- Build merged 52-byte cell at nbr_va (sp + 0x58) and run 4 internal edge updaters ---
                {
                    int32_t  tx2  = (int32_t)m_ld32(m, cur_va + 8u);
                    int32_t  tz2  = (int32_t)m_ld32(m, cur_va + 12u);
                    int32_t  idx2 = (int32_t)(m_ld32(m, x20 + 0x30u) * (uint32_t)tz2 + (uint32_t)tx2);
                    uint32_t ov2  = m_ldp32(m, x20 + 0x58u);
                    if (ov2 != 0u && m_ld32(m, x20 + 0x50u) > (uint32_t)idx2) {
                        ov2 = ov2 + (uint32_t)((int64_t)idx2 * 0x34LL);
                    } else {
                        ov2 = 0u;
                    }
                    uint32_t bs2 = (m_ld32(m, x20 + 0x40u) > (uint32_t)idx2)
                                 ? (m_ldp32(m, x20 + 0x48u) + (uint32_t)((int64_t)idx2 * 0x34LL))
                                 : 0u;

                    uint32_t s0 = (ov2 != 0u && m_ld8(m, ov2 + 0x30u) != 7u) ? ov2 : bs2;
                    uint32_t s1 = (ov2 != 0u && m_ld8(m, ov2 + 0x31u) != 7u) ? ov2 : bs2;
                    uint32_t s2 = (ov2 != 0u && m_ld8(m, ov2 + 0x32u) != 7u) ? ov2 : bs2;
                    uint32_t s3 = (ov2 != 0u && m_ld8(m, ov2 + 0x33u) != 7u) ? ov2 : bs2;

                    helper_copy12(m, nbr_va + 0x00u, s0 + 0x00u); m_st8(m, nbr_va + 0x30u, m_ld8(m, s0 + 0x30u));
                    helper_copy12(m, nbr_va + 0x0cu, s1 + 0x0cu); m_st8(m, nbr_va + 0x31u, m_ld8(m, s1 + 0x31u));
                    helper_copy12(m, nbr_va + 0x18u, s2 + 0x18u); m_st8(m, nbr_va + 0x32u, m_ld8(m, s2 + 0x32u));
                    helper_copy12(m, nbr_va + 0x24u, s3 + 0x24u); m_st8(m, nbr_va + 0x33u, m_ld8(m, s3 + 0x33u));

                    c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)nbr_va;
                    c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)a_q0; c->x[5] = (uint64_t)a_q1;
                    guest_call(c, 0x011758e0ull);

                    c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)nbr_va;
                    c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)a_q1; c->x[5] = (uint64_t)a_q2;
                    guest_call(c, 0x01175d70ull);

                    c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)nbr_va;
                    c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)a_q2; c->x[5] = (uint64_t)a_q3;
                    guest_call(c, 0x01176200ull);

                    c->x[0] = (uint64_t)x20; c->x[1] = (uint64_t)x19; c->x[2] = (uint64_t)nbr_va;
                    c->x[3] = (uint64_t)cur_va; c->x[4] = (uint64_t)a_q3; c->x[5] = (uint64_t)a_q0;
                    guest_call(c, 0x01176680ull);
                }
            }
        }

        if (cx < max_x) {
            cx++;
        } else {
            cx = min_x;
            cz++;
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 7. 0x0294fa50 (ResAnimCurve::EvalFloat) & 0x0294fb80 (ResAnimCurve::EvalInt)
//    Fully inlines all 3 keyframe searches (0x0294edb0 F32, 0x0294ee60 F16,
//    0x0294ef60 U8) + all 17 s_EvalFunc evaluators (0x0294f020..0x0294fa20:
//    Cubic/Linear/BakedFloat/StepInt/BakedInt x F32/S16/S8 + StepBool/BakedBool)
//    -> ZERO guest_calls to COLD main_p7 evaluators!
// ============================================================================

// Exact AArch64 FCVTMS (32-bit signed int, round toward -inf, saturate, NaN -> 0)
static inline int32_t arm_fcvtms_f32(float x) {
    if (isnan(x)) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    int32_t t = (int32_t)x;
    if ((float)t > x) t -= 1;
    return t;
}

// Inlined 0x0294edb0: ResAnimCurve::FindFrame<float>
static inline void res_anim_find_frame_f32(uint8_t *m, uint32_t curve, uint32_t cache, float frame) {
    uint32_t frames = m_ldp32(m, curve + 0u);
    uint32_t n      = m_ld16(m, curve + 0x12u);
    float    last   = m_ldf32(m, frames + (n << 2) - 4u);
    if (last <= frame) {
        uint32_t idx = (n - 1u) & 0xffffu;
        m_st32(m, cache + 8u, idx);
        float f0 = m_ldf32(m, frames + (idx << 2));
        m_stf32(m, cache + 0u, f0);
        m_stf32(m, cache + 4u, f0 + 1.0f);
        return;
    }
    int32_t idx = (int32_t)m_ld32(m, cache + 8u);
    float   cur = m_ldf32(m, frames + (uint32_t)((int64_t)idx << 2));
    if (cur > frame) {
        do {
            cur = m_ldf32(m, frames + (uint32_t)((int64_t)(idx - 1) << 2));
            idx--;
        } while (cur > frame);
    } else {
        idx++;
        do {
            cur = m_ldf32(m, frames + (uint32_t)((int64_t)idx << 2));
            idx++;
        } while (cur <= frame);
        idx -= 2;
    }
    m_st32(m, cache + 8u, (uint32_t)idx);
    m_st32(m, cache + 0u, m_ld32(m, frames + (uint32_t)((int64_t)idx << 2)));
    m_st32(m, cache + 4u, m_ld32(m, frames + (uint32_t)((int64_t)(idx + 1) << 2)));
}

// Inlined 0x0294ee60: ResAnimCurve::FindFrame<s10.5 int16>
static inline void res_anim_find_frame_f16(uint8_t *m, uint32_t curve, uint32_t cache, float frame) {
    float    scaled = frame * m_ldf32(m, 0x039d6000u); // 32.0f
    int32_t  key    = arm_fcvtms_f32(scaled);
    uint32_t frames = m_ldp32(m, curve + 0u);
    uint32_t n      = m_ld16(m, curve + 0x12u);
    int32_t  last   = (int32_t)(int16_t)m_ld16(m, frames + (n << 1) - 2u);
    float    inv32  = m_ldf32(m, 0x039d5e38u); // 0.03125f
    if (last <= key) {
        uint32_t idx = (n - 1u) & 0xffffu;
        m_st32(m, cache + 8u, idx);
        float f0 = (float)(int32_t)(int16_t)m_ld16(m, frames + (idx << 1)) * inv32;
        m_stf32(m, cache + 0u, f0);
        m_stf32(m, cache + 4u, f0 + 1.0f);
        return;
    }
    int32_t idx = (int32_t)m_ld32(m, cache + 8u);
    int32_t cur = (int32_t)(int16_t)m_ld16(m, frames + (uint32_t)((int64_t)idx << 1));
    if (cur > key) {
        do {
            cur = (int32_t)(int16_t)m_ld16(m, frames + (uint32_t)((int64_t)(idx - 1) << 1));
            idx--;
        } while (cur > key);
    } else {
        idx++;
        do {
            cur = (int32_t)(int16_t)m_ld16(m, frames + (uint32_t)((int64_t)idx << 1));
            idx++;
        } while (cur <= key);
        idx -= 2;
    }
    m_st32(m, cache + 8u, (uint32_t)idx);
    float f0 = (float)(int32_t)(int16_t)m_ld16(m, frames + (uint32_t)((int64_t)idx << 1)) * inv32;
    float f1 = (float)(int32_t)(int16_t)m_ld16(m, frames + (uint32_t)((int64_t)(idx + 1) << 1)) * inv32;
    m_stf32(m, cache + 0u, f0);
    m_stf32(m, cache + 4u, f1);
}

// Inlined 0x0294ef60: ResAnimCurve::FindFrame<uint8_t>
static inline void res_anim_find_frame_u8(uint8_t *m, uint32_t curve, uint32_t cache, float frame) {
    uint32_t key    = (uint32_t)arm_fcvtzs_f32(frame);
    uint32_t frames = m_ldp32(m, curve + 0u);
    uint32_t n      = m_ld16(m, curve + 0x12u);
    uint32_t last   = m_ld8(m, frames + n - 1u);
    if (last <= key) {
        uint32_t idx = (n - 1u) & 0xffffu;
        m_st32(m, cache + 8u, idx);
        float f0 = (float)(uint32_t)m_ld8(m, frames + idx);
        m_stf32(m, cache + 0u, f0);
        m_stf32(m, cache + 4u, f0 + 1.0f);
        return;
    }
    int32_t  idx = (int32_t)m_ld32(m, cache + 8u);
    uint32_t cur = m_ld8(m, frames + (uint32_t)idx);
    if (cur > key) {
        do {
            cur = m_ld8(m, frames + (uint32_t)(idx - 1));
            idx--;
        } while (cur > key);
    } else {
        idx++;
        do {
            cur = m_ld8(m, frames + (uint32_t)idx);
            idx++;
        } while (cur <= key);
        idx -= 2;
    }
    m_st32(m, cache + 8u, (uint32_t)idx);
    m_stf32(m, cache + 0u, (float)(uint32_t)m_ld8(m, frames + (uint32_t)idx));
    m_stf32(m, cache + 4u, (float)(uint32_t)m_ld8(m, frames + (uint32_t)(idx + 1)));
}

// Common frame-cache hit check + FindFrame dispatch shared by all 10 keyframed evaluators
static inline void res_anim_ensure_frame_cache(Cpu *c, uint32_t curve, uint32_t cache, float frame,
                                               float *out_cstart, float *out_cend) {
    uint8_t *m      = c->mem;
    float    cstart = m_ldf32(m, cache + 0u);
    if (!(cstart > frame)) {
        float cend = m_ldf32(m, cache + 4u);
        if (cend > frame || isnan(cend) || isnan(frame)) {
            *out_cstart = cstart;
            *out_cend   = cend;
            return;
        }
    }
    float    s0   = m_ldf32(m, curve + 0x18u);
    float    s1   = m_ldf32(m, curve + 0x1cu);
    float    invd = 1.0f / (s1 - s0);
    float    t    = (frame - s0) * invd;
    uint16_t nf   = m_ld16(m, curve + 0x12u);
    int32_t  g    = arm_fcvtzs_f32(t * (float)(uint32_t)nf);
    m_st32(m, cache + 8u, (uint32_t)g);
    uint32_t nf2  = m_ld16(m, curve + 0x12u);
    if (!(nf2 > (uint32_t)g)) {
        m_st32(m, cache + 8u, nf2 - 1u);
    }

    uint32_t ftype = m_ld16(m, curve + 0x10u) & 3u;
    uint32_t ftbl  = m_ldp32(m, 0x04318f40u);
    uint32_t fent  = ftbl + (ftype << 4);
    uint64_t ffn   = m_ld64(m, fent + 0u);
    int64_t  fadj  = (int64_t)m_ld64(m, fent + 8u);
    uint32_t fthis = (uint32_t)((int64_t)(uint64_t)curve + (fadj >> 1));

    switch (ffn) {
        case 0x0294edb0ull:
            res_anim_find_frame_f32(m, fthis, cache, frame);
            break;
        case 0x0294ee60ull:
            res_anim_find_frame_f16(m, fthis, cache, frame);
            break;
        case 0x0294ef60ull:
            res_anim_find_frame_u8(m, fthis, cache, frame);
            break;
        default:
            c->x[0] = (uint64_t)fthis;
            c->x[1] = (uint64_t)cache;
            v_set32(&c->v[0], f32_to_u32(frame));
            guest_call(c, ffn);
            break;
    }
    *out_cstart = m_ldf32(m, cache + 0u);
    *out_cend   = m_ldf32(m, cache + 4u);
}

// Inline dispatcher for all 9 float s_EvalFunc evaluators (0x0294f020..0x0294f6a0)
static inline int res_anim_eval_float_inline(Cpu *c, uint64_t target, uint32_t curve,
                                             uint32_t cache, float frame, float *out_res) {
    uint8_t *m = c->mem;
    float cstart, cend;
    switch (target) {
        case 0x0294f020ull: { // Cubic F32
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 4);
            float c0 = m_ldf32(m, p + 0u), c1 = m_ldf32(m, p + 4u);
            float c2 = m_ldf32(m, p + 8u), c3 = m_ldf32(m, p + 12u);
            float hi = t * (t * (c2 + (t * c3)));
            *out_res = (c0 + (t * c1)) + hi;
            return 1;
        }
        case 0x0294f120ull: { // Cubic S16
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 3);
            float c0 = (float)(int32_t)(int16_t)m_ld16(m, p + 0u);
            float c1 = (float)(int32_t)(int16_t)m_ld16(m, p + 2u);
            float c2 = (float)(int32_t)(int16_t)m_ld16(m, p + 4u);
            float c3 = (float)(int32_t)(int16_t)m_ld16(m, p + 6u);
            float hi = t * (t * ((t * c3) + c2));
            *out_res = ((t * c1) + c0) + hi;
            return 1;
        }
        case 0x0294f240ull: { // Cubic S8
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 2);
            float c0 = (float)(int32_t)(int8_t)m_ld8(m, p + 0u);
            float c1 = (float)(int32_t)(int8_t)m_ld8(m, p + 1u);
            float c2 = (float)(int32_t)(int8_t)m_ld8(m, p + 2u);
            float c3 = (float)(int32_t)(int8_t)m_ld8(m, p + 3u);
            float hi = t * (t * ((t * c3) + c2));
            *out_res = ((t * c1) + c0) + hi;
            return 1;
        }
        case 0x0294f350ull: { // Linear F32
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 3);
            float c0 = m_ldf32(m, p + 0u), c1 = m_ldf32(m, p + 4u);
            *out_res = c0 + (t * c1);
            return 1;
        }
        case 0x0294f430ull: { // Linear S16
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 2);
            float c0 = (float)(int32_t)(int16_t)m_ld16(m, p + 0u);
            float c1 = (float)(int32_t)(int16_t)m_ld16(m, p + 2u);
            *out_res = (t * c1) + c0;
            return 1;
        }
        case 0x0294f520ull: { // Linear S8
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            float   t   = (frame - cstart) * (1.0f / (cend - cstart));
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            uint32_t p  = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 1);
            float c0 = (float)(int32_t)(int8_t)m_ld8(m, p + 0u);
            float c1 = (float)(int32_t)(int8_t)m_ld8(m, p + 1u);
            *out_res = (t * c1) + c0;
            return 1;
        }
        case 0x0294f610ull: { // BakedFloat F32
            int32_t  fi  = arm_fcvtzs_f32(frame);
            int32_t  si  = arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u));
            int32_t  idx = (int32_t)((uint32_t)fi - (uint32_t)si);
            float    t   = frame - (float)fi;
            uint32_t p   = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 2);
            float v0 = m_ldf32(m, p + 0u), v1 = m_ldf32(m, p + 4u);
            *out_res = (t * v1) + ((1.0f - t) * v0);
            return 1;
        }
        case 0x0294f650ull: { // BakedFloat S16
            int32_t  fi  = arm_fcvtzs_f32(frame);
            int32_t  si  = arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u));
            int32_t  idx = (int32_t)((uint32_t)fi - (uint32_t)si);
            float    t   = frame - (float)fi;
            uint32_t p   = m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 1);
            float v0 = (float)(int32_t)(int16_t)m_ld16(m, p + 0u);
            float v1 = (float)(int32_t)(int16_t)m_ld16(m, p + 2u);
            *out_res = (t * v1) + ((1.0f - t) * v0);
            return 1;
        }
        case 0x0294f6a0ull: { // BakedFloat S8
            int32_t  fi  = arm_fcvtzs_f32(frame);
            int32_t  si  = arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u));
            int32_t  idx = (int32_t)((uint32_t)fi - (uint32_t)si);
            float    t   = frame - (float)fi;
            uint32_t p   = m_ldp32(m, curve + 8u) + (uint32_t)idx;
            float v0 = (float)(int32_t)(int8_t)m_ld8(m, p + 0u);
            float v1 = (float)(int32_t)(int8_t)m_ld8(m, p + 1u);
            *out_res = (t * v1) + ((1.0f - t) * v0);
            return 1;
        }
        default:
            return 0;
    }
}

// Inline dispatcher for all 8 int/bool s_EvalFunc evaluators (0x0294f6f0..0x0294fa20)
static inline int res_anim_eval_int_inline(Cpu *c, uint64_t target, uint32_t curve,
                                           uint32_t cache, float frame, uint32_t *out_res) {
    uint8_t *m = c->mem;
    float cstart, cend;
    switch (target) {
        case 0x0294f6f0ull: { // StepInt S32
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            *out_res = m_ld32(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 2));
            return 1;
        }
        case 0x0294f7a0ull: { // StepInt S16
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            *out_res = (uint32_t)(int32_t)(int16_t)m_ld16(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 1));
            return 1;
        }
        case 0x0294f850ull: { // StepInt S8
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            int32_t idx = (int32_t)m_ld32(m, cache + 8u);
            *out_res = (uint32_t)(int32_t)(int8_t)m_ld8(m, m_ldp32(m, curve + 8u) + (uint32_t)idx);
            return 1;
        }
        case 0x0294f900ull: { // BakedInt S32
            int32_t idx = (int32_t)((uint32_t)arm_fcvtzs_f32(frame) - (uint32_t)arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u)));
            *out_res = m_ld32(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 2));
            return 1;
        }
        case 0x0294f920ull: { // BakedInt S16
            int32_t idx = (int32_t)((uint32_t)arm_fcvtzs_f32(frame) - (uint32_t)arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u)));
            *out_res = (uint32_t)(int32_t)(int16_t)m_ld16(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)idx << 1));
            return 1;
        }
        case 0x0294f940ull: { // BakedInt S8
            int32_t idx = (int32_t)((uint32_t)arm_fcvtzs_f32(frame) - (uint32_t)arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u)));
            *out_res = (uint32_t)(int32_t)(int8_t)m_ld8(m, m_ldp32(m, curve + 8u) + (uint32_t)idx);
            return 1;
        }
        case 0x0294f960ull: { // StepBool
            res_anim_ensure_frame_cache(c, curve, cache, frame, &cstart, &cend);
            int32_t  idx   = (int32_t)m_ld32(m, cache + 8u);
            int32_t  widx  = idx >> 5;
            uint32_t word  = m_ld32(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)widx << 2));
            *out_res = (word >> ((uint32_t)idx & 31u)) & 1u;
            return 1;
        }
        case 0x0294fa20ull: { // BakedBool
            int32_t  idx   = (int32_t)((uint32_t)arm_fcvtzs_f32(frame) - (uint32_t)arm_fcvtzs_f32(m_ldf32(m, curve + 0x18u)));
            int32_t  widx  = idx >> 5;
            uint32_t word  = m_ld32(m, m_ldp32(m, curve + 8u) + (uint32_t)((int64_t)widx << 2));
            *out_res = (word >> ((uint32_t)idx & 31u)) & 1u;
            return 1;
        }
        default:
            return 0;
    }
}

ACNH_HOT void hle_game_0294fa50(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t cache_va = (uint32_t)c->x[1];
    float    s0       = v_getf32(&c->v[0], 0);
    float    s1       = m_ldf32(m, x19 + 0x18u);
    float    s2       = m_ldf32(m, x19 + 0x1cu);
    float    s8       = m_ldf32(m, x19 + 0x24u);
    uint32_t w8       = m_ld16(m, x19 + 0x10u);

    if (!(s1 <= s0 && s2 >= s0)) {
        float s3 = s1 - s0;
        int   do_wrap = 0;
        uint32_t w9 = 0u, w10 = 0u;

        if (s3 > 0.0f) {
            if ((w8 & 0x300u) == 0u) {
                s0 = s1;
            } else {
                w9      = 0u;
                w10     = (w8 >> 8) & 3u;
                do_wrap = 1;
            }
        } else {
            if ((w8 & 0x3000u) == 0u) {
                s0 = s2;
            } else {
                s3      = s0 - s2;
                w10     = (w8 >> 12) & 3u;
                w9      = 1u;
                do_wrap = 1;
            }
        }

        if (do_wrap) {
            float   dur = s2 - s1;
            float   q   = s3 / dur;
            int32_t qi  = arm_fcvtzs_f32(q);
            float   rem = s3 - (dur * (float)qi);
            uint32_t sel;
            if (w10 == 2u) {
                sel = (uint32_t)qi & 1u;
            } else {
                if (w10 == 3u) {
                    float ncyc  = (float)(int32_t)((uint32_t)qi + 1u);
                    float delta = m_ldf32(m, x19 + 0x28u);
                    float pos_d = delta * ncyc;
                    float neg_d = arm_fnmul_f32(delta, ncyc);
                    s8 = s8 + ((w9 != 0u) ? pos_d : neg_d);
                }
                sel = 1u;
            }
            float cand_hi = s2 - rem;
            float cand_lo = s1 + rem;
            s0 = (sel == w9) ? cand_lo : cand_hi;
        }
    }

    uint32_t tbl    = m_ldp32(m, 0x04318f48u);
    uint32_t row    = (w8 >> 4) & 7u;
    uint32_t col    = (w8 >> 2) & 3u;
    uint32_t ent    = tbl + row * 0x30u + (col << 4);
    uint64_t fn_v   = m_ld64(m, ent + 0u);
    int64_t  adj    = (int64_t)m_ld64(m, ent + 8u);
    uint64_t this_p = (uint64_t)((int64_t)(uint64_t)x19 + (adj >> 1));
    uint64_t target = fn_v;
    if ((adj & 1LL) != 0LL) {
        uint32_t vtbl = m_ldp32(m, (uint32_t)this_p);
        target = m_ld64(m, vtbl + (uint32_t)fn_v);
    }

    float res;
    if (!res_anim_eval_float_inline(c, target, (uint32_t)this_p, cache_va, s0, &res)) {
        c->x[0] = this_p;
        c->x[1] = (uint64_t)cache_va;
        v_set32(&c->v[0], f32_to_u32(s0));
        guest_call(c, target);
        res = v_getf32(&c->v[0], 0);
    }

    float scale = m_ldf32(m, x19 + 0x20u);
    float out   = s8 + (res * scale);
    v_set32(&c->v[0], f32_to_u32(out));
}

void hle_game_0294fb80(Cpu *c);

ACNH_HOT void hle_game_0294fb80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x0       = (uint32_t)c->x[0];
    uint32_t cache_va = (uint32_t)c->x[1];
    float    s0       = v_getf32(&c->v[0], 0);
    float    s1       = m_ldf32(m, x0 + 0x18u);
    float    s2       = m_ldf32(m, x0 + 0x1cu);
    uint32_t w19      = m_ld32(m, x0 + 0x24u);
    uint32_t w8       = m_ld16(m, x0 + 0x10u);

    if (!(s1 <= s0 && s2 >= s0)) {
        float s3 = s1 - s0;
        int   do_wrap = 0;
        uint32_t w9 = 0u, w10 = 0u;

        if (s3 > 0.0f) {
            if ((w8 & 0x300u) == 0u) {
                s0 = s1;
            } else {
                w9      = 0u;
                w10     = (w8 >> 8) & 3u;
                do_wrap = 1;
            }
        } else {
            if ((w8 & 0x3000u) == 0u) {
                s0 = s2;
            } else {
                s3      = s0 - s2;
                w10     = (w8 >> 12) & 3u;
                w9      = 1u;
                do_wrap = 1;
            }
        }

        if (do_wrap) {
            float   dur = s2 - s1;
            float   q   = s3 / dur;
            int32_t qi  = arm_fcvtzs_f32(q);
            float   rem = s3 - (dur * (float)qi);
            uint32_t sel;
            if (w10 == 2u) {
                sel = (uint32_t)qi & 1u;
            } else {
                if (w10 == 3u) {
                    uint32_t ncyc  = (uint32_t)qi + 1u;
                    uint32_t delta = m_ld32(m, x0 + 0x28u);
                    uint32_t prod  = delta * ncyc;
                    if (w9 == 0u) prod = 0u - prod;
                    w19 = w19 + prod;
                }
                sel = 1u;
            }
            float cand_hi = s2 - rem;
            float cand_lo = s1 + rem;
            s0 = (sel == w9) ? cand_lo : cand_hi;
        }
    }

    uint32_t tbl    = m_ldp32(m, 0x04318f50u);
    uint32_t row    = ((w8 & 0x70u) - 0x40u) >> 4;
    uint32_t col    = (w8 >> 2) & 3u;
    uint32_t ent    = tbl + (uint32_t)((uint64_t)row * 0x30ull) + (col << 4);
    uint64_t fn_v   = m_ld64(m, ent + 0u);
    int64_t  adj    = (int64_t)m_ld64(m, ent + 8u);
    uint64_t this_p = (uint64_t)((int64_t)(uint64_t)x0 + (adj >> 1));
    uint64_t target = fn_v;
    if ((adj & 1LL) != 0LL) {
        uint32_t vtbl = m_ldp32(m, (uint32_t)this_p);
        target = m_ld64(m, vtbl + (uint32_t)fn_v);
    }

    uint32_t res = 0u;
    if (!res_anim_eval_int_inline(c, target, (uint32_t)this_p, cache_va, s0, &res)) {
        c->x[0] = this_p;
        c->x[1] = (uint64_t)cache_va;
        v_set32(&c->v[0], f32_to_u32(s0));
        guest_call(c, target);
        res = (uint32_t)c->x[0];
    }

    c->x[0] = (uint64_t)(uint32_t)(res + w19);
}

// ============================================================================
// 8. 0x0204c9e0: 3D audio/camera distance & projection calculator (426 insns pure leaf!)
//    Inlines 0x0204c730 (172 insns), 0x0298b4b0 (26 insns), 0x0298b440 (27 insns).
// ============================================================================

static inline float helper_0298b4b0_fast_logf(const uint8_t *m, float s0) {
    uint32_t w8  = f32_to_u32(s0);
    uint32_t w10 = 0x3f800000u | (w8 & 0x007fffffu);
    float    f0  = u32_to_f32(w10) + (-1.0f);
    int32_t  ex  = (int32_t)((w8 >> 23) & 0xffu) - 0x7f;
    float    c256 = m_ldf32(m, 0x039d5b68u);
    int32_t  idx  = arm_fcvtzs_f32(f0 * 256.0f);
    float    s2   = f0 * c256;
    float    frac = s2 - (float)(uint32_t)idx;
    uint32_t tbl  = m_ldp32(m, 0x04319688u);
    uint32_t ent  = tbl + ((uint32_t)idx << 3);
    float    t0   = m_ldf32(m, ent + 0u);
    float    t1   = m_ldf32(m, ent + 4u);
    float    ln2  = m_ldf32(m, 0x039d631cu);
    return ((float)ex * ln2) + (t0 + (frac * t1));
}

static inline float helper_0298b440_fast_expf(const uint8_t *m, float s0) {
    float   inv_ln2 = m_ldf32(m, 0x039d6318u);
    float   ln2     = m_ldf32(m, 0x039d631cu);
    float   scale   = m_ldf32(m, 0x039d6048u);
    int32_t w8      = arm_fcvtzs_f32(s0 * inv_ln2);
    float   s4      = (float)w8 * ln2;
    float   x       = ((s0 - s4) + ln2) * scale;
    int32_t w9      = arm_fcvtzs_f32(x);
    float   frac    = x - (float)(uint32_t)w9;
    uint32_t tbl    = m_ldp32(m, 0x04319680u);
    uint32_t ent    = tbl + ((uint32_t)w9 << 3);
    float   t0      = m_ldf32(m, ent + 0u);
    float   t1      = m_ldf32(m, ent + 4u);
    float   y       = t0 + (frac * t1);
    uint32_t bits   = (f32_to_u32(y) + ((uint32_t)w8 << 23)) & 0x7fffffffu;
    return u32_to_f32(bits);
}

static inline float helper_fast_sqrt_pos(const uint8_t *m, float x) {
    if (!(x > 0.0f)) return 0.0f;
    return helper_0298b440_fast_expf(m, helper_0298b4b0_fast_logf(m, x) * 0.5f);
}

static inline void helper_0204c730(const uint8_t *m, uint32_t self, float out_v[3],
                                   uint32_t in_x_bits, float in_y, float in_z) {
    if (m_ld64(m, self + 0x50u) == 0ull) return;
    float s0 = in_y;
    float s1 = in_z;
    if (m_ld8(m, self + 0x81u) == 0u) {
        out_v[0] = u32_to_f32(in_x_bits);
        out_v[1] = s0;
        out_v[2] = s1;
        return;
    }

    float   s2  = m_ldf32(m, self + 0x108u);
    float   s3  = m_ldf32(m, self + 0x10cu);
    int32_t sp8 = 0, spc = 0;
    float   s4  = 1.0f;

    if (m_ld8(m, self + 0xa0u) != 0u) {
        int32_t  cnt = (int32_t)m_ld32(m, self + 0x120u);
        uint32_t arr = m_ldp32(m, self + 0x128u);
        if (cnt != 0) {
            float    deg = m_ldf32(m, self + 0xa4u) * m_ldf32(m, 0x039d5db4u);
            uint32_t p0  = m_ldp32(m, arr);
            float    t0  = m_ldf32(m, p0 + 4u);
            if (deg <= t0) {
                spc = (int32_t)m_ld32(m, p0);
                sp8 = spc;
                s4  = 1.0f;
            } else {
                int found = 0;
                for (int64_t i = 1; i < (int64_t)cnt; i++) {
                    uint32_t pi = m_ldp32(m, arr + (uint32_t)(i << 3));
                    float    ti = m_ldf32(m, pi + 4u);
                    if (deg <= ti) {
                        uint32_t prev = m_ldp32(m, arr + (uint32_t)((i - 1) << 3));
                        spc = (int32_t)m_ld32(m, prev);
                        sp8 = (int32_t)m_ld32(m, pi);
                        float tprev = m_ldf32(m, prev + 4u);
                        s4 = (deg - tprev) / (ti - tprev);
                        found = 1;
                        break;
                    }
                }
                if (!found) {
                    s4 = 1.0f;
                    uint32_t last = m_ldp32(m, arr + (uint32_t)((int64_t)(cnt - 1) << 3));
                    if (last != 0u) {
                        spc = (int32_t)m_ld32(m, last);
                        sp8 = spc;
                    }
                }
            }
        }
    }

    uint32_t base_tbl = 0x039fc8b4u;
    uint32_t row_a = ((uint32_t)spc < 4u) ? (base_tbl + ((uint32_t)spc << 5)) : base_tbl;
    uint32_t row_b = ((uint32_t)sp8 < 4u) ? (base_tbl + ((uint32_t)sp8 << 5)) : base_tbl;

    float s5, s16;
    if (s1 <= s3) {
        float a0 = m_ldf32(m, row_a + 0x08u), b0 = m_ldf32(m, row_b + 0x08u);
        s16 = a0 + (s4 * (b0 - a0));
        float a1 = m_ldf32(m, row_a + 0x0cu), b1 = m_ldf32(m, row_b + 0x0cu);
        s5  = a1 + (s4 * (b1 - a1));
    } else if (s1 > s3) {
        float a0 = m_ldf32(m, row_a + 0x00u), b0 = m_ldf32(m, row_b + 0x00u);
        s16 = a0 + (s4 * (b0 - a0));
        float a1 = m_ldf32(m, row_a + 0x04u), b1 = m_ldf32(m, row_b + 0x04u);
        s5  = a1 + (s4 * (b1 - a1));
    } else {
        // NaN case
        s5  = 0.0f;
        s16 = 0.0f;
    }

    float s6, s7;
    if (s0 < s2 || s0 > s2) {
        s6 = 1.5f;
        s7 = 1.0f;
    } else {
        s6 = 0.0f;
        s7 = 0.0f;
    }

    float d1 = s3 - s1;
    // ARM64 fcmp d1, #0.0; fcsel -d1, d1, lt (lt = N != V = !(d1 >= 0.0f))
    float ad1 = (!(d1 >= 0.0f)) ? -d1 : d1;
    float s18 = ad1 / 10.0f;
    s16 = arm_fminnm_f32(s18 / s16, 1.0f);

    float d0  = s2 - s0;
    float ad0 = (!(d0 >= 0.0f)) ? -d0 : d0;
    s18 = ad0 / 10.0f;

    float ra10 = m_ldf32(m, row_a + 0x10u), ra14 = m_ldf32(m, row_a + 0x14u);
    float rb10 = m_ldf32(m, row_b + 0x10u), rb14 = m_ldf32(m, row_b + 0x14u);
    float s19  = ra10 + (s4 * (rb10 - ra10));
    float s17  = ra14 + (s4 * (rb14 - ra14));

    if (!(s18 > s19)) {
        float ra18 = m_ldf32(m, row_a + 0x18u), rb18 = m_ldf32(m, row_b + 0x18u);
        float t18  = ra18 + (s4 * (rb18 - ra18));
        if (s18 > t18) {
            float r = arm_fminnm_f32((s18 - t18) / (s19 - t18), 1.0f);
            s17 = ((s17 + (-1.0f)) * r) + 1.0f;
        } else {
            s17 = 1.0f;
        }
    }

    float s4_f = arm_fminnm_f32(s18 / s7, 1.0f);
    s1 = s3 + ((s1 - s3) * (s5 * (s16 * s17)));
    s0 = s2 + ((s0 - s2) * (s6 * s4_f));

    out_v[0] = u32_to_f32(in_x_bits);
    out_v[1] = s0;
    out_v[2] = s1;
}

void hle_game_0204c9e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x2  = (uint32_t)c->x[2];

    if (m_ld64(m, x20 + 0x50u) == 0ull) return;

    uint32_t p_b = m_ldp32(m, x20 + 0x70u);
    if (p_b == 0u) p_b = x20 + 0x104u;

    float ax = m_ldf32(m, x20 + 0xf8u);
    float ay = m_ldf32(m, x20 + 0xfcu);
    float az = m_ldf32(m, x20 + 0x100u);

    float bx = m_ldf32(m, p_b + 0u);
    float by = m_ldf32(m, p_b + 4u);
    float bz = m_ldf32(m, p_b + 8u);

    uint32_t in_x_bits = m_ld32(m, x2 + 0u);
    float    in_y      = m_ldf32(m, x2 + 4u);
    float    in_z      = m_ldf32(m, x2 + 8u);
    float    qpos[3]   = { u32_to_f32(in_x_bits), in_y, in_z };
    helper_0204c730(m, x20, qpos, in_x_bits, in_y, in_z);

    float dx = bx - ax;
    float dy = by - ay;
    float dz = bz - az;
    // Exact ARM64 fadd order: (dy*dy + dx*dx) then (dz*dz + sum)
    float len2 = (dz * dz) + ((dy * dy) + (dx * dx));
    float len  = helper_fast_sqrt_pos(m, len2);

    float eps  = m_ldf32(m, 0x039d6484u);
    float neps = m_ldf32(m, 0x039d6400u);

    float s8, s9;
    // Degenerate iff len <= eps && len >= neps (non-NaN)
    if (len <= eps && len >= neps) {
        float ux = ax - qpos[0];
        float uy = ay - qpos[1];
        float uz = az - qpos[2];
        float d2 = ((ux * ux) + (uy * uy)) + (uz * uz);
        s8 = helper_fast_sqrt_pos(m, d2);
        m_stf32(m, x19 + 0u, s8);
        m_stf32(m, x19 + 4u, s8);
        if (m_ld8(m, x20 + 0x98u) != 0u) {
            float cx = m_ldf32(m, x20 + 0x8cu) - qpos[0];
            float cy = m_ldf32(m, x20 + 0x90u) - qpos[1];
            float cz = m_ldf32(m, x20 + 0x94u) - qpos[2];
            float c2 = ((cx * cx) + (cy * cy)) + (cz * cz);
            s9 = helper_fast_sqrt_pos(m, c2);
        } else {
            s9 = s8;
        }
    } else {
        float nx = dx, ny = dy, nz = dz;
        if (len > 0.0f) {
            float inv = 1.0f / len;
            nx = dx * inv;
            ny = dy * inv;
            nz = dz * inv;
        }
        float qx = qpos[0], qy = qpos[1], qz = qpos[2];
        float px = qx - ax, py = qy - ay, pz = qz - az;
        float dot = ((nx * px) + (ny * py)) + (nz * pz);
        float t   = dot / len;

        float t_lo_raw = m_ldf32(m, x20 + 0x68u);
        float t_hi_raw = m_ldf32(m, x20 + 0x78u);
        float t_max = (t_lo_raw > t_hi_raw) ? t_lo_raw : t_hi_raw;
        float t_min = (t_lo_raw > t_hi_raw) ? t_hi_raw : t_lo_raw;
        float t_c1  = (t > t_max) ? t_max : t;
        float t_cl  = (t < t_min) ? t_min : t_c1;

        float ex = (ax + (dx * t_cl)) - qx;
        float ey = (ay + (dy * t_cl)) - qy;
        float ez = (az + (dz * t_cl)) - qz;
        float e2 = (ez * ez) + ((ex * ex) + (ey * ey));
        s8 = helper_fast_sqrt_pos(m, e2);

        float fx = bx - qx;
        float fy = by - qy;
        float fz = bz - qz;
        float f2 = ((fx * fx) + (fy * fy)) + (fz * fz);
        s9 = helper_fast_sqrt_pos(m, f2);

        m_stf32(m, x19 + 0u, s8);
        m_stf32(m, x19 + 4u, s8);
        if (m_ld8(m, x20 + 0x98u) != 0u) {
            float cx = m_ldf32(m, x20 + 0x8cu) - qx;
            float cy = m_ldf32(m, x20 + 0x90u) - qy;
            float cz = m_ldf32(m, x20 + 0x94u) - qz;
            float c2 = ((cx * cx) + (cy * cy)) + (cz * cz);
            s9 = helper_fast_sqrt_pos(m, c2);
        }
    }

    m_stf32(m, x19 + 0x08u, s9);
    m_stf32(m, x19 + 0x0cu, s9);
    m_stf32(m, x19 + 0x10u, s8);
    m_stf32(m, x19 + 0x14u, s9);
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t6_table[] = {
    { 0x01162ab0u, hle_game_01162ab0, "game_01162ab0" }, // Field .pbc 4-corner ground-attribute sampler
    { 0x0118b5e0u, hle_game_0118b5e0, "game_0118b5e0" }, // Ground-attribute lookup (inlined + standalone)
    { 0x0118b570u, hle_game_0118b570, "game_0118b570" }, // Ground-attribute overlay lookup (inlined + standalone)
    { 0x02f5fe70u, hle_game_02f5fe70, "game_02f5fe70" }, // Phive rigid-body / bone transform & AABB updater
    { 0x019f0c80u, hle_game_019f0c80, "game_019f0c80" }, // Insect/actor 2x2 tile-area walkability check
    { 0x01173690u, hle_game_01173690, "game_01173690" }, // Field .pbc grid-area tile & neighbor updater
    { 0x0294fa50u, hle_game_0294fa50, "game_0294fa50" }, // g3d::ResAnimCurve::EvalFloat (all 3 FindFrame + 9 evals inlined)
    { 0x0294fb80u, hle_game_0294fb80, "game_0294fb80" }, // g3d::ResAnimCurve::EvalInt (all 3 FindFrame + 8 evals inlined)
    { 0x0204c9e0u, hle_game_0204c9e0, "game_0204c9e0" }, // 3D audio/camera distance & projection (pure leaf)
};

const GameHotHleEntry *game_hot_hle_t6_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t6_table) / sizeof(g_game_hot_hle_t6_table[0]));
    }
    return g_game_hot_hle_t6_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t6_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t6_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
