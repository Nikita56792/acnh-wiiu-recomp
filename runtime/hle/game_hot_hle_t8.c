// Native C HLE implementations of Tier-8 ACNH v1.0.0 live Airport & Island CPU hotspots.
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
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
static inline float t8_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
static inline float t8_sqrtf(float x) { return sqrtf(x); }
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

// Exact AArch64 FNEG (bitwise sign flip) & FABS (clear sign bit)
static inline float arm_fneg_f32(float a) {
    return u32_to_f32(f32_to_u32(a) ^ 0x80000000u);
}

static inline float arm_fabs_f32(float a) {
    return u32_to_f32(f32_to_u32(a) & 0x7fffffffu);
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_i32_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 FCVTZS (64-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int64_t arm_fcvtzs_i64_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

// Exact AArch64 FSQRT with NaN fallback to PLT sqrtf (0x0320e570)
static inline float arm_fsqrt_f32(Cpu *c, float x) {
    float r = t8_sqrtf(x);
    if (__builtin_expect(r == r, 1)) return r;
    v_set32(&c->v[0], f32_to_u32(x));
    guest_call(c, 0x0320e570ull);
    return v_getf32(&c->v[0], 0);
}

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

// Acquire-guarded C++ static RTTI type-info initializer
static inline void t8_rtti_ensure_init(Cpu *c, uint32_t guard_got, uint32_t type_got, uint32_t vtbl_got) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((m_lda8(c, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        guest_call(c, 0x0320e3e0ull); // __cxa_guard_acquire
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = m_ld64(m, vtbl_got) + 0x10ull;
            m_st64(m, m_ldp32(m, type_got), vt);
            c->x[0] = (uint64_t)guard_va;
            guest_call(c, 0x0320e3f0ull); // __cxa_guard_release
        }
    }
}

// ============================================================================
// 1. 0x0172c120: Field wind-field 2D bilinear grid sampler (10.7-11.3% Island PC)
//    Pure leaf: 296 lifted lines -> straight-line native C!
// ============================================================================

void hle_game_0172c120(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];

    uint32_t p_gx = m_ldp32(m, x19 + 0x00u);
    uint32_t p_gz = m_ldp32(m, x19 + 0x08u);
    uint32_t gx   = m_ld32(m, p_gx);
    uint32_t gz   = m_ld32(m, p_gz);

    uint32_t gw    = m_ld32(m, x1 + 0x00u);
    uint32_t cells = m_ldp32(m, x1 + 0x08u);
    uint32_t x20;
    if (gw > gx && m_ld32(m, x1 + 0x04u) > gz) {
        int32_t idx = (int32_t)(gx + gw * gz);
        x20 = (uint32_t)((int64_t)cells + (int64_t)idx * 0x3cLL);
    } else {
        x20 = cells;
    }

    if (m_ld8(m, x20 + 0x20u) == 0u) {
        uint32_t g0 = m_ldp32(m, 0x042d06b0u);
        v_set32(&c->v[0], m_ld32(m, g0 + 0x00u));
        v_set32(&c->v[1], m_ld32(m, g0 + 0x04u));
        v_set32(&c->v[2], m_ld32(m, g0 + 0x08u));
        return;
    }

    uint32_t b1   = (uint32_t)m_ld8(m, m_ldp32(m, x19 + 0x10u));
    uint32_t b2   = (uint32_t)m_ld8(m, m_ldp32(m, x19 + 0x18u));
    uint32_t both = ((b1 != 0u) ? 1u : 0u) & ((b2 != 0u) ? 1u : 0u);

    uint32_t off_a, off_b;
    if (both == 1u) {
        off_a = 0x24u;
        off_b = 0x28u;
    } else if (b1 != 0u) {
        off_a = 0x2cu;
        off_b = 0x30u;
    } else {
        off_a = 0x34u;
        off_b = 0x38u;
    }

    float s9 = m_ldf32(m, x20 + off_a);
    float s8 = m_ldf32(m, x20 + off_b);

    uint32_t p_off = m_ldp32(m, x19 + 0x20u);
    float off_x = m_ldf32(m, p_off + 0x00u);

    // Neighbor X (x21)
    uint32_t nx;
    if (off_x < 0.0f) {
        uint32_t t = gx - 1u;
        nx = t & ~(uint32_t)((int32_t)t >> 31);
    } else {
        uint32_t t   = gx + 1u;
        uint32_t max = gw - 1u;
        nx = ((int32_t)t >= (int32_t)max) ? max : t;
    }

    uint32_t x21 = 0u;
    if (gw > nx && m_ld32(m, x1 + 0x04u) > gz) {
        int32_t idx = (int32_t)(nx + gw * gz);
        x21 = (uint32_t)((int64_t)cells + (int64_t)idx * 0x3cLL);
    }
    if (x21 != 0u && m_ld8(m, x21 + 0x20u) != 0u && x21 != x20) {
        s9 = s9 + m_ldf32(m, x21 + off_a);
        s8 = s8 + m_ldf32(m, x21 + off_b);
    } else {
        x21 = x20;
    }

    // Neighbor Z (x22)
    float off_z = m_ldf32(m, p_off + 0x08u);
    uint32_t gh = m_ld32(m, x1 + 0x04u);
    uint32_t nz;
    if (off_z < 0.0f) {
        uint32_t t = gz - 1u;
        nz = t & ~(uint32_t)((int32_t)t >> 31);
    } else {
        uint32_t t   = gz + 1u;
        uint32_t max = gh - 1u;
        nz = ((int32_t)t >= (int32_t)max) ? max : t;
    }

    uint32_t x22 = 0u;
    if (gw > gx && gh > nz) {
        int32_t idx = (int32_t)(gx + nz * gw);
        x22 = (uint32_t)((int64_t)cells + (int64_t)idx * 0x3cLL);
    }
    if (x22 != 0u && m_ld8(m, x22 + 0x20u) != 0u && x22 != x20) {
        s9 = s9 + m_ldf32(m, x22 + off_a);
        s8 = s8 + m_ldf32(m, x22 + off_b);
    } else {
        x22 = x20;
    }

    // Diagonal neighbor XZ
    if (nx != gx && nz != gz) {
        int32_t idx_d = (int32_t)(nx + nz * gw);
        uint32_t diag = (uint32_t)((int64_t)cells + (int64_t)idx_d * 0x3cLL);
        if (m_ld8(m, diag + 0x20u) != 0u) {
            s9 = s9 + m_ldf32(m, diag + off_a);
            s8 = s8 + m_ldf32(m, diag + off_b);
        }
    }

    // Normalize (s9, s8)
    if (s9 != 0.0f || s8 != 0.0f) {
        float len2 = (s9 * s9) + (s8 * s8);
        float len  = arm_fsqrt_f32(c, len2);
        if (len > 0.0f) {
            float inv = 1.0f / len;
            s9 = s9 * inv;
            s8 = s8 * inv;
        }
    }

    // Bilinear interpolation (exact order & sign handling matching 0x0172c43c..0x0172c57c)
    uint32_t p_b2_2  = m_ldp32(m, x19 + 0x18u);
    uint32_t p_off_2 = m_ldp32(m, x19 + 0x20u);
    uint32_t p_b1_2  = m_ldp32(m, x19 + 0x10u);

    float tx_raw = m_ldf32(m, p_off_2 + 0x00u);
    float tx     = !(tx_raw >= 0.0f) ? arm_fneg_f32(tx_raw) : tx_raw;
    float tz_raw = m_ldf32(m, p_off_2 + 0x08u);
    float tz     = !(tz_raw >= 0.0f) ? arm_fneg_f32(tz_raw) : tz_raw;
    float t2     = tx + tx;

    uint32_t b1_2   = (uint32_t)m_ld8(m, p_b1_2);
    uint32_t b2_2   = (uint32_t)m_ld8(m, p_b2_2);
    uint32_t both_2 = ((b1_2 != 0u) ? 1u : 0u) & ((b2_2 != 0u) ? 1u : 0u);
    uint32_t oa2, ob2;
    if (both_2 != 0u) {
        oa2 = 0x24u;
        ob2 = 0x28u;
    } else if (b1_2 != 0u) {
        oa2 = 0x2cu;
        ob2 = 0x30u;
    } else {
        oa2 = 0x34u;
        ob2 = 0x38u;
    }

    float a20 = m_ldf32(m, x20 + oa2);
    float a21 = m_ldf32(m, x21 + oa2);
    float b20 = m_ldf32(m, x20 + ob2);
    float b21 = m_ldf32(m, x21 + ob2);
    float a22 = m_ldf32(m, x22 + oa2);
    float b22 = m_ldf32(m, x22 + ob2);

    float s3 = a20 + (tx * (a21 - a20));
    float s2 = b20 + (tx * (b21 - b20));
    float s5 = a22 + (t2 * (s9 - a22));
    float s4 = b22 + (t2 * (s8 - b22));

    float denom = 1.0f - tx;
    float r     = tz / denom;
    float out_x = s3 + (r * (s5 - s3));
    float out_z = s2 + (r * (s4 - s2));

    v_set32(&c->v[0], f32_to_u32(out_x));
    v_set32(&c->v[1], 0u);
    v_set32(&c->v[2], f32_to_u32(out_z));
}

// ============================================================================
// 2. 0x0295a910: g3d::SkeletalAnimObj per-bone Euler->basis blend (6.3% Airport PC)
// ============================================================================

void hle_game_0295a910(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    int32_t  w3  = (int32_t)c->x[3];
    float    w   = v_getf32(&c->v[0], 0);

    float ax = m_ldf32(m, x19 + 0x20u);
    float ay = m_ldf32(m, x19 + 0x24u);
    float az = m_ldf32(m, x19 + 0x28u);

    uint32_t half_round = m_ld32(m, m_ldp32(m, 0x043179e0u));
    float    float_pi   = m_ldf32(m, m_ldp32(m, 0x04317890u));
    float    scale      = (float)half_round / float_pi;
    float    k_frac     = m_ldf32(m, 0x039d5c7cu); // 2^-24
    uint32_t tbl        = m_ldp32(m, 0x043179e8u);

    // X angle sin/cos lookup + linear interpolation
    int64_t  ix0 = arm_fcvtzs_i64_f32(ax * scale);
    uint32_t e0  = tbl + (((uint32_t)((uint64_t)ix0 >> 24) & 0xffu) << 4);
    float    f0  = (float)((uint32_t)ix0 & 0xffffffu) * k_frac;
    float    sx  = m_ldf32(m, e0 + 0x0u) + (f0 * m_ldf32(m, e0 + 0x8u));
    float    cx  = m_ldf32(m, e0 + 0x4u) + (m_ldf32(m, e0 + 0xcu) * f0);

    // Y angle
    int64_t  ix1 = arm_fcvtzs_i64_f32(ay * scale);
    uint32_t e1  = tbl + (((uint32_t)((uint64_t)ix1 >> 24) & 0xffu) << 4);
    float    f1  = (float)((uint32_t)ix1 & 0xffffffu) * k_frac;
    float    sy  = m_ldf32(m, e1 + 0x0u) + (f1 * m_ldf32(m, e1 + 0x8u));
    float    cy  = m_ldf32(m, e1 + 0x4u) + (m_ldf32(m, e1 + 0xcu) * f1);

    // Z angle
    int64_t  ix2 = arm_fcvtzs_i64_f32(az * scale);
    uint32_t e2  = tbl + (((uint32_t)((uint64_t)ix2 >> 24) & 0xffu) << 4);
    float    f2  = (float)((uint32_t)ix2 & 0xffffffu) * k_frac;
    float    sz  = m_ldf32(m, e2 + 0x0u) + (f2 * m_ldf32(m, e2 + 0x8u));
    float    cz  = m_ldf32(m, e2 + 0x4u) + (m_ldf32(m, e2 + 0xcu) * f2);

    float s5    = cx * cy;
    float s3_t  = sx * sz;
    float s0_t  = cz * sx;
    float s16_t = s5 * sz;
    float v7_0  = sy * sz;
    float v1_0  = cz * sy;
    float s2_t  = cx * sz;
    float v7_2  = (cx * cz) + (cy * s3_t);
    float v7_1  = s16_t - s0_t;
    float v1_1  = (cz * s5) + s3_t;
    float v1_2  = (cy * s0_t) - s2_t;

    uint32_t dst = (uint32_t)((int64_t)x1 + (int64_t)w3 * 0x50LL);

    // Accumulate basis axes (dst + 0x20, dst + 0x30)
    m_stf32(m, dst + 0x20u, m_ldf32(m, dst + 0x20u) + (v7_0 * w));
    m_stf32(m, dst + 0x24u, m_ldf32(m, dst + 0x24u) + (v7_1 * w));
    m_stf32(m, dst + 0x28u, m_ldf32(m, dst + 0x28u) + (v7_2 * w));
    m_stf32(m, dst + 0x2cu, m_ldf32(m, dst + 0x2cu) + (0.0f * w));

    m_stf32(m, dst + 0x30u, m_ldf32(m, dst + 0x30u) + (v1_0 * w));
    m_stf32(m, dst + 0x34u, m_ldf32(m, dst + 0x34u) + (v1_1 * w));
    m_stf32(m, dst + 0x38u, m_ldf32(m, dst + 0x38u) + (v1_2 * w));
    m_stf32(m, dst + 0x3cu, m_ldf32(m, dst + 0x3cu) + (0.0f * w));

    if ((m_ld8(m, x0 + 0xcu) & 1u) == 0u) {
        // Additive scale blend
        m_stf32(m, dst + 0x00u, m_ldf32(m, dst + 0x00u) + (w * m_ldf32(m, x19 + 0x04u)));
        m_stf32(m, dst + 0x04u, m_ldf32(m, dst + 0x04u) + (w * m_ldf32(m, x19 + 0x08u)));
        m_stf32(m, dst + 0x08u, m_ldf32(m, dst + 0x08u) + (w * m_ldf32(m, x19 + 0x0cu)));
        m_stf32(m, dst + 0x0cu, m_ldf32(m, dst + 0x0cu) + (w * 0.0f));
    } else {
        // Multiplicative powf scale blend
        uint64_t powf_fn = m_ld64(m, 0x042cec00u);
        v_set32(&c->v[0], m_ld32(m, x19 + 0x04u));
        v_set32(&c->v[1], f32_to_u32(w));
        guest_call(c, powf_fn);
        float p0 = v_getf32(&c->v[0], 0);

        v_set32(&c->v[0], m_ld32(m, x19 + 0x08u));
        v_set32(&c->v[1], f32_to_u32(w));
        guest_call(c, powf_fn);
        float p1 = v_getf32(&c->v[0], 0);

        v_set32(&c->v[0], m_ld32(m, x19 + 0x0cu));
        v_set32(&c->v[1], f32_to_u32(w));
        guest_call(c, powf_fn);
        float p2 = v_getf32(&c->v[0], 0);

        float prev_w = m_ldf32(m, dst + 0x44u);
        float eps    = m_ldf32(m, 0x039d6404u);
        float cur0, cur1, cur2, cur3;
        if (arm_fabs_f32(prev_w) < eps) {
            cur0 = m_ldf32(m, 0x039d5270u);
            cur1 = m_ldf32(m, 0x039d5274u);
            cur2 = m_ldf32(m, 0x039d5278u);
            cur3 = m_ldf32(m, 0x039d527cu);
        } else {
            cur0 = m_ldf32(m, dst + 0x00u);
            cur1 = m_ldf32(m, dst + 0x04u);
            cur2 = m_ldf32(m, dst + 0x08u);
            cur3 = m_ldf32(m, dst + 0x0cu);
        }
        m_stf32(m, dst + 0x00u, p0 * cur0);
        m_stf32(m, dst + 0x04u, p1 * cur1);
        m_stf32(m, dst + 0x08u, p2 * cur2);
        m_stf32(m, dst + 0x0cu, 0.0f * cur3);
    }

    // Additive translation blend
    m_stf32(m, dst + 0x10u, m_ldf32(m, dst + 0x10u) + (w * m_ldf32(m, x19 + 0x10u)));
    m_stf32(m, dst + 0x14u, m_ldf32(m, dst + 0x14u) + (w * m_ldf32(m, x19 + 0x14u)));
    m_stf32(m, dst + 0x18u, m_ldf32(m, dst + 0x18u) + (w * m_ldf32(m, x19 + 0x18u)));
    m_stf32(m, dst + 0x1cu, m_ldf32(m, dst + 0x1cu) + (w * 0.0f));

    // Flags OR-NOT & weight sum
    float prev_w = m_ldf32(m, dst + 0x44u);
    m_st32(m, dst + 0x40u, m_ld32(m, dst + 0x40u) | ~m_ld32(m, x19));
    m_stf32(m, dst + 0x44u, prev_w + w);
}

#ifdef __WIIU__
// Wave W-D #3: 0-ULP Espresso PPC750CL Paired-Singles SIMD for 0x0295bf10.
// HARD INVARIANTS: GQR0 = 0 (never touched), ps1 strictly inside self-contained __asm__ blocks,
// <=12 early-clobber "=&f" FPRs, aligned(16) native-BE stack buffers, NEVER ps_res/ps_rsqrte.
// Dot4 & normalizations are STRICTLY UNFUSED (ps_mul/ps_muls* + ps_add + ps_sum0).
// Cross products match AArch64 `fmls` (`fmaf(-a, b, c)`) 0-ULP INCLUDING signed zero via
// `ps_neg` + `ps_madd` (avoiding PPC `ps_nmsub`'s post-negation `-0.0` hazard on exact cancel!).
typedef union __attribute__((aligned(16))) {
    float    f[4];
    uint32_t u[4];
} T8PsVec4;

static inline void t8_ps_stage_in4(const uint8_t *m, uint32_t va, T8PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

// Exact AArch64 pairwise dot4: ((v[2]^2 + v[0]^2) + (v[3]^2 + v[1]^2)) (2 FPRs, UNFUSED)
static inline float t8_ps_dot4(const T8PsVec4 *v) {
    T8PsVec4 out;
    double a0, a1;
    __asm__ volatile(
        "psq_l   %[a0], 0(%[v]),   0, 0\n\t"
        "psq_l   %[a1], 8(%[v]),   0, 0\n\t"
        "ps_mul  %[a0], %[a0], %[a0]\n\t"
        "ps_mul  %[a1], %[a1], %[a1]\n\t"
        "ps_add  %[a0], %[a1], %[a0]\n\t"
        "ps_sum0 %[a0], %[a0], %[a0], %[a0]\n\t"
        "psq_st  %[a0], 0(%[out]), 1, 0"
        : [a0] "=&f"(a0), [a1] "=&f"(a1), "=m"(out)
        : [v] "b"(v), [out] "b"(&out), "m"(*v));
    return out.f[0];
}

// Compute v7 = cross4(v2, v1) via exact fmaf(-a, b, c) (ps_neg + ps_madd) and pairwise sq7 = dot4(v7, v7)
// (10 early-clobber FPRs, zero spills).
static inline float t8_ps_cross_dot4(T8PsVec4 *out_v7, const T8PsVec4 *v2, const T8PsVec4 *v1) {
    T8PsVec4 sq_out;
    double a0, a1, b0, b1, p0, p1, n0, n1, s0, s1;
    __asm__ volatile(
        "psq_l      %[a0],  0(%[v1]),  0, 0\n\t"       // (v1_0, v1_1)
        "psq_l      %[a1],  8(%[v1]),  0, 0\n\t"       // (v1_2, v1_3)
        "psq_l      %[b0],  0(%[v2]),  0, 0\n\t"       // (v2_0, v2_1)
        "psq_l      %[b1],  8(%[v2]),  0, 0\n\t"       // (v2_2, v2_3)
        // Pair 0 (v7_0, v7_1): fmaf((-v2_2,-v2_0), (v1_1,v1_2), (v2_1,v2_2)*(v1_2,v1_0))
        "ps_merge10 %[p0],  %[b0], %[b1]\n\t"          // (v2_1, v2_2)
        "ps_merge00 %[s0],  %[a1], %[a0]\n\t"          // (v1_2, v1_0)
        "ps_mul     %[p0],  %[p0], %[s0]\n\t"          // (v2_1*v1_2, v2_2*v1_0)
        "ps_merge00 %[n0],  %[b1], %[b0]\n\t"          // (v2_2, v2_0)
        "ps_merge10 %[s0],  %[a0], %[a1]\n\t"          // (v1_1, v1_2)
        "ps_neg     %[n0],  %[n0]\n\t"                 // (-v2_2, -v2_0)
        "ps_madd    %[p0],  %[n0], %[s0], %[p0]\n\t"   // (v7_0, v7_1)
        // Pair 1 (v7_2, v7_3): fmaf((-v2_1,-v2_3), (v1_0,v1_3), (v2_0,v2_3)*(v1_1,v1_3))
        "ps_merge01 %[p1],  %[b0], %[b1]\n\t"          // (v2_0, v2_3)
        "ps_merge11 %[s1],  %[a0], %[a1]\n\t"          // (v1_1, v1_3)
        "ps_mul     %[p1],  %[p1], %[s1]\n\t"          // (v2_0*v1_1, v2_3*v1_3)
        "ps_merge11 %[n1],  %[b0], %[b1]\n\t"          // (v2_1, v2_3)
        "ps_merge01 %[s1],  %[a0], %[a1]\n\t"          // (v1_0, v1_3)
        "ps_neg     %[n1],  %[n1]\n\t"                 // (-v2_1, -v2_3)
        "ps_madd    %[p1],  %[n1], %[s1], %[p1]\n\t"   // (v7_2, v7_3)
        "psq_st     %[p0],  0(%[out]), 0, 0\n\t"
        "psq_st     %[p1],  8(%[out]), 0, 0\n\t"
        // Exact pairwise sq7 = ((v7_2^2 + v7_0^2) + (v7_3^2 + v7_1^2))
        "ps_mul     %[p0],  %[p0], %[p0]\n\t"
        "ps_mul     %[p1],  %[p1], %[p1]\n\t"
        "ps_add     %[p0],  %[p1], %[p0]\n\t"
        "ps_sum0    %[p0],  %[p0], %[p0], %[p0]\n\t"
        "psq_st     %[p0],  0(%[sq]),  1, 0"
        : [a0] "=&f"(a0), [a1] "=&f"(a1), [b0] "=&f"(b0), [b1] "=&f"(b1),
          [p0] "=&f"(p0), [p1] "=&f"(p1), [n0] "=&f"(n0), [n1] "=&f"(n1),
          [s0] "=&f"(s0), [s1] "=&f"(s1),
          "=m"(*out_v7), "=m"(sq_out)
        : [v1] "b"(v1), [v2] "b"(v2), [out] "b"(out_v7), [sq] "b"(&sq_out),
          "m"(*v1), "m"(*v2));
    return sq_out.f[0];
}

// Normalize u1 = v1 * inv1 (out[1]), u0 = v7 * inv7 (out[2]) via ps_muls0/ps_muls1,
// then compute u4 = cross(u1, u0) (out[0]) via exact ps_neg + ps_madd (10 early-clobber FPRs).
static inline void t8_ps_norm_and_cross(T8PsVec4 out[3], const T8PsVec4 *v1,
                                        const T8PsVec4 *v7, const T8PsVec4 *invs) {
    double a0, a1, b0, b1, p0, p1, n0, n1, s0, s1;
    __asm__ volatile(
        "psq_l      %[p0],   0(%[invs]), 0, 0\n\t"     // (inv1, inv7)
        "psq_l      %[a0],   0(%[v1]),   0, 0\n\t"
        "psq_l      %[a1],   8(%[v1]),   0, 0\n\t"
        "psq_l      %[b0],   0(%[v7]),   0, 0\n\t"
        "psq_l      %[b1],   8(%[v7]),   0, 0\n\t"
        "ps_muls0   %[a0],  %[a0], %[p0]\n\t"          // (u1_0, u1_1)
        "ps_muls0   %[a1],  %[a1], %[p0]\n\t"          // (u1_2, u1_3)
        "ps_muls1   %[b0],  %[b0], %[p0]\n\t"          // (u0_0, u0_1)
        "ps_muls1   %[b1],  %[b1], %[p0]\n\t"          // (u0_2, u0_3)
        "psq_st     %[a0],  16(%[out]),  0, 0\n\t"
        "psq_st     %[a1],  24(%[out]),  0, 0\n\t"
        "psq_st     %[b0],  32(%[out]),  0, 0\n\t"
        "psq_st     %[b1],  40(%[out]),  0, 0\n\t"
        // u4 = cross(u1, u0):
        // (u4_0, u4_1) = fmaf((-u1_2,-u1_0), (u0_1,u0_2), (u1_1,u1_2)*(u0_2,u0_0))
        "ps_merge10 %[p0],  %[a0], %[a1]\n\t"          // (u1_1, u1_2)
        "ps_merge00 %[s0],  %[b1], %[b0]\n\t"          // (u0_2, u0_0)
        "ps_mul     %[p0],  %[p0], %[s0]\n\t"          // (u1_1*u0_2, u1_2*u0_0)
        "ps_merge00 %[n0],  %[a1], %[a0]\n\t"          // (u1_2, u1_0)
        "ps_merge10 %[s0],  %[b0], %[b1]\n\t"          // (u0_1, u0_2)
        "ps_neg     %[n0],  %[n0]\n\t"                 // (-u1_2, -u1_0)
        "ps_madd    %[p0],  %[n0], %[s0], %[p0]\n\t"   // (u4_0, u4_1)
        // (u4_2, u4_3) = fmaf((-u1_1,-u1_3), (u0_0,u0_3), (u1_0,u1_3)*(u0_1,u0_3))
        "ps_merge01 %[p1],  %[a0], %[a1]\n\t"          // (u1_0, u1_3)
        "ps_merge11 %[s1],  %[b0], %[b1]\n\t"          // (u0_1, u0_3)
        "ps_mul     %[p1],  %[p1], %[s1]\n\t"          // (u1_0*u0_1, u1_3*u0_3)
        "ps_merge11 %[n1],  %[a0], %[a1]\n\t"          // (u1_1, u1_3)
        "ps_merge01 %[s1],  %[b0], %[b1]\n\t"          // (u0_0, u0_3)
        "ps_neg     %[n1],  %[n1]\n\t"                 // (-u1_1, -u1_3)
        "ps_madd    %[p1],  %[n1], %[s1], %[p1]\n\t"   // (u4_2, u4_3)
        "psq_st     %[p0],   0(%[out]),  0, 0\n\t"
        "psq_st     %[p1],   8(%[out]),  0, 0"
        : [a0] "=&f"(a0), [a1] "=&f"(a1), [b0] "=&f"(b0), [b1] "=&f"(b1),
          [p0] "=&f"(p0), [p1] "=&f"(p1), [n0] "=&f"(n0), [n1] "=&f"(n1),
          [s0] "=&f"(s0), [s1] "=&f"(s1),
          "=m"(*(T8PsVec4 (*)[3])out)
        : [v1] "b"(v1), [v7] "b"(v7), [invs] "b"(invs), [out] "b"(out),
          "m"(*v1), "m"(*v7), "m"(*invs));
}
#endif

// ============================================================================
// 3. 0x0295bf10: g3d::SkeletalAnimObj bone basis cross-product orthonormalizer
//    (2.3% Airport PC, pure leaf — eliminates ~40 sv_tbl calls per bone!)
// ============================================================================

void hle_game_0295bf10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t cnt = m_ld16(m, x19 + 0x0au);
    if (cnt == 0u) return;

    uint32_t src = m_ldp32(m, x19);
    uint32_t dst = m_ldp32(m, (uint32_t)c->x[1] + 0x18u) + 0x50u;
    float    eps = m_ldf32(m, 0x039d6404u);

    for (uint32_t i = 0u; i < cnt; i++, src += 0x50u, dst += 0x60u) {
        float w = m_ldf32(m, src + 0x44u);
        if (arm_fabs_f32(w) < eps) continue;

        // Copy inverted flag bits [27:23]
        uint32_t sf = m_ld32(m, src + 0x40u);
        uint32_t df = m_ld32(m, dst - 0x50u);
        df = ((df & ~0x0f800000u) | (sf & 0x0f800000u)) ^ 0x0f800000u;
        m_st32(m, dst - 0x50u, df);

        // Copy scale (16B) and translation (16B)
        m_st64(m, dst - 0x38u, m_ld64(m, src + 0x08u));
        m_st64(m, dst - 0x40u, m_ld64(m, src + 0x00u));
        m_st32(m, dst + 0x00u, m_ld32(m, src + 0x10u));
        m_st32(m, dst + 0x04u, m_ld32(m, src + 0x14u));
        m_st32(m, dst + 0x08u, m_ld32(m, src + 0x18u));
        m_st32(m, dst + 0x0cu, m_ld32(m, src + 0x1cu));

#ifdef __WIIU__
        T8PsVec4 v1, v2, v7, invs, out[3];
        t8_ps_stage_in4(m, src + 0x30u, &v1);
        float sq1 = t8_ps_dot4(&v1);
        if (sq1 == 0.0f) continue;

        t8_ps_stage_in4(m, src + 0x20u, &v2);
        float sq7 = t8_ps_cross_dot4(&v7, &v2, &v1);
        if (sq7 == 0.0f) continue;

        float l1   = arm_fsqrt_f32(c, sq1);
        float l7   = arm_fsqrt_f32(c, sq7);
        invs.f[0]  = 1.0f / l1;
        invs.f[1]  = 1.0f / l7;
        invs.u[2]  = 0u;
        invs.u[3]  = 0u;

        t8_ps_norm_and_cross(out, &v1, &v7, &invs);

        // Store 4 columns (each with lane3 = 0): out[0]=u4, out[1]=u1, out[2]=u0
        m_st32(m, dst - 0x30u, out[0].u[0]);
        m_st32(m, dst - 0x2cu, out[1].u[0]);
        m_st32(m, dst - 0x28u, out[2].u[0]);
        m_st32(m, dst - 0x24u, 0u);

        m_st32(m, dst - 0x20u, out[0].u[1]);
        m_st32(m, dst - 0x1cu, out[1].u[1]);
        m_st32(m, dst - 0x18u, out[2].u[1]);
        m_st32(m, dst - 0x14u, 0u);

        m_st32(m, dst - 0x10u, out[0].u[2]);
        m_st32(m, dst - 0x0cu, out[1].u[2]);
        m_st32(m, dst - 0x08u, out[2].u[2]);
        m_st32(m, dst - 0x04u, 0u);
#else
        // Load v1 from src + 0x30 and compute exact pairwise dot(v1, v1)
        float v1_0 = m_ldf32(m, src + 0x30u);
        float v1_1 = m_ldf32(m, src + 0x34u);
        float v1_2 = m_ldf32(m, src + 0x38u);
        float v1_3 = m_ldf32(m, src + 0x3cu);
        float sq1  = ((v1_2 * v1_2) + (v1_0 * v1_0)) + ((v1_3 * v1_3) + (v1_1 * v1_1));
        if (sq1 == 0.0f) continue;

        // Load v2 from src + 0x20 and compute v7 = cross(v2, v1) via exact fmaf
        float v2_0 = m_ldf32(m, src + 0x20u);
        float v2_1 = m_ldf32(m, src + 0x24u);
        float v2_2 = m_ldf32(m, src + 0x28u);
        float v2_3 = m_ldf32(m, src + 0x2cu);

        float v7_0 = fmaf(-v2_2, v1_1, v2_1 * v1_2);
        float v7_1 = fmaf(-v2_0, v1_2, v2_2 * v1_0);
        float v7_2 = fmaf(-v2_1, v1_0, v2_0 * v1_1);
        float v7_3 = fmaf(-v2_3, v1_3, v2_3 * v1_3);

        float sq7 = ((v7_2 * v7_2) + (v7_0 * v7_0)) + ((v7_3 * v7_3) + (v7_1 * v7_1));
        if (sq7 == 0.0f) continue;

        float l1   = arm_fsqrt_f32(c, sq1);
        float l7   = arm_fsqrt_f32(c, sq7);
        float inv1 = 1.0f / l1;
        float inv7 = 1.0f / l7;

        float u1_0 = v1_0 * inv1, u1_1 = v1_1 * inv1, u1_2 = v1_2 * inv1, u1_3 = v1_3 * inv1;
        float u0_0 = v7_0 * inv7, u0_1 = v7_1 * inv7, u0_2 = v7_2 * inv7, u0_3 = v7_3 * inv7;

        float u4_0 = fmaf(-u1_2, u0_1, u1_1 * u0_2);
        float u4_1 = fmaf(-u1_0, u0_2, u1_2 * u0_0);
        float u4_2 = fmaf(-u1_1, u0_0, u1_0 * u0_1);
        (void)u1_3;
        (void)u0_3;

        // Store 4 columns (each with lane3 = 0)
        m_stf32(m, dst - 0x30u, u4_0);
        m_stf32(m, dst - 0x2cu, u1_0);
        m_stf32(m, dst - 0x28u, u0_0);
        m_st32(m,  dst - 0x24u, 0u);

        m_stf32(m, dst - 0x20u, u4_1);
        m_stf32(m, dst - 0x1cu, u1_1);
        m_stf32(m, dst - 0x18u, u0_1);
        m_st32(m,  dst - 0x14u, 0u);

        m_stf32(m, dst - 0x10u, u4_2);
        m_stf32(m, dst - 0x0cu, u1_2);
        m_stf32(m, dst - 0x08u, u0_2);
        m_st32(m,  dst - 0x04u, 0u);
#endif

        // Lane 3 of translation at dst + 0x0c is cleared to 0
        m_st32(m,  dst + 0x0cu, 0u);

        // Reload count per loop iteration (exact match to ldrh w8, [x19, #0xa])
        cnt = m_ld16(m, x19 + 0x0au);
    }
}

// ============================================================================
// 4. 0x0294ef60: g3d::AnimCurve keyframe U8 table search (3.7% Airport PC, pure leaf)
// ============================================================================

void hle_game_0294ef60(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    uint32_t key  = (uint32_t)arm_fcvtzs_i32_f32(v_getf32(&c->v[0], 0));
    uint32_t arr  = m_ldp32(m, x0);
    uint32_t cnt  = m_ld16(m, x0 + 0x12u);
    uint32_t last = (uint32_t)m_ld8(m, arr + cnt - 1u);

    if (last <= key) {
        uint32_t idx = (cnt - 1u) & 0xffffu;
        m_st32(m, x1 + 8u, idx);
        float f0 = (float)(uint32_t)m_ld8(m, arr + idx);
        m_stf32(m, x1 + 0u, f0);
        m_stf32(m, x1 + 4u, f0 + 1.0f);
        return;
    }

    int32_t  idx = (int32_t)m_ld32(m, x1 + 8u);
    uint32_t cur = (uint32_t)m_ld8(m, arr + (uint32_t)idx);
    if (cur <= key) {
        int32_t p = idx + 1;
        do {
            cur = (uint32_t)m_ld8(m, arr + (uint32_t)p);
            p++;
        } while (cur <= key);
        idx = p - 2;
    } else {
        do {
            cur = (uint32_t)m_ld8(m, arr + (uint32_t)(idx - 1));
            idx--;
        } while (cur > key);
    }

    m_st32(m, x1 + 8u, (uint32_t)idx);
    m_stf32(m, x1 + 0u, (float)(uint32_t)m_ld8(m, arr + (uint32_t)idx));
    m_stf32(m, x1 + 4u, (float)(uint32_t)m_ld8(m, arr + (uint32_t)(idx + 1)));
}

// ============================================================================
// 5. 0x02ad9910: 2-slot RTTI isDerivedFrom check (2.9% Airport PC)
// ============================================================================

void hle_game_02ad9910(Cpu *c) {
    uint64_t target = c->x[1];
    t8_rtti_ensure_init(c, 0x042e8440u, 0x042e8448u, 0x042e8450u);
    if (target == m_ld64(c->mem, 0x042e8448u)) {
        c->x[0] = 1ull;
        return;
    }
    t8_rtti_ensure_init(c, 0x042e7030u, 0x042e7038u, 0x042d0520u);
    c->x[0] = (target == m_ld64(c->mem, 0x042e7038u)) ? 1ull : 0ull;
}

// ============================================================================
// 6. 0x0295d330: g3d::ModelObj member-fn-ptr dispatch + dirty flag (2.3% Airport self)
// ============================================================================

void hle_game_0295d330(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t flg = m_ld32(m, x19 + 0x0cu);
    uint32_t idx = (flg & 3u) | ((flg >> 2) & 1u);
    uint32_t ent = m_ldp32(m, 0x04318fb8u) + (idx << 4);
    uint64_t fn  = m_ld64(m, ent);
    int64_t  adj = (int64_t)m_ld64(m, ent + 8u) >> 1;

    c->x[0] = (uint64_t)((int64_t)c->x[0] + adj);
    guest_call(c, fn);

    m_st32(m, x19 + 0x0cu, m_ld32(m, x19 + 0x0cu) | 4u);
}

// ============================================================================
// 7. 0x010d3d80: Atomic fetch-add thread barrier/latch (2.2-3.5% all threads)
// ============================================================================

void hle_game_010d3d80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t old = m_atomic_fetch_add32(c, x19, 1u);
    int32_t  lim = (int32_t)(m_ld32(m, x19 + 0x38u) - 1u);

    if ((int32_t)old < lim) {
        c->x[0] = (uint64_t)(x19 + 8u);
        guest_call(c, 0x029a27d0ull);
        c->x[0] = 0ull;
        return;
    }

    uint64_t cb = m_ld64(m, x19 + 0x40u);
    if (cb != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)cb));
        c->x[0] = cb;
        c->x[1] = (uint64_t)x19;
        guest_call(c, fn);
    }
    c->x[0] = (uint64_t)(x19 + 8u);
    guest_call(c, 0x029a2810ull);
    c->x[0] = 1ull;
}

// ============================================================================
// 8. 0x0176c7a0: Intrusive list walk + RTTI + vtable[+0xe0] (1.5% Airport self)
// ============================================================================

void hle_game_0176c7a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint64_t x19 = c->x[2];

    uint32_t head = x0 + 0x10u;
    uint32_t cur  = m_ldp32(m, x0 + 0x18u);
    if (cur == head) return;

    uint32_t guard_va = m_ldp32(m, 0x042e6ff8u);
    uint64_t type_va  = m_ld64(m, 0x042e7000u);
    uint64_t vt_init  = m_ld64(m, 0x042e7008u) + 0x10ull;

    do {
        uint64_t elem = m_ld64(m, cur + 0x10u);
        if (__builtin_expect((m_lda8(c, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            guest_call(c, 0x0320e3e0ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, (uint32_t)type_va, vt_init);
                c->x[0] = (uint64_t)guard_va;
                guest_call(c, 0x0320e3f0ull);
            }
        }
        if (elem != 0ull) {
            uint32_t e32  = (uint32_t)elem;
            uint64_t fn0  = m_ld64(m, m_ldp32(m, e32));
            c->x[0] = elem;
            c->x[1] = type_va;
            guest_call(c, fn0);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t fne0 = m_ld64(m, m_ldp32(m, e32) + 0xe0u);
                c->x[0] = elem;
                c->x[1] = (uint64_t)w20;
                c->x[2] = x19;
                guest_call(c, fne0);
            }
        }
        cur = m_ldp32(m, cur + 8u);
    } while (cur != head);
}

// ============================================================================
// 9. 0x02f57270: Phive bone Mat44->Quat+Pos (+ inlined 0x02a3bbb0, 2.7% Airport self)
// ============================================================================

// Inlined 0x02a3bbb0 (sead::Quatf::makeFromMatrix): 3x4 row-major -> (qx, qy, qz, qw)
static inline void helper_02a3bbb0_mat34_to_quat(Cpu *c, const float m34[12], float q[4]) {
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

void hle_game_02f57270(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

    uint32_t lst  = m_ldp32(m, m_ldp32(m, x21 + 0x28u) + 0x38u);
    int32_t  sidx = (int32_t)(int16_t)m_ld16(m, x21 + 0x30u);
    uint32_t slot = m_ldp32(m, (uint32_t)((int64_t)lst + ((int64_t)sidx << 3)));
    uint64_t x22  = m_ld64(m, slot);

    t8_rtti_ensure_init(c, 0x042e8440u, 0x042e8448u, 0x042e8450u);

    uint32_t x22_32 = (uint32_t)x22;
    uint64_t vfn    = m_ld64(m, m_ldp32(m, x22_32));
    c->x[0] = x22;
    c->x[1] = m_ld64(m, 0x042e8448u);
    guest_call(c, vfn);

    uint32_t obj  = ((c->x[0] & 1ull) != 0ull) ? x22_32 : 0u;
    uint32_t skel = m_ldp32(m, obj + 0x110u);

    uint32_t cnt   = m_ld32(m, x21 + 0x08u);
    uint32_t iarr  = m_ldp32(m, x21 + 0x10u);
    int32_t  sel   = (cnt > w20) ? (int32_t)w20 : 0;
    int32_t  bidx  = (int32_t)(int16_t)m_ld16(m, (uint32_t)((int64_t)iarr + ((int64_t)sel << 1)));
    uint32_t bones = m_ldp32(m, skel + 0x18u);
    uint32_t bmtx  = (uint32_t)((int64_t)bones + (int64_t)bidx * 0x60LL) + 0x20u;

    // Transpose 4x4 column-major (bmtx) -> 3x4 row-major (m34)
    float m34[12];
    m34[0] = m_ldf32(m, bmtx + 0x00u); m34[1] = m_ldf32(m, bmtx + 0x10u); m34[2]  = m_ldf32(m, bmtx + 0x20u); m34[3]  = m_ldf32(m, bmtx + 0x30u);
    m34[4] = m_ldf32(m, bmtx + 0x04u); m34[5] = m_ldf32(m, bmtx + 0x14u); m34[6]  = m_ldf32(m, bmtx + 0x24u); m34[7]  = m_ldf32(m, bmtx + 0x34u);
    m34[8] = m_ldf32(m, bmtx + 0x08u); m34[9] = m_ldf32(m, bmtx + 0x18u); m34[10] = m_ldf32(m, bmtx + 0x28u); m34[11] = m_ldf32(m, bmtx + 0x38u);

    float q[4];
    helper_02a3bbb0_mat34_to_quat(c, m34, q);

    m_stf32(m, x19 + 0x00u, q[0]);
    m_stf32(m, x19 + 0x04u, q[1]);
    m_stf32(m, x19 + 0x08u, q[2]);
    m_stf32(m, x19 + 0x0cu, q[3]);
    m_st32(m,  x19 + 0x10u, m_ld32(m, bmtx + 0x30u));
    m_st32(m,  x19 + 0x14u, m_ld32(m, bmtx + 0x34u));
    m_st32(m,  x19 + 0x18u, m_ld32(m, bmtx + 0x38u));
}

// ============================================================================
// 10. 0x02f57750: Phive skeleton pose sync loop (1.3% Airport self)
// ============================================================================

void hle_game_02f57750(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 8u);
    int32_t  cnt = (int32_t)m_ld32(m, x20 + 8u);
    if (cnt < 1) return;

    for (int32_t i = 0; i < cnt; i++) {
        uint32_t dst = (i == 0) ? x20 : m_ldp32(m, x19 + 8u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(uint32_t)i;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02f577f0(c);
#else
        guest_call(c, 0x02f577f0ull);
#endif
        uint64_t pose = c->x[0];
        c->x[0] = (uint64_t)dst;
        c->x[1] = pose;
        c->x[2] = (uint64_t)(uint32_t)i;
        c->x[3] = 1ull;
        c->x[4] = 1ull;
        guest_call(c, 0x02f56d70ull);
    }
}

// ============================================================================
// 11. 0x01172b00: Terrain triangle plane builder (1.4% Island & Airport self)
//     Inlines 0x0101a350 & 0x0101aaf0 -> 100% PURE LEAF!
// ============================================================================

static inline void helper_compute_tri_plane(Cpu *c,
                                            float v0x, float v0y, float v0z,
                                            float v1x, float v1y, float v1z,
                                            float v2x, float v2y, float v2z,
                                            float out_plane[4]) {
    float e1x = v1x - v0x;
    float e1y = v1y - v0y;
    float e1z = v1z - v0z;
    float e2x = v2x - v0x;
    float e2y = v2y - v0y;
    float e2z = v2z - v0z;

    float nx = (e1y * e2z) - (e1z * e2y);
    float ny = (e1z * e2x) - (e1x * e2z);
    float nz = (e1x * e2y) - (e1y * e2x);

    float len2 = (nz * nz) + ((nx * nx) + (ny * ny));
    float len  = arm_fsqrt_f32(c, len2);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        nx = inv * nx;
        ny = inv * ny;
        nz = inv * nz;
    }

    float d = arm_fneg_f32(((nx * v0x) + (ny * v0y)) + (nz * v0z));
    out_plane[0] = nx;
    out_plane[1] = ny;
    out_plane[2] = nz;
    out_plane[3] = d;
}

void hle_game_01172b00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];

    m_st64(m, x19 + 0x00u, m_ld64(m, 0x042d1408u) + 0x10ull);

    uint32_t v0_0 = m_ld32(m, x22 + 0u), v0_1 = m_ld32(m, x22 + 4u), v0_2 = m_ld32(m, x22 + 8u);
    uint32_t v1_0 = m_ld32(m, x21 + 0u), v1_1 = m_ld32(m, x21 + 4u), v1_2 = m_ld32(m, x21 + 8u);
    uint32_t v2_0 = m_ld32(m, x20 + 0u), v2_1 = m_ld32(m, x20 + 4u), v2_2 = m_ld32(m, x20 + 8u);

    m_st32(m, x19 + 0x08u, v0_0); m_st32(m, x19 + 0x0cu, v0_1); m_st32(m, x19 + 0x10u, v0_2);
    m_st32(m, x19 + 0x14u, v1_0); m_st32(m, x19 + 0x18u, v1_1); m_st32(m, x19 + 0x1cu, v1_2);
    m_st32(m, x19 + 0x20u, v2_0); m_st32(m, x19 + 0x24u, v2_1); m_st32(m, x19 + 0x28u, v2_2);

    // Inlined 0x0101a350(x19 + 0x30): write Plane vtable
    m_st64(m, x19 + 0x30u, m_ld64(m, 0x042d13d0u) + 0x10ull);

    float pl[4];
    helper_compute_tri_plane(c,
                             u32_to_f32(v0_0), u32_to_f32(v0_1), u32_to_f32(v0_2),
                             u32_to_f32(v1_0), u32_to_f32(v1_1), u32_to_f32(v1_2),
                             u32_to_f32(v2_0), u32_to_f32(v2_1), u32_to_f32(v2_2),
                             pl);

    m_stf32(m, x19 + 0x38u, pl[0]);
    m_stf32(m, x19 + 0x3cu, pl[1]);
    m_stf32(m, x19 + 0x40u, pl[2]);
    m_stf32(m, x19 + 0x44u, pl[3]);
}

// ============================================================================
// 12. 0x01172740: Terrain height & material query (1.2% Island & Airport self)
//     Inlines 0x0152b280, 0x0152b4c0, 0x01172b00, 0x0101a480, 0x0101adc0!
// ============================================================================

// Exact inlined 0x0101a480: evaluate plane height y at (px, 0, pz)
static inline float helper_0101a480_plane_eval_y(const uint8_t *m, const float pl[4], float px, float pz) {
    float eps_hi = m_ldf32(m, 0x039d6484u); // +1.1920929e-7f
    float eps_lo = m_ldf32(m, 0x039d6400u); // -1.1920929e-7f
    float nx = pl[0], ny = pl[1], nz = pl[2], d = pl[3];

    // b.hi is !(a <= b) when ordered, or unordered (NaN) -> exact: (a > b || isnan(a) || isnan(b))
    // b.lt is (a < b) (ordered)
    if (!(nx > eps_hi || isnan(nx)) && !(nx < eps_lo) &&
        !(nz > eps_hi || isnan(nz)) && !(nz < eps_lo)) {
        return arm_fneg_f32(d);
    }
    if (!(ny > eps_hi || isnan(ny)) && !(ny < eps_lo)) {
        return 0.0f;
    }
    float num = d + ((nx * px) + (nz * pz));
    return arm_fneg_f32(num / ny);
}

void hle_game_01172740(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];

    float px = m_ldf32(m, x22 + 0x0u);
    float pz = m_ldf32(m, x22 + 0x8u);

    // Inlined 0x0152b280: world -> 5-unit grid coord
    int32_t gx = arm_fcvtzs_i32_f32((float)arm_fcvtzs_i32_f32(px) / 5.0f) - ((px < 0.0f) ? 1 : 0);
    int32_t gz = arm_fcvtzs_i32_f32((float)arm_fcvtzs_i32_f32(pz) / 5.0f) - ((pz < 0.0f) ? 1 : 0);

    uint32_t gw = m_ld32(m, x20 + 0x30u);
    uint32_t gh = m_ld32(m, x20 + 0x34u);
    if (gx < 0 || gz < 0 || gw <= (uint32_t)gx || gh <= (uint32_t)gz) {
        guest_call(c, 0x0118ba40ull);
        float out = ((c->x[0] & 1ull) != 0ull) ? 0.0f : m_ldf32(m, m_ldp32(m, 0x042d7198u));
        v_set32(&c->v[0], f32_to_u32(out));
        return;
    }

    // Inlined 0x0152b4c0: grid -> world corner (gx*5, gz*5)
    float dx = px - ((float)gx * 5.0f);
    float dz = pz - ((float)gz * 5.0f);

    float cell_sz = m_ldf32(m, x20 + 0x20u);
    float cell_h  = m_ldf32(m, x20 + 0x24u);
    float s1      = (dx + dz) - cell_sz;
    float s2      = dz - dx;

    // Quadrant: 0=(s2<0,s1<0), 1=(s2>=0,s1<0), 2=(s2<0,s1>=0), 3=(s2>=0,s1>=0)
    uint32_t quad = ((!(s2 < 0.0f)) ? 1u : 0u) | ((!(s1 < 0.0f)) ? 2u : 0u);
    static const uint8_t q_mat_off[4] = { 0x30u, 0x31u, 0x33u, 0x32u };
    static const uint8_t q_tri_off[4] = { 0x00u, 0x0cu, 0x24u, 0x18u };

    uint32_t idx   = (uint32_t)gx + gw * (uint32_t)gz;
    uint32_t ov_p  = m_ldp32(m, x20 + 0x58u);
    uint32_t cell  = 0u;
    uint32_t mat   = 0u;
    int      use_ov = 0;

    if (ov_p != 0u && m_ld32(m, x20 + 0x50u) > idx) {
        uint32_t ov_cell = (uint32_t)((int64_t)ov_p + (int64_t)(int32_t)idx * 0x34LL);
        uint32_t ov_mat  = (uint32_t)m_ld8(m, ov_cell + q_mat_off[quad]);
        if (ov_mat != 7u && (w21 & 1u) == 0u) {
            cell   = ov_cell + q_tri_off[quad];
            mat    = ov_mat;
            use_ov = 1;
        }
    }
    if (!use_ov) {
        uint32_t base_p = m_ldp32(m, x20 + 0x48u);
        uint32_t b_cell = (uint32_t)((int64_t)base_p + (int64_t)(int32_t)idx * 0x34LL);
        mat  = (uint32_t)m_ld8(m, b_cell + q_mat_off[quad]);
        cell = b_cell + q_tri_off[quad];
    }

    uint32_t uy0 = m_ld32(m, cell + 0x0u);
    uint32_t uy1 = m_ld32(m, cell + 0x4u);
    uint32_t uy2 = m_ld32(m, cell + 0x8u);

    float h;
    if (__builtin_expect(uy0 == uy1 && uy1 == uy2 &&
                         ((uy0 & 0x7f800000u) < 0x7f800000u) &&
                         cell_sz == 5.0f && cell_h == 2.5f, 1)) {
        // Exact flat-tile fast path (~95% of island tiles): 0 sqrtf, 0 fdiv!
        // For cell_sz=5.0f, cell_h=2.5f, e1y=e2y=0 => nx=nz=0, ny=12.5f,
        // (1.0f/12.5f)*12.5f == 1.0f bit-exactly, d = -(0 + y0 + 0),
        // and plane_eval_y returns -d == (y0 == -0.0f ? +0.0f : y0).
        h = (uy0 == 0x80000000u) ? 0.0f : u32_to_f32(uy0);
    } else {
        float y0 = u32_to_f32(uy0);
        float y1 = u32_to_f32(uy1);
        float y2 = u32_to_f32(uy2);

        float v1x, v1z, v2x, v2z;
        if (quad == 0u) {
            v1x = cell_sz; v1z = 0.0f;    v2x = 0.0f;    v2z = 0.0f;
        } else if (quad == 1u) {
            v1x = 0.0f;    v1z = 0.0f;    v2x = 0.0f;    v2z = cell_sz;
        } else if (quad == 2u) {
            v1x = cell_sz; v1z = cell_sz; v2x = cell_sz; v2z = 0.0f;
        } else {
            v1x = 0.0f;    v1z = cell_sz; v2x = cell_sz; v2z = cell_sz;
        }

        float pl[4];
        helper_compute_tri_plane(c, cell_h, y0, cell_h, v1x, y1, v1z, v2x, y2, v2z, pl);
        h = helper_0101a480_plane_eval_y(m, pl, dx, dz);
    }

    m_st32(m, x19, mat);
    v_set32(&c->v[0], f32_to_u32(h));
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t8_table[] = {
    { 0x0172c120u, hle_game_0172c120, "game_0172c120" },
    { 0x0295a910u, hle_game_0295a910, "game_0295a910" },
    { 0x0295bf10u, hle_game_0295bf10, "game_0295bf10" },
    { 0x0294ef60u, hle_game_0294ef60, "game_0294ef60" },
    { 0x02ad9910u, hle_game_02ad9910, "game_02ad9910" },
    { 0x0295d330u, hle_game_0295d330, "game_0295d330" },
    { 0x010d3d80u, hle_game_010d3d80, "game_010d3d80" },
    { 0x0176c7a0u, hle_game_0176c7a0, "game_0176c7a0" },
    { 0x02f57270u, hle_game_02f57270, "game_02f57270" },
    { 0x02f57750u, hle_game_02f57750, "game_02f57750" },
    { 0x01172b00u, hle_game_01172b00, "game_01172b00" },
    { 0x01172740u, hle_game_01172740, "game_01172740" },
};

const GameHotHleEntry *game_hot_hle_t8_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t8_table) / sizeof(g_game_hot_hle_t8_table[0]));
    }
    return g_game_hot_hle_t8_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t8_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t8_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
