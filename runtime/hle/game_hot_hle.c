// Native C HLE implementations of Tier-1 ACNH v1.0.0 gameplay hotspots.
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact;
// ARM64 fmla instructions explicitly use fmaf().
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

static inline float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static inline uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
static inline int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 ASR w, w, w (shift amount masked by 31, arithmetic shift right)
static inline int32_t arm_asr32(int32_t v, uint32_t sh) {
    uint32_t s = sh & 31u;
    if (s == 0u) return v;
    if (v < 0) return (int32_t)(~((~(uint32_t)v) >> s));
    return (int32_t)((uint32_t)v >> s);
}

// Exact AArch64 FMAX (propagates NaN, +0.0 > -0.0)
static inline float arm_fmax_f32(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a > b) return a;
    if (b > a) return b;
    return (f32_to_u32(a) == 0u) ? a : b;
}

static inline void copy_u32s(uint8_t *m, uint32_t dst, uint32_t src, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        m_st32(m, dst + (i << 2), m_ld32(m, src + (i << 2)));
    }
}

// ============================================================================
// Cluster 1: 0x02ad53c0 (12 insns, pure leaf)
// ============================================================================

ACNH_HOT void hle_game_02ad53c0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    int32_t  w1 = (int32_t)c->x[1];
    int32_t  w2 = (int32_t)c->x[2];
    uint64_t x3 = c->x[3];
    uint32_t w4 = (uint32_t)c->x[4];

    uint32_t addr = x0 + (uint32_t)(w1 * 0x5f0) + (uint32_t)(w2 << 3) + 0x4c0u;
    m_st64(m, addr, x3);
    m_st32(m, x0 + 0x14e4u, m_ld32(m, x0 + 0x14e4u) | w4);
    m_st32(m, x0 + 0x14ecu, m_ld32(m, x0 + 0x14ecu) | w4);
}

// ============================================================================
// Cluster 2: 0x0171d710 + 0x015680b0 + 0x01713e20
// ============================================================================

static inline uint32_t helper_0171d710(const uint8_t *m) {
    uint32_t got = m_ldp32(m, 0x042d0780u);
    uint32_t p   = m_ldp32(m, got);
    if (!p) return 0u;
    p = m_ldp32(m, p + 0x50u);
    if (!p) return 0u;
    // Local idx is always 0 (< 2): base + 0x38 + 0*0x348 + 0xe0 = base + 0x118
    p = m_ldp32(m, p + 0x118u);
    if (!p) return 0u;
    return (m_ld8(m, p + 0xe0bu) == 0u) ? 1u : 0u;
}

ACNH_HOT void hle_game_0171d710(Cpu *c) {
    c->x[0] = (uint64_t)helper_0171d710(c->mem);
}

static inline int32_t half_floor_arm64(int32_t raw) {
    float s0 = (float)raw * 0.5f;
    int32_t w8 = arm_fcvtzs_f32(s0);
    float s3 = (float)w8;
    uint32_t adj = ((s0 != s3) && (s0 < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)w8 - adj);
}

ACNH_HOT void hle_game_015680b0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    m_st64(m, x0 + 8u, 0ull);
    uint64_t vtbl = m_ld64(m, 0x042e49e8u) + 0x10ull;
    m_st64(m, x0, vtbl);
    int32_t a = (int32_t)m_ld32(m, x1 + 8u);
    int32_t b = (int32_t)m_ld32(m, x1 + 12u);
    m_st32(m, x0 + 8u,  (uint32_t)half_floor_arm64(a));
    m_st32(m, x0 + 12u, (uint32_t)half_floor_arm64(b));
}

ACNH_HOT void hle_game_01713e20(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    int32_t  w3 = (int32_t)c->x[3];

    int32_t gx = half_floor_arm64((int32_t)m_ld32(m, x2 + 8u));
    int32_t gy = half_floor_arm64((int32_t)m_ld32(m, x2 + 12u));

    m_st64(m, x1, 0ull);
    uint32_t p = m_ldp32(m, x0);
    if (!p || (helper_0171d710(m) & 1u)) return;

    int32_t  idx = (int32_t)m_ld32(m, p + 0xb30u);
    uint32_t arr = m_ldp32(m, p + 0xb20u);
    int32_t  max_lod = (int32_t)(m_ld32(m, arr + (uint32_t)(idx << 4)) - 1u);
    if (max_lod < w3) return;

    uint32_t grid  = m_ldp32(m, p + 0xb40u);
    int32_t  min_x = (int32_t)m_ld32(m, grid + 0x10u);
    int32_t  min_y = (int32_t)m_ld32(m, grid + 0x14u);
    int32_t  max_x = (int32_t)m_ld32(m, grid + 0x20u);
    int32_t  max_y = (int32_t)m_ld32(m, grid + 0x24u);

    int32_t tx = (gx > max_x) ? max_x : gx;
    int32_t cx = (gx < min_x) ? min_x : tx;
    int32_t ty = (gy > max_y) ? max_y : gy;
    int32_t cy = (gy < min_y) ? min_y : ty;

    int32_t  dx = (int32_t)((uint32_t)cx - (uint32_t)min_x);
    int32_t  dy = (int32_t)((uint32_t)cy - (uint32_t)min_y);
    uint32_t sh = (uint32_t)w3 & 31u;
    m_st32(m, x1,      (uint32_t)arm_asr32(dx, sh));
    m_st32(m, x1 + 4u, (uint32_t)arm_asr32(dy, sh));
}

// ============================================================================
// Cluster 3: Phive skeleton/bone pose & dirty-flag propagation
//   0x02f56a10, 0x02a01070, 0x02f469c0, 0x02f46d20,
//   0x02f57b20, 0x02f577f0, 0x02f57ed0, 0x02f57fe0
// ============================================================================

static inline uint32_t phive_flag_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x30u);
    uint32_t ptr = m_ldp32(m, skel + 0x38u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)idx) : ptr;
}

static inline uint32_t phive_local_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x10u);
    uint32_t ptr = m_ldp32(m, skel + 0x18u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

static inline uint32_t phive_model_ptr(const uint8_t *m, uint32_t skel, int32_t idx) {
    uint32_t cap = m_ld32(m, skel + 0x20u);
    uint32_t ptr = m_ldp32(m, skel + 0x28u);
    return (cap > (uint32_t)idx) ? (ptr + (uint32_t)(idx * 0x1c)) : ptr;
}

static inline int32_t helper_02f56a10(const uint8_t *m, uint32_t skel_def, int32_t bone_idx) {
    uint32_t cap = m_ld32(m, skel_def + 0x18u);
    uint32_t ptr = m_ldp32(m, skel_def + 0x20u);
    uint32_t off = (cap > (uint32_t)bone_idx) ? ((uint32_t)bone_idx << 1) : 0u;
    return (int32_t)(int16_t)m_ld16(m, ptr + off);
}

ACNH_HOT void hle_game_02f56a10(Cpu *c) {
    int32_t r = helper_02f56a10(c->mem, (uint32_t)c->x[0], (int32_t)c->x[1]);
    c->x[0] = (uint64_t)(uint32_t)r;
}

static inline float helper_02a01070(const uint8_t *m, float s0) {
    return m_ldf32(m, 0x041a9980u) * s0;
}

ACNH_HOT void hle_game_02a01070(Cpu *c) {
    float r = helper_02a01070(c->mem, v_getf32(&c->v[0], 0));
    v_set32(&c->v[0], f32_to_u32(r));
}

__attribute__((noinline))
static ACNH_HOT void helper_02f469c0(uint8_t *m, uint32_t x0, uint32_t x1, uint32_t x2) {
    // Translation: out.pos = p.pos + rotate(p.q, c.pos)
    float s0  = m_ldf32(m, x1 + 0u);
    float s1  = m_ldf32(m, x1 + 4u);
    float s3  = m_ldf32(m, x2 + 16u);
    float s4  = m_ldf32(m, x2 + 20u);
    float s2  = m_ldf32(m, x2 + 24u);
    float s16 = s1 * s2;
    float s5  = m_ldf32(m, x1 + 8u);
    float s6  = m_ldf32(m, x1 + 12u);
    float s18 = s6 * s3;
    float s17 = s5 * s4;
    float s19 = s2 * s0;
    float s20 = s5 * s3;
    float s21 = s4 * s6;
    float s22 = s4 * s0;
    float s23 = s1 * s3;
    s3 = -(s3 * s0);
    s4 = s1 * s4;
    float s24 = s2 * s6;
    s16 = s16 - s17;
    s17 = s20 - s19;
    float s25 = s2 * s5;
    s16 = s16 + s18;
    s17 = s21 + s17;
    s18 = s22 - s23;
    s3  = s3 - s4;
    s4  = s24 + s18;
    s2  = s3 - s25;

    s3  = s6 * s16;
    s18 = s5 * s17;
    s19 = s1 * s4;
    s21 = s5 * s16;
    s22 = s6 * s17;
    s3  = s3 - s18;
    s20 = s0 * s2;
    s5  = s5 * s2;
    s2  = s1 * s2;
    s1  = s1 * s16;
    s3  = s19 + s3;
    s18 = s0 * s4;
    s4  = s6 * s4;
    s6  = s21 + s22;
    s19 = s0 * s17;
    float s7 = m_ldf32(m, x1 + 16u);
    s3 = s3 - s20;
    s0 = s19 - s1;
    s1 = (s6 - s18) - s2;
    m_stf32(m, x0 + 16u, s7 + s3);
    s2 = m_ldf32(m, x1 + 20u);
    s0 = (s4 + s0) - s5;
    m_stf32(m, x0 + 20u, s2 + s1);
    m_stf32(m, x0 + 24u, m_ldf32(m, x1 + 24u) + s0);

    // Quaternion: out.q = p.q * c.q
    s0  = m_ldf32(m, x1 + 8u);
    s1  = m_ldf32(m, x1 + 12u);
    s2  = m_ldf32(m, x2 + 8u);
    s3  = m_ldf32(m, x2 + 12u);
    s16 = s1 * s3;
    s4  = m_ldf32(m, x2 + 0u);
    s5  = m_ldf32(m, x2 + 4u);
    s24 = s1 * s5;
    s6  = m_ldf32(m, x1 + 0u);
    s7  = m_ldf32(m, x1 + 4u);
    s18 = s7 * s5;
    s17 = s6 * s4;
    s20 = s1 * s4;
    s23 = s5 * s0;
    s1  = s1 * s2;
    s5  = s6 * s5;
    s19 = s0 * s2;
    s21 = s3 * s6;
    s22 = s7 * s2;
    s2  = s6 * s2;
    s6  = s3 * s7;
    s7  = s4 * s7;
    s25 = s3 * s0;
    s3  = ((s16 - s17) - s18) - s19;
    s1  = (s5 + s1) - s7;
    s16 = s21 + s20;
    s2  = s6 + (s24 - s2);
    s4  = s4 * s0;
    s5  = (s16 + s22) - s23;
    s0  = s25 + s1;
    m_stf32(m, x0 + 8u,  s0);
    m_stf32(m, x0 + 12u, s3);
    m_stf32(m, x0 + 0u,  s5);
    m_stf32(m, x0 + 4u,  s4 + s2);
}

ACNH_HOT void hle_game_02f469c0(Cpu *c) {
    helper_02f469c0(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

__attribute__((noinline))
static ACNH_HOT void helper_02f46d20(uint8_t *m, uint32_t x0, uint32_t x1, uint32_t x2) {
    float s2 = m_ldf32(m, x1 + 0u);
    float s1 = m_ldf32(m, x1 + 4u);
    float s0 = m_ldf32(m, x1 + 8u);
    float s3 = m_ldf32(m, x1 + 12u);

    float s4 = (((s3 * s3) + (s2 * s2)) + (s1 * s1)) + (s0 * s0);
    float eps = m_ldf32(m, 0x039d6484u);
    if (s4 > eps) {
        float inv = 1.0f / s4;
        s3 = s3 * inv;
        s2 = s2 * inv;
        s1 = s1 * inv;
        s0 = s0 * inv;
    }

    float s6  = m_ldf32(m, x2 + 0u);
    float s7  = m_ldf32(m, x2 + 4u);
    float s20 = s3 * s7;
    s4 = m_ldf32(m, x2 + 8u);
    float s5  = m_ldf32(m, x2 + 12u);
    float s16 = s3 * s5;
    float s19 = s5 * s2;
    float s17 = s6 * s2;
    float s18 = s3 * s6;
    s16 = s16 + s17;
    s17 = s20 + (s4 * s2);
    s18 = s18 - s19;
    s19 = (s3 * s4) - (s7 * s2);
    s20 = s7 * s1;
    s18 = s18 - (s4 * s1);
    s19 = s19 + (s6 * s1);
    s6  = s6 * s0;
    s16 = s16 + s20;
    s17 = s17 - (s5 * s1);
    s5  = s5 * s0;
    s4  = s16 + (s4 * s0);
    s7  = s18 + (s7 * s0);
    s6  = s17 - s6;
    s5  = s19 - s5;
    m_stf32(m, x0 + 8u,  s5);
    m_stf32(m, x0 + 12u, s4);
    m_stf32(m, x0 + 0u,  s7);
    m_stf32(m, x0 + 4u,  s6);

    // Translation: out.pos = rotate(inv(p.q), c.pos - p.pos)
    float d4 = m_ldf32(m, x2 + 16u) - m_ldf32(m, x1 + 16u);
    float d5 = m_ldf32(m, x2 + 20u) - m_ldf32(m, x1 + 20u);
    float d6 = m_ldf32(m, x2 + 24u) - m_ldf32(m, x1 + 24u);

    s7  = (s3 * d4) + ((d5 * s0) - (d6 * s1));
    s16 = (s3 * d5) + ((d6 * s2) - (d4 * s0));
    s5  = ((d4 * s1) - (d5 * s2)) + (s3 * d6);
    s4  = ((d5 * s1) + (d4 * s2)) + (d6 * s0);

    float o_x = (((s3 * s7) + (s16 * s0)) - (s5 * s1)) + (s4 * s2);
    float o_y = (((s3 * s16) - (s7 * s0)) + (s5 * s2)) + (s4 * s1);
    float o_z = ((s3 * s5) + ((s7 * s1) - (s16 * s2))) + (s4 * s0);
    m_stf32(m, x0 + 16u, o_x);
    m_stf32(m, x0 + 20u, o_y);
    m_stf32(m, x0 + 24u, o_z);
}

ACNH_HOT void hle_game_02f46d20(Cpu *c) {
    helper_02f46d20(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

__attribute__((noinline))
static ACNH_HOT uint32_t helper_02f57b20(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if ((m_ld8(m, phive_flag_ptr(m, skel, bone_idx)) & 2u) == 0u) {
        return phive_model_ptr(m, skel, bone_idx);
    }

    int32_t cur = bone_idx;
    int32_t last;
    for (;;) {
        uint32_t sdef = m_ldp32(m, skel + 8u);
        int32_t par   = helper_02f56a10(m, sdef, cur);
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
                int32_t par = helper_02f56a10(m, m_ldp32(m, skel + 8u), bi);
                helper_02f469c0(m,
                                phive_model_ptr(m, skel, bi),
                                phive_model_ptr(m, skel, par),
                                phive_local_ptr(m, skel, bi));
                fp = phive_flag_ptr(m, skel, bi);
                m_st8(m, fp, (uint8_t)(m_ld8(m, fp) & ~8u & ~2u));
            }
            if (bi == bone_idx) break;
        }
    }

    return phive_model_ptr(m, skel, bone_idx);
}

ACNH_HOT void hle_game_02f57b20(Cpu *c) {
    c->x[0] = (uint64_t)helper_02f57b20(c->mem, (uint32_t)c->x[0], (int32_t)c->x[1]);
}

__attribute__((noinline))
static ACNH_HOT uint32_t helper_02f577f0(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    if ((m_ld8(m, phive_flag_ptr(m, skel, bone_idx)) & 1u) == 0u) {
        return phive_local_ptr(m, skel, bone_idx);
    }

    uint32_t mp  = phive_model_ptr(m, skel, bone_idx);
    int32_t  par = helper_02f56a10(m, m_ldp32(m, skel + 8u), bone_idx);
    uint32_t lp  = phive_local_ptr(m, skel, bone_idx);

    if (par == -1) {
        copy_u32s(m, lp, mp, 7u);
    } else {
        uint32_t old_tx = m_ld32(m, lp + 16u);
        uint32_t old_ty = m_ld32(m, lp + 20u);
        uint32_t old_tz = m_ld32(m, lp + 24u);

        uint32_t par_m = ((m_ld8(m, phive_flag_ptr(m, skel, par)) & 2u) != 0u)
                             ? helper_02f57b20(m, skel, par)
                             : phive_model_ptr(m, skel, par);

        uint32_t dst_l = phive_local_ptr(m, skel, bone_idx);
        helper_02f46d20(m, dst_l, par_m, mp);

        dst_l = phive_local_ptr(m, skel, bone_idx);
        float fx  = m_ldf32(m, dst_l + 16u) - u32_to_f32(old_tx);
        float sum = ((fx < 0.0f) ? -fx : fx) + 0.0f;
        float fy  = m_ldf32(m, dst_l + 20u) - u32_to_f32(old_ty);
        sum = sum + ((fy < 0.0f) ? -fy : fy);
        float fz  = m_ldf32(m, dst_l + 24u) - u32_to_f32(old_tz);
        float l1  = sum + ((fz < 0.0f) ? -fz : fz);
        float thr = helper_02a01070(m, m_ldf32(m, 0x039d6404u));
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

ACNH_HOT void hle_game_02f577f0(Cpu *c) {
    c->x[0] = (uint64_t)helper_02f577f0(c->mem, (uint32_t)c->x[0], (int32_t)c->x[1]);
}

__attribute__((noinline))
static ACNH_HOT void helper_02f57ed0(uint8_t *m, uint32_t skel, int32_t bone_idx) {
    int32_t  bone_count = (int32_t)m_ld32(m, m_ldp32(m, skel + 8u) + 8u);
    uint32_t fp0        = phive_flag_ptr(m, skel, bone_idx);
    m_st8(m, fp0, (uint8_t)(m_ld8(m, fp0) | 4u));

    int32_t start = (int32_t)((uint32_t)bone_idx + 1u);
    if (start >= bone_count) return;

    for (int32_t bi = start; bi != bone_count; bi++) {
        int32_t par = helper_02f56a10(m, m_ldp32(m, skel + 8u), bi);
        if (par != -1 && (m_ld8(m, phive_flag_ptr(m, skel, par)) & 4u) != 0u) {
            helper_02f577f0(m, skel, bi);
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

ACNH_HOT void hle_game_02f57ed0(Cpu *c) {
    helper_02f57ed0(c->mem, (uint32_t)c->x[0], (int32_t)c->x[1]);
}

ACNH_HOT void hle_game_02f57fe0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t skel     = (uint32_t)c->x[0];
    int32_t  bone_idx = (int32_t)c->x[1];
    uint32_t pose_ptr = (uint32_t)c->x[2];

    helper_02f57ed0(m, skel, bone_idx);
    copy_u32s(m, phive_local_ptr(m, skel, bone_idx), pose_ptr, 7u);
    m_st8(m, phive_flag_ptr(m, skel, bone_idx), 2u);
    m_st8(m, skel + 0x40u, 0u);
}

// ============================================================================
// Cluster 4: Field wind/flow 2D grid solver (0x0172a300 + 0x01728800)
// ============================================================================

static inline void norm2_store(uint8_t *m, uint32_t dst, float vx, float vy) {
    m_stf32(m, dst,      vx);
    m_stf32(m, dst + 4u, vy);
    float len = sqrtf((vx * vx) + (vy * vy));
    if (len > 0.0f) {
        float inv = 1.0f / len;
        m_stf32(m, dst,      inv * vx);
        m_stf32(m, dst + 4u, inv * vy);
    }
}

__attribute__((noinline))
static ACNH_HOT void helper_0172a300(uint8_t *m, uint32_t x0) {
    uint32_t zptr   = m_ldp32(m, 0x042d1748u);
    uint8_t  active = m_ld8(m, x0 + 0x20u);
    uint32_t z0     = m_ld32(m, zptr);
    uint32_t z1     = m_ld32(m, zptr + 4u);
    m_st32(m, x0 + 0x24u, z0); m_st32(m, x0 + 0x28u, z1);
    m_st32(m, x0 + 0x2cu, z0); m_st32(m, x0 + 0x30u, z1);
    m_st32(m, x0 + 0x34u, z0); m_st32(m, x0 + 0x38u, z1);
    if (!active) return;

    const float zero = 0.0f;
    float fz0 = u32_to_f32(z0);
    float fz1 = u32_to_f32(z1);

    float s2 = m_ldf32(m, x0 + 0x00u);
    float s3 = m_ldf32(m, x0 + 0x04u);
    float s5 = m_ldf32(m, x0 + 0x10u);
    float s6 = m_ldf32(m, x0 + 0x14u);

    float s4 = (s2 * zero) + fz0;
    float s0 = (s5 * zero) + fz0;
    float t2 = fz1 - s2;
    float t5 = fz1 - s5;
    float t3 = s4 - s3;
    s4 = (s6 * zero) + t5;
    s0 = s0 - s6;

    float a5 = m_ldf32(m, x0 + 0x08u);
    float a6 = m_ldf32(m, x0 + 0x0cu);
    t2 = (s3 * zero) + t2;
    t3 = a5 + t3;
    t2 = (a5 * zero) + t2;

    float b5 = m_ldf32(m, x0 + 0x18u);
    float b7 = m_ldf32(m, x0 + 0x1cu);
    s0 = s0 + b5;
    s4 = (b5 * zero) + s4;
    t2 = a6 + t2;
    t3 = (a6 * zero) + t3;
    s0 = s0 + (b7 * zero);
    float s1 = b7 + s4;

    float v1x = s0, v1y = s1;
    float v2x = t3, v2y = t2;
    norm2_store(m, x0 + 0x24u, v1x + v2x, v1y + v2y);
    norm2_store(m, x0 + 0x2cu, v1x, v1y);
    norm2_store(m, x0 + 0x34u, v2x, v2y);
}

ACNH_HOT void hle_game_0172a300(Cpu *c) {
    helper_0172a300(c->mem, (uint32_t)c->x[0]);
}

static inline uint32_t wind_grid_cell(const uint8_t *m, uint32_t hdr, uint32_t x, uint32_t y) {
    uint32_t w = m_ld32(m, hdr);
    uint32_t p = m_ldp32(m, hdr + 8u);
    if (w > x && m_ld32(m, hdr + 4u) > y) {
        return p + (uint32_t)((int32_t)(w * y + x) * 0x3c);
    }
    return p;
}

static inline uint32_t wind_map_cell(const uint8_t *m, uint32_t mgr, uint32_t mw, uint32_t mp,
                                     uint32_t x, uint32_t y) {
    if (mw > x && m_ld32(m, mgr + 0xc04u) > y) {
        return mp + ((uint32_t)(mw * y + x) << 1);
    }
    return mp;
}

static inline void wind_accum_h(const uint8_t *m, uint32_t nb, float s10, float acc[8]) {
    const float zero = 0.0f;
    acc[0] = (s10 * m_ldf32(m, nb + 0x00u)) + acc[0];
    acc[1] = (m_ldf32(m, nb + 0x04u) * zero) + acc[1];
    acc[2] = (m_ldf32(m, nb + 0x08u) * zero) + acc[2];
    acc[3] = (s10 * m_ldf32(m, nb + 0x0cu)) + acc[3];
    acc[4] = (s10 * m_ldf32(m, nb + 0x10u)) + acc[4];
    acc[5] = (m_ldf32(m, nb + 0x14u) * zero) + acc[5];
    acc[6] = (m_ldf32(m, nb + 0x18u) * zero) + acc[6];
    acc[7] = (s10 * m_ldf32(m, nb + 0x1cu)) + acc[7];
}

static inline void wind_accum_v(const uint8_t *m, uint32_t nb, float s10, float acc[8]) {
    const float zero = 0.0f;
    acc[0] = (m_ldf32(m, nb + 0x00u) * zero) + acc[0];
    acc[1] = (s10 * m_ldf32(m, nb + 0x04u)) + acc[1];
    acc[2] = (s10 * m_ldf32(m, nb + 0x08u)) + acc[2];
    acc[3] = (m_ldf32(m, nb + 0x0cu) * zero) + acc[3];
    acc[4] = (m_ldf32(m, nb + 0x10u) * zero) + acc[4];
    acc[5] = (s10 * m_ldf32(m, nb + 0x14u)) + acc[5];
    acc[6] = (s10 * m_ldf32(m, nb + 0x18u)) + acc[6];
    acc[7] = (m_ldf32(m, nb + 0x1cu) * zero) + acc[7];
}

ACNH_HOT void hle_game_01728800(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mgr = (uint32_t)c->x[0];

    // Loop 1: Initialize active cells and dispatch per-cell emitter via static table 0x0407d158
    uint32_t h_c04 = m_ld32(m, mgr + 0xc04u);
    if (h_c04 != 0u) {
        uint32_t w_b68    = m_ld32(m, mgr + 0xb68u);
        uint32_t grid_b70 = m_ldp32(m, mgr + 0xb70u);
        uint32_t w_c00    = m_ld32(m, mgr + 0xc00u);
        uint32_t map_c08  = m_ldp32(m, mgr + 0xc08u);
        uint32_t gx = 0u, gy = 0u, mx = 0u, my = 0u;
        do {
            uint32_t cell = grid_b70 + (uint32_t)((int32_t)(gy * w_b68 + gx) * 0x3c);
            m_st64(m, cell + 0x10u, 0ull);
            m_st64(m, cell + 0x18u, 0ull);
            m_st8(m,  cell + 0x20u, 1u);
            m_st64(m, cell + 0x00u, 0ull);
            m_st64(m, cell + 0x08u, 0ull);

            uint8_t  kind     = m_ld8(m, map_c08 + ((uint32_t)(my * w_c00 + mx) << 1) + 1u);
            uint32_t ent      = 0x0407d158u + ((uint32_t)kind << 4);
            uint64_t fn_ptr   = m_ld64(m, ent);
            int64_t  this_adj = (int64_t)m_ld64(m, ent + 8u);

            int32_t  b88  = (int32_t)m_ld32(m, mgr + 0xb88u);
            uint32_t b58  = m_ld32(m, mgr + 0xb58u);
            uint32_t b60  = m_ldp32(m, mgr + 0xb60u);
            uint32_t arg4 = (b58 > (uint32_t)b88) ? (b60 + (uint32_t)(b88 * 0x18)) : b60;

            c->x[0] = (uint64_t)mgr + (uint64_t)(this_adj >> 1);
            c->x[1] = (uint64_t)mx;
            c->x[2] = (uint64_t)my;
            c->x[3] = (uint64_t)(mgr + 0xb68u);
            c->x[4] = (uint64_t)arg4;
            guest_call(c, fn_ptr);

            if ((int32_t)(mx + 1u) >= (int32_t)w_c00) { mx = 0u; my++; } else { mx++; }
            if ((int32_t)(gx + 1u) >= (int32_t)w_b68) { gx = 0u; gy++; } else { gx++; }
        } while (mx != 0u || my != h_c04);
    }

    // 4 virtual getters for diffusion/damping params & target double-buffer index
    uint32_t x20 = m_ldp32(m, m_ldp32(m, mgr + 0x280u) + 8u);
    c->x[0] = (uint64_t)(x20 + 0xaf0u);
    guest_call(c, m_ld64(m, m_ldp32(m, x20 + 0xaf0u) + 0xf0u));
    float s10 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x20 + 0xb50u);
    guest_call(c, m_ld64(m, m_ldp32(m, x20 + 0xb50u) + 0xf0u));
    float s8 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(x20 + 0xb20u);
    guest_call(c, m_ld64(m, m_ldp32(m, x20 + 0xb20u) + 0xf0u));
    float s9 = m_ldf32(m, (uint32_t)c->x[0]);

    c->x[0] = (uint64_t)(mgr + 0xb80u);
    guest_call(c, m_ld64(m, m_ldp32(m, mgr + 0xb80u)));
    int32_t dst_idx = (int32_t)c->x[0];

    uint32_t b58     = m_ld32(m, mgr + 0xb58u);
    uint32_t b60     = m_ldp32(m, mgr + 0xb60u);
    uint32_t dst_hdr = (b58 > (uint32_t)dst_idx) ? (b60 + (uint32_t)(dst_idx * 0x18)) : b60;

    // Loop 2: 2D grid diffusion / damping / copy (ZERO virtual calls!)
    uint32_t h_b6c = m_ld32(m, mgr + 0xb6cu);
    if (h_b6c != 0u) {
        s10 = s10 * 0.5f;
        uint32_t w_b68    = m_ld32(m, mgr + 0xb68u);
        uint32_t src_base = m_ldp32(m, mgr + 0xb70u);
        uint32_t z4_ptr   = m_ldp32(m, 0x042e71a8u);

        uint32_t x = 0u, y = 0u;
        do {
            uint32_t src = src_base + (uint32_t)((int32_t)(y * w_b68 + x) * 0x3c);

            if (m_ld8(m, src + 0x20u) == 0u) {
                uint32_t dst0 = wind_grid_cell(m, dst_hdr, x, y);
                copy_u32s(m, dst0 + 0x00u, z4_ptr, 4u);
                copy_u32s(m, dst0 + 0x10u, z4_ptr, 4u);
                m_st8(m, dst0 + 0x20u, 0u);
                helper_0172a300(m, dst0);
            }

            uint32_t mw    = m_ld32(m, mgr + 0xc00u);
            uint32_t mp    = m_ldp32(m, mgr + 0xc08u);
            uint32_t mcell = wind_map_cell(m, mgr, mw, mp, x, y);
            uint8_t  mflag = m_ld8(m, mcell);
            uint32_t dst   = wind_grid_cell(m, dst_hdr, x, y);

            if ((mflag & 0x80u) != 0u) {
                // Case A: 4-neighbor diffusion stencil
                uint32_t one4 = m_ldp32(m, 0x042e79f0u);
                float cw[4] = {
                    m_ldf32(m, one4 + 0u),  // c0w -> lanes 0,4
                    m_ldf32(m, one4 + 4u),  // c2w -> lanes 1,5
                    m_ldf32(m, one4 + 8u),  // c3w -> lanes 2,6
                    m_ldf32(m, one4 + 12u), // c1w -> lanes 3,7
                };
                float acc[8];
                for (uint32_t k = 0u; k < 4u; k++) {
                    acc[k] = acc[k + 4u] = m_ldf32(m, z4_ptr + (k << 2));
                }

                // Left (x - 1, y)
                int32_t lx = (int32_t)x - 1;
                if (lx >= 0 && (m_ld8(m, wind_map_cell(m, mgr, mw, mp, (uint32_t)lx, y)) & 2u) == 0u) {
                    wind_accum_h(m, wind_grid_cell(m, mgr + 0xb68u, (uint32_t)lx, y), s10, acc);
                    cw[0] -= s10;
                    cw[3] -= s10;
                }
                // Right (x + 1, y)
                uint32_t sw = m_ld32(m, mgr + 0xb68u);
                if ((int32_t)x < (int32_t)(sw - 1u) &&
                    (m_ld8(m, wind_map_cell(m, mgr, mw, mp, x + 1u, y)) & 2u) == 0u) {
                    wind_accum_h(m, wind_grid_cell(m, mgr + 0xb68u, x + 1u, y), s10, acc);
                    cw[0] -= s10;
                    cw[3] -= s10;
                }
                // Up (x, y - 1)
                if (y != 0u &&
                    (m_ld8(m, wind_map_cell(m, mgr, mw, mp, x, y - 1u)) & 2u) == 0u) {
                    wind_accum_v(m, wind_grid_cell(m, mgr + 0xb68u, x, y - 1u), s10, acc);
                    cw[1] -= s10;
                    cw[2] -= s10;
                }
                // Down (x, y + 1)
                uint32_t sh = m_ld32(m, mgr + 0xb6cu);
                if ((int32_t)y < (int32_t)(sh - 1u) &&
                    (m_ld8(m, wind_map_cell(m, mgr, mw, mp, x, y + 1u)) & 2u) == 0u) {
                    wind_accum_v(m, wind_grid_cell(m, mgr + 0xb68u, x, y + 1u), s10, acc);
                    cw[1] -= s10;
                    cw[2] -= s10;
                }

                for (uint32_t k = 0u; k < 4u; k++) {
                    m_stf32(m, dst + (k << 2),        (cw[k] * m_ldf32(m, src + (k << 2))) + acc[k]);
                    m_stf32(m, dst + 16u + (k << 2),  (cw[k] * m_ldf32(m, src + 16u + (k << 2))) + acc[k + 4u]);
                }
                m_st8(m, dst + 0x20u, 1u);
            } else if ((mflag & 8u) != 0u || m_ld8(m, mcell + 1u) == 2u) {
                // Case B: Raw struct copy (preserving padding bytes 0x21..0x23)
                copy_u32s(m, dst, src, 8u);
                m_st8(m, dst + 0x20u, m_ld8(m, src + 0x20u));
                copy_u32s(m, dst + 0x24u, src + 0x24u, 6u);
            } else {
                // Case C: Damping + threshold clamp
                for (uint32_t k = 0u; k < 8u; k++) {
                    float v    = m_ldf32(m, src + (k << 2));
                    float prod = s8 * v;
                    float absp = (prod < 0.0f) ? -(s8 * v) : prod;
                    m_stf32(m, dst + (k << 2), (!(absp <= s9)) ? prod : 0.0f);
                }
                m_st8(m, dst + 0x20u, 1u);
            }

            if ((int32_t)(x + 1u) >= (int32_t)w_b68) { x = 0u; y++; } else { x++; }
        } while (x != 0u || y != h_b6c);
    }

    // Loop 3: Normalize every cell in dst_hdr via helper_0172a300
    uint32_t dh = m_ld32(m, dst_hdr + 4u);
    if (dh != 0u) {
        uint32_t dw = m_ld32(m, dst_hdr);
        uint32_t dp = m_ldp32(m, dst_hdr + 8u);
        uint32_t x = 0u, y = 0u;
        do {
            helper_0172a300(m, dp + (uint32_t)((int32_t)(y * dw + x) * 0x3c));
            if ((int32_t)(x + 1u) >= (int32_t)dw) { x = 0u; y++; } else { x++; }
        } while (y != dh || x != 0u);
    }

    m_st8(m, dst_hdr + 0x10u, 1u);
    c->x[0] = 1ull;
}

// ============================================================================
// Cluster 5: BCSV row index & GrowUp flag test-and-clear (0x02665ea0 + 0x01ab8d30)
// ============================================================================

static inline uint32_t helper_02665ea0(const uint8_t *m, uint64_t row_ptr) {
    uint32_t rel = m_ld32(m, (uint32_t)row_ptr);
    uint64_t hdr = row_ptr - (uint64_t)rel;
    if (rel == 0u || hdr == 0ull) return 0xffffffffu;

    uint32_t h32 = (uint32_t)hdr;
    uint32_t row_count = m_ld32(m, h32);
    if (row_count == 0u) return 0xffffffffu;
    uint32_t row_size = m_ld32(m, h32 + 4u);
    if (row_size == 0u) return 0xffffffffu;
    uint32_t num_fields = m_ld16(m, h32 + 8u);
    if (num_fields == 0u) return 0xffffffffu;

    uint64_t hdr_sz = (m_ld8(m, h32 + 10u) == 0u) ? 0xcull : 0x1cull;
    uint64_t rows   = hdr + ((uint64_t)num_fields << 3) + hdr_sz;
    if (rows == 0ull) return 0xffffffffu;

    uint64_t diff = row_ptr - rows;
    uint32_t idx  = (uint32_t)(diff / (uint64_t)row_size);
    return (row_count > idx) ? idx : 0xffffffffu;
}

ACNH_HOT void hle_game_02665ea0(Cpu *c) {
    c->x[0] = (uint64_t)helper_02665ea0(c->mem, c->x[0]);
}

ACNH_HOT void hle_game_01ab8d30(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t obj     = (uint32_t)c->x[0];
    uint64_t row_ptr = m_ld64(m, obj + 0x10u);
    if (!row_ptr) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t row_idx = helper_02665ea0(m, row_ptr);
    uint32_t tbl     = m_ldp32(m, 0x042f0a60u);
    if (row_idx >= m_ld32(m, tbl)) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t arr = m_ldp32(m, tbl + 8u);
    if (m_ld16(m, arr + (row_idx << 1)) != 0x2cu) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t flags = m_ld32(m, obj + 0xcu);
    c->x[0] = (uint64_t)((flags >> 23) & 1u);
    m_st32(m, obj + 0xcu, flags & 0xff7fffffu);
}

// ============================================================================
// Cluster 6 (Bonus): 0x0171dcd0 + 0x02963b30 + 0x02965680 + 0x029659b0 + 0x02ad9310
// ============================================================================

ACNH_HOT void hle_game_0171dcd0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint64_t x2 = c->x[2];

    m_st64(m, (uint32_t)x0, 0ull);
    m_st32(m, (uint32_t)x0 + 8u, 0u);

    uint32_t p = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (!p) return;
    p = m_ldp32(m, p + 0x50u);
    if (!p) return;
    uint32_t obj = m_ldp32(m, p + 0x118u);
    if (!obj) return;

    c->x[0] = (uint64_t)obj;
    c->x[1] = x0;
    c->x[2] = x1;
    c->x[3] = x2;
    c->x[4] = 1ull;
    c->x[5] = 1ull;
    guest_call(c, 0x0171dd40ull);
}

__attribute__((noinline))
static ACNH_HOT void helper_02963b30(uint8_t *m, uint32_t out, uint32_t s1p, uint32_t s2p) {
    float d0 = m_ldf32(m, s2p + 0u)  - m_ldf32(m, s1p + 0u);
    float d1 = m_ldf32(m, s2p + 4u)  - m_ldf32(m, s1p + 4u);
    float d2 = m_ldf32(m, s2p + 8u)  - m_ldf32(m, s1p + 8u);
    float d3 = m_ldf32(m, s2p + 12u) - m_ldf32(m, s1p + 12u);

    float dist2 = ((d2 * d2) + (d0 * d0)) + ((d3 * d3) + (d1 * d1));
    float r1    = m_ldf32(m, s1p + 16u);
    float r2    = m_ldf32(m, s2p + 16u);
    float dr    = r2 - r1;
    float thr   = arm_fmax_f32(dr * dr, m_ldf32(m, 0x039d5b54u));

    if (dist2 < thr) {
        uint32_t src = (r1 > r2) ? s1p : s2p;
        if (out != src) copy_u32s(m, out, src, 8u);
        return;
    }

    float dist  = dist2 * (1.0f / sqrtf(dist2));
    float new_r = (dist + (r1 + r2)) * 0.5f;
    float t     = (new_r - r1) / dist;

    m_stf32(m, out + 16u, new_r);
    m_stf32(m, out + 0u,  m_ldf32(m, s1p + 0u)  + (d0 * t));
    m_stf32(m, out + 4u,  m_ldf32(m, s1p + 4u)  + (d1 * t));
    m_stf32(m, out + 8u,  m_ldf32(m, s1p + 8u)  + (d2 * t));
    m_stf32(m, out + 12u, m_ldf32(m, s1p + 12u) + (d3 * t));
}

ACNH_HOT void hle_game_02963b30(Cpu *c) {
    helper_02963b30(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
}

__attribute__((noinline))
static ACNH_HOT void xform_sphere_mtx(const uint8_t *m, uint32_t mtx,
                             float lx, float ly, float lz, float lr,
                             float out_c[4], float *out_r) {
    float c[16];
    for (uint32_t k = 0u; k < 16u; k++) c[k] = m_ldf32(m, mtx + (k << 2));

    for (uint32_t k = 0u; k < 4u; k++) {
        out_c[k] = c[12u + k] + fmaf(c[8u + k], lz, fmaf(c[4u + k], ly, c[k] * lx));
    }

    float n0 = sqrtf(((c[2] * c[2]) + (c[0] * c[0])) + ((c[3] * c[3]) + (c[1] * c[1])));
    float n1 = sqrtf(((c[6] * c[6]) + (c[4] * c[4])) + ((c[7] * c[7]) + (c[5] * c[5])));
    float n2 = sqrtf(((c[10] * c[10]) + (c[8] * c[8])) + ((c[11] * c[11]) + (c[9] * c[9])));
    float mx = (n0 < n1) ? n1 : n0;
    mx       = (mx < n2) ? n2 : mx;
    *out_r   = lr * mx;
}

__attribute__((noinline))
static ACNH_HOT void helper_02965680(uint8_t *m, uint32_t shape, uint32_t skel, int32_t submesh_idx) {
    uint32_t spheres = m_ldp32(m, shape + 0x38u);
    if (!spheres) return;

    uint32_t out_s   = spheres + ((uint32_t)submesh_idx << 6);
    uint32_t in_s    = out_s + 0x20u;
    uint32_t res     = m_ldp32(m, shape);
    uint32_t mtx_arr = m_ldp32(m, skel + 0x20u);
    uint8_t  skinned = m_ld8(m, res + 0x5au);

    uint32_t bone_list = skinned ? m_ldp32(m, res + 0x20u) : 0u;
    uint32_t b0        = skinned ? m_ld16(m, bone_list) : m_ld16(m, res + 0x54u);

    float oc[4], orad;
    xform_sphere_mtx(m, mtx_arr + (b0 << 6),
                     m_ldf32(m, in_s + 0u), m_ldf32(m, in_s + 4u),
                     m_ldf32(m, in_s + 8u), m_ldf32(m, in_s + 16u),
                     oc, &orad);
    for (uint32_t k = 0u; k < 4u; k++) m_stf32(m, out_s + (k << 2), oc[k]);
    m_stf32(m, out_s + 16u, orad);
    if (!skinned) return;

    uint32_t bone_cnt = m_ld16(m, m_ldp32(m, shape) + 0x58u);
    if (bone_cnt < 2u) return;

    float eps = m_ldf32(m, 0x039d5b54u);
    for (uint32_t bi = 1u; bi < bone_cnt; bi++) {
        uint32_t bone = m_ld16(m, bone_list + (bi << 1));
        float cur_c[4], nc[4], nr;
        for (uint32_t k = 0u; k < 4u; k++) cur_c[k] = m_ldf32(m, out_s + (k << 2));
        float cur_r = m_ldf32(m, out_s + 16u);

        xform_sphere_mtx(m, mtx_arr + (bone << 6),
                         m_ldf32(m, in_s + 0u), m_ldf32(m, in_s + 4u),
                         m_ldf32(m, in_s + 8u), m_ldf32(m, in_s + 16u),
                         nc, &nr);

        float d0 = nc[0] - cur_c[0], d1 = nc[1] - cur_c[1];
        float d2 = nc[2] - cur_c[2], d3 = nc[3] - cur_c[3];
        float dist2 = ((d2 * d2) + (d0 * d0)) + ((d3 * d3) + (d1 * d1));
        float dr    = nr - cur_r;
        float thr   = arm_fmax_f32(dr * dr, eps);

        if (dist2 < thr) {
            if (!(cur_r > nr)) {
                for (uint32_t k = 0u; k < 4u; k++) m_stf32(m, out_s + (k << 2), nc[k]);
                m_stf32(m, out_s + 16u, nr);
            }
        } else {
            float dist  = dist2 * (1.0f / sqrtf(dist2));
            float new_r = (dist + (nr + cur_r)) * 0.5f;
            float t     = (new_r - cur_r) / dist;
            m_stf32(m, out_s + 0u,  cur_c[0] + (d0 * t));
            m_stf32(m, out_s + 4u,  cur_c[1] + (d1 * t));
            m_stf32(m, out_s + 8u,  cur_c[2] + (d2 * t));
            m_stf32(m, out_s + 12u, cur_c[3] + (d3 * t));
            m_stf32(m, out_s + 16u, new_r);
        }
    }
}

ACNH_HOT void hle_game_02965680(Cpu *c) {
    helper_02965680(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (int32_t)c->x[2]);
}

__attribute__((noinline))
static ACNH_HOT void helper_029659b0(uint8_t *m, uint32_t shape, uint32_t skel, int32_t submesh_idx) {
    uint32_t out_arr = m_ldp32(m, shape + 0x40u);
    if (!out_arr) return;
    uint32_t res = m_ldp32(m, shape);
    if (m_ld8(m, res + 0x5au) != 0u) return;

    uint32_t submeshes = m_ldp32(m, res + 0x18u);
    uint32_t prefix    = 0u;
    for (int32_t i = 0; i < submesh_idx; i++) {
        prefix += m_ld16(m, submeshes + (uint32_t)(i * 0x38) + 0x34u);
    }

    uint32_t count = m_ld16(m, submeshes + (uint32_t)(submesh_idx * 0x38) + 0x34u);
    if (count == 0u) return;

    uint32_t in_p  = m_ldp32(m, res + 0x38u) + (uint32_t)((int32_t)(prefix + (uint32_t)submesh_idx) * 0x18);
    uint32_t out_p = out_arr + (prefix << 5);
    uint32_t mtx   = m_ldp32(m, skel + 0x20u) + ((uint32_t)m_ld16(m, res + 0x54u) << 6);

    float c[16], a[12];
    for (uint32_t k = 0u; k < 16u; k++) c[k] = m_ldf32(m, mtx + (k << 2));
    for (uint32_t col = 0u; col < 3u; col++) {
        for (uint32_t row = 0u; row < 3u; row++) a[col * 4u + row] = fabsf(c[col * 4u + row]);
        a[col * 4u + 3u] = 0.0f;
    }

    for (uint32_t i = 0u; i < count; i++) {
        float cx = m_ldf32(m, in_p + 0u),  cy = m_ldf32(m, in_p + 4u),  cz = m_ldf32(m, in_p + 8u);
        float hx = m_ldf32(m, in_p + 12u), hy = m_ldf32(m, in_p + 16u), hz = m_ldf32(m, in_p + 20u);

        for (uint32_t k = 0u; k < 4u; k++) {
            float tc = c[12u + k] + fmaf(c[8u + k], cz, fmaf(c[4u + k], cy, c[k] * cx));
            float ex = ((a[k] * hx) + (a[4u + k] * hy)) + (a[8u + k] * hz);
            m_stf32(m, out_p + (k << 2),       tc - ex);
            m_stf32(m, out_p + 16u + (k << 2), tc + ex);
        }
        in_p  += 0x18u;
        out_p += 0x20u;
    }
}

ACNH_HOT void hle_game_029659b0(Cpu *c) {
    helper_029659b0(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (int32_t)c->x[2]);
}

ACNH_HOT void hle_game_02ad9310(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t model = (uint32_t)c->x[0];
    m_st8(m, model + 0x2e0u, (uint8_t)(m_ld8(m, model + 0x2e0u) & ~2u));

    uint32_t shape_cnt = m_ld16(m, model + 0xb6u);
    if (shape_cnt == 0u) return;

    uint32_t skel       = m_ldp32(m, model + 0x110u);
    uint32_t merged_sph = m_ldp32(m, model + 0x128u);

    for (uint32_t i = 0u; i < shape_cnt; i++) {
        uint32_t entry     = m_ldp32(m, m_ldp32(m, model + 8u) + (i << 3));
        uint32_t shape_idx = m_ld16(m, entry + 0x14u);
        uint32_t shape     = m_ldp32(m, model + 0x118u) + (shape_idx * 0x70u);

        helper_02965680(m, shape, skel, 0);
        uint32_t shape_sph = m_ldp32(m, shape + 0x38u);
        if (i == 0u) {
            copy_u32s(m, merged_sph, shape_sph, 8u);
        } else {
            helper_02963b30(m, merged_sph, merged_sph, shape_sph);
        }

        if ((m_ld8(m, model + 0xacu) & 8u) != 0u) {
            uint32_t sub_cnt = m_ld8(m, m_ldp32(m, shape) + 0x5bu);
            for (uint32_t j = 0u; j < sub_cnt; j++) {
                helper_029659b0(m, shape, skel, (int32_t)j);
            }
        }

        shape_cnt = m_ld16(m, model + 0xb6u);
    }

    uint32_t out_box = m_ldp32(m, model + 0x38u);
    m_st32(m, out_box + 0u,  m_ld32(m, merged_sph + 0u));
    m_st32(m, out_box + 4u,  m_ld32(m, merged_sph + 4u));
    m_st32(m, out_box + 8u,  m_ld32(m, merged_sph + 8u));
    m_st32(m, out_box + 12u, m_ld32(m, merged_sph + 16u));
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_table[] = {
    // Cluster 1: 0x02ad53c0 (11 insns, pure leaf) kept out of HLE table so acnh_hot_0 inlines it in ~3 cycles
    // Cluster 2
    { 0x0171d710u, hle_game_0171d710, "game_0171d710" },
    { 0x015680b0u, hle_game_015680b0, "game_015680b0" },
    { 0x01713e20u, hle_game_01713e20, "game_01713e20" },
    // Cluster 3
    { 0x02f56a10u, hle_game_02f56a10, "game_02f56a10" },
    { 0x02a01070u, hle_game_02a01070, "game_02a01070" },
    { 0x02f469c0u, hle_game_02f469c0, "game_02f469c0" },
    { 0x02f46d20u, hle_game_02f46d20, "game_02f46d20" },
    { 0x02f57b20u, hle_game_02f57b20, "game_02f57b20" },
    { 0x02f577f0u, hle_game_02f577f0, "game_02f577f0" },
    { 0x02f57ed0u, hle_game_02f57ed0, "game_02f57ed0" },
    { 0x02f57fe0u, hle_game_02f57fe0, "game_02f57fe0" },
    // Cluster 4
    { 0x0172a300u, hle_game_0172a300, "game_0172a300" },
    { 0x01728800u, hle_game_01728800, "game_01728800" },
    // Cluster 5
    { 0x02665ea0u, hle_game_02665ea0, "game_02665ea0" },
    { 0x01ab8d30u, hle_game_01ab8d30, "game_01ab8d30" },
    // Cluster 6 (Bonus)
    { 0x0171dcd0u, hle_game_0171dcd0, "game_0171dcd0" },
    { 0x02963b30u, hle_game_02963b30, "game_02963b30" },
    { 0x02965680u, hle_game_02965680, "game_02965680" },
    { 0x029659b0u, hle_game_029659b0, "game_029659b0" },
    { 0x02ad9310u, hle_game_02ad9310, "game_02ad9310" },
};

const GameHotHleEntry *game_hot_hle_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_table) / sizeof(g_game_hot_hle_table[0]));
    }
    return g_game_hot_hle_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
