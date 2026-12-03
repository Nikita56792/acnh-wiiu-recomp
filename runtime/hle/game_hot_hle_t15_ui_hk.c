// Native C HLE implementations of Tier-15 (Wave 20) ACNH v1.0.0 hotspots:
//   - Group A (nn::ui2d): 0x0292f060, 0x0292a500, 0x0292a1c0, 0x02929e10
//   - Group B (Havok/Phive): 0x0311cc80, 0x02f57ac0
//   - Group C (aal Worker): 0x02b87da0, 0x02b91690, 0x02b91780, 0x02b92ad0, 0x02bd5320
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact (fmaf used only for ARM64 fmla/fmadd).
// ZERO raw lwarx/stwcx. or __atomic_*_8 emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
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
#include "game_hot_hle_t15_ui_hk.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle.h"
#include "rt.h"
#include "acnh_render_trace.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, FP bitcast, AArch64 conversion, and call helpers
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
ACNH_ALWAYS_INLINE float t15_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact AArch64 fcvtzs w, s (saturating float32 -> int32, NaN -> 0).
ACNH_ALWAYS_INLINE int32_t t15_fcvtzs_i32_f32(float f) {
    if (__builtin_expect(f > -2147483648.0f && f < 2147483648.0f, 1)) {
        return (int32_t)f;
    }
    if (!(f == f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    return INT32_MIN;
}

// Exact AArch64 fcvtzs x, s (saturating float32 -> int64, NaN -> 0; fast-path avoids __fixsfdi on PPC32).
ACNH_ALWAYS_INLINE int64_t t15_fcvtzs_i64_f32(float f) {
    if (__builtin_expect(f > -2147483648.0f && f < 2147483648.0f, 1)) {
        return (int64_t)(int32_t)f;
    }
    if (!(f == f)) return 0;
    if (f >= 9223372036854775808.0f) return INT64_MAX;
    if (f <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)f;
}

// Exact AArch64 ucvtf s, x (fast-path avoids __floatundisf on PPC32 for values < 2^32).
ACNH_ALWAYS_INLINE float t15_ucvtf_f32_u64(uint64_t v) {
    if (__builtin_expect((v >> 32) == 0ull, 1)) {
        return (float)(uint32_t)v;
    }
    return (float)v;
}

// Exact 64-bit divisibility by 3 without __umoddi3 (2^32 == 1 mod 3).
ACNH_ALWAYS_INLINE int t15_is_div3_u64(uint64_t v) {
    uint32_t lo = (uint32_t)v;
    uint32_t hi = (uint32_t)(v >> 32);
    uint32_t s  = (lo % 3u) + (hi % 3u);
    return (s == 0u || s == 3u);
}

// Acquire/release atomic helpers using out-of-line cpu_atomics.c on Wii U (zero lwarx/stwcx. or __atomic_*_8).
ACNH_ALWAYS_INLINE uint64_t t15_lda64(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    return m_ld64(c->mem, a);
#else
    return lda64(c, (uint64_t)a);
#endif
}

ACNH_ALWAYS_INLINE void t15_stl64(Cpu *c, uint32_t a, uint64_t v) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st64(c->mem, a, v);
#else
    stl64(c, (uint64_t)a, v);
#endif
}

ACNH_ALWAYS_INLINE void t15_stl32(Cpu *c, uint32_t a, uint32_t v) {
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(c->mem, a, v);
#else
    stl32(c, (uint64_t)a, (uint64_t)v);
#endif
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t15_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Fast guest tail-call preserving caller's LR (c->x[30]).
ACNH_ALWAYS_INLINE void t15_tail_call(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

// ============================================================================
// Group A: nn::ui2d shared helpers
// ============================================================================

// Computes nn::util::detail::SinCosSampleTable scale factor:
//   (float)AngleIndexHalfRound / FloatDegree180
ACNH_ALWAYS_INLINE float ui2d_angle_scale(const uint8_t *m) {
    uint32_t half_ptr = m_ldp32(m, 0x043179e0u);
    uint32_t deg_ptr  = m_ldp32(m, 0x043178e0u);
    float    half_f   = (float)m_ld32(m, half_ptr);
    float    deg_f    = m_ldf32(m, deg_ptr);
    return half_f / deg_f;
}

// Looks up (e0 + e2*frac, e1 + e3*frac) from nn::util::detail::SinCosSampleTable.
ACNH_ALWAYS_INLINE void ui2d_sincos_est(const uint8_t *m, uint32_t tab_va,
                                        float angle_scaled,
                                        float *out_c, float *out_s) {
    const float inv_2p24 = u32_to_f32(0x33800000u); // 2^-24 ([0x039d5c7c])
    int64_t  idx64 = t15_fcvtzs_i64_f32(angle_scaled);
    uint32_t lo24  = (uint32_t)idx64 & 0xffffffu;
    uint32_t slot  = (uint32_t)((uint64_t)idx64 >> 24) & 0xffu;
    uint32_t entry = tab_va + (slot << 4);
    float    frac  = (float)lo24 * inv_2p24;
    float    e0    = m_ldf32(m, entry + 0u);
    float    e1    = m_ldf32(m, entry + 4u);
    float    e2    = m_ldf32(m, entry + 8u);
    float    e3    = m_ldf32(m, entry + 12u);
    *out_c = e0 + (e2 * frac);
    *out_s = e1 + (e3 * frac);
}

// Computes exact ARM64 3x4 matrix product P * L matching 0x0292f204..0x0292f240 and 0x0292f3bc..0x0292f400:
//   for each row r in 0..2:
//     acc = L0 * P[r][0]; acc = fma(L1, P[r][1], acc); acc = fma(L2, P[r][2], acc);
//     out[r] = {0, 0, 0, P[r][3]} + acc;
ACNH_ALWAYS_INLINE void ui2d_mul_3x4_store(uint8_t *m, uint32_t dst_va, uint32_t p_va,
                                           const float l0[4], const float l1[4], const float l2[4]) {
    for (uint32_t r = 0u; r < 3u; r++) {
        uint32_t pr = p_va + (r << 4);
        uint32_t dr = dst_va + (r << 4);
        float p0 = m_ldf32(m, pr + 0u);
        float p1 = m_ldf32(m, pr + 4u);
        float p2 = m_ldf32(m, pr + 8u);
        float p3 = m_ldf32(m, pr + 12u);

        float a0 = fmaf(l2[0], p2, fmaf(l1[0], p1, l0[0] * p0));
        float a1 = fmaf(l2[1], p2, fmaf(l1[1], p1, l0[1] * p0));
        float a2 = fmaf(l2[2], p2, fmaf(l1[2], p1, l0[2] * p0));
        float a3 = fmaf(l2[3], p2, fmaf(l1[3], p1, l0[3] * p0));

        m_stf32(m, dr + 0u,  0.0f + a0);
        m_stf32(m, dr + 4u,  0.0f + a1);
        m_stf32(m, dr + 8u,  0.0f + a2);
        m_stf32(m, dr + 12u, p3   + a3);
    }
}

// Computes Material blob offset for shader/user-data parameters (0x0292a008..0x0292a094).
ACNH_ALWAYS_INLINE uint32_t ui2d_mat_shader_param_off(uint32_t b) {
    uint32_t w11 = (((b & 3u) << 4) + (b & 0x30u)) | ((b >> 6) & 8u);
    uint32_t w12 = ((b >> 4) & 0x1cu)
                 + ((b >> 8) & 0xcu)
                 + ((b >> 12) & 8u)
                 + ((b >> 12) & 1u) * 0xcu
                 + ((b >> 16) & 1u) * 0x1cu
                 + ((b >> 12) & 0x10u) * ((b >> 6) & 7u);
    uint32_t w10 = ((b >> 17) & 1u) * 0x74u + w12 + w11;
    uint32_t w13 = ((b >> 13) & 3u) + ((b >> 2) & 3u);
    return w13 * 0x14u + w10;
}

// ============================================================================
// 1. 0x0292f060: nn::ui2d::Pane::CalculateMtx(const DrawInfo &)
// ============================================================================

ACNH_HOT void hle_game_0292f060(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t pane     = (uint32_t)c->x[0];
    uint32_t drawInfo = (uint32_t)c->x[1];

    uint32_t parent     = m_ldp32(m, pane + 0x18u);
    uint32_t parent_mtx = (parent == 0u) ? m_ldp32(m, drawInfo + 0x08u) : (parent + 0x70u);

    float sx = m_ldf32(m, pane + 0x48u);
    float sy = m_ldf32(m, pane + 0x4cu);
    if (m_ld8(m, drawInfo + 0x1cu) != 0u && (m_ld8(m, pane + 0x58u) & 4u) != 0u) {
        sx = m_ldf32(m, drawInfo + 0x10u) * sx;
        sy = m_ldf32(m, drawInfo + 0x14u) * sy;
    }

    uint8_t orig = m_ld8(m, pane + 0x5bu);
    float   tx   = m_ldf32(m, pane + 0x30u);
    float   ty   = m_ldf32(m, pane + 0x34u);
    float   tz   = m_ldf32(m, pane + 0x38u);

    uint32_t orig_x = (uint32_t)(orig >> 4) & 3u;
    if (orig_x == 2u) {
        tx = tx + (m_ldf32(m, parent + 0x50u) * 0.5f);
    } else if (orig_x == 1u) {
        tx = tx + (m_ldf32(m, parent + 0x50u) * -0.5f);
    }

    uint32_t orig_y = (uint32_t)(orig >> 6);
    if (orig_y == 2u) {
        ty = ty + (m_ldf32(m, parent + 0x54u) * -0.5f);
    } else if (orig_y == 1u) {
        ty = ty + (m_ldf32(m, parent + 0x54u) * 0.5f);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // W22 diagnostic: detect giant / NaN pane inputs (rate-limited, ~zero cost on the fast path).
    {
        static uint32_t s_w22_giant_logs = 0u;
        float pw = m_ldf32(m, pane + 0x50u);
        float ph = m_ldf32(m, pane + 0x54u);
        float p00 = m_ldf32(m, parent_mtx + 0x00u);
        float p11 = m_ldf32(m, parent_mtx + 0x14u);
        if (__builtin_expect(!(fabsf(sx) < 40.0f) || !(fabsf(sy) < 40.0f) ||
                             !(fabsf(pw) < 8192.0f) || !(fabsf(ph) < 8192.0f) ||
                             !(fabsf(p00) < 40.0f) || !(fabsf(p11) < 40.0f), 0) &&
            s_w22_giant_logs < 48u) {
            s_w22_giant_logs++;
            LOG("[w22-pane] pane=%08x vt=%08x par=%08x sx=%g sy=%g w=%g h=%g p00=%g p11=%g t=(%g,%g) di1c=%u f58=%02x\n",
                pane, m_ldp32(m, pane), parent, (double)sx, (double)sy, (double)pw, (double)ph,
                (double)p00, (double)p11, (double)tx, (double)ty,
                (unsigned)m_ld8(m, drawInfo + 0x1cu), (unsigned)m_ld8(m, pane + 0x58u));
        }
    }
#endif

    float rx = m_ldf32(m, pane + 0x3cu);
    float ry = m_ldf32(m, pane + 0x40u);

    if (__builtin_expect(!(rx == 0.0f) || !(ry == 0.0f), 0)) {
        // 3D rotation path (0x0292f248..0x0292f404)
        float    rz     = m_ldf32(m, pane + 0x44u);
        float    ascale = ui2d_angle_scale(m);
        uint32_t tab    = m_ldp32(m, 0x043179e8u);
        float    cx, sx_a, cy, sy_a, cz, sz_a;
        // Exact operand order: rx * ascale, ascale * ry, ascale * rz
        ui2d_sincos_est(m, tab, rx * ascale, &cx, &sx_a);
        ui2d_sincos_est(m, tab, ascale * ry, &cy, &sy_a);
        ui2d_sincos_est(m, tab, ascale * rz, &cz, &sz_a);

        float cy_cz   = cy * cz;
        float cy_sz   = cy * sz_a;
        float sx_cy   = sx_a * cy;
        float cx_cz   = cx * cz;
        float cx_sz   = cx * sz_a;
        float cx_cy   = cx * cy;
        float sx_sy   = sx_a * sy_a;
        float sxsy_sz = sx_sy * sz_a;
        float sx_sz   = sx_a * sz_a;
        float sx_cz   = sx_a * cz;
        float sxsy_cz = sx_sy * cz;
        float sy_cxcz = sy_a * cx_cz;
        float sy_cxsz = sy_a * cx_sz;

        float l0[4], l1[4], l2[4];
        l0[0] = cy_cz * sx;
        l0[1] = (sxsy_cz - cx_sz) * sy;
        l0[2] = sx_sz + sy_cxcz;
        l0[3] = tx;

        l1[0] = cy_sz * sx;
        l1[1] = (sxsy_sz + cx_cz) * sy;
        l1[2] = sy_cxsz - sx_cz;
        l1[3] = ty;

        l2[0] = t15_fneg_f32(sy_a * sx);
        l2[1] = sx_cy * sy;
        l2[2] = cx_cy;
        l2[3] = tz;

        ui2d_mul_3x4_store(m, pane + 0x70u, parent_mtx, l0, l1, l2);
        return;
    }

    float rz = m_ldf32(m, pane + 0x44u);
    if (__builtin_expect(rz == 0.0f, 1)) {
        // Fast no-rotation path (0x0292f408..0x0292f4b0): pure scalar fmul + fadd
        for (uint32_t r = 0u; r < 3u; r++) {
            uint32_t pr = parent_mtx + (r << 4);
            uint32_t dr = pane + 0x70u + (r << 4);
            float    p0 = m_ldf32(m, pr + 0u);
            float    p1 = m_ldf32(m, pr + 4u);
            uint32_t p2_raw = m_ldraw32(m, pr + 8u);
            float    p2 = m_ldf32(m, pr + 8u);
            float    p3 = m_ldf32(m, pr + 12u);

            float o0 = sx * p0;
            float o1 = sy * p1;
            float t_yz = (ty * p1) + (tz * p2);
            float t_xyz = (tx * p0) + t_yz;
            float o3 = p3 + t_xyz;

            m_stf32(m, dr + 0u, o0);
            m_stf32(m, dr + 4u, o1);
            m_straw32(m, dr + 8u, p2_raw);
            m_stf32(m, dr + 12u, o3);
        }
        return;
    }

    // Z-only rotation path (0x0292f130..0x0292f244)
    float    ascale = ui2d_angle_scale(m);
    uint32_t tab    = m_ldp32(m, 0x043179e8u);
    float    cz, sz;
    ui2d_sincos_est(m, tab, rz * ascale, &cz, &sz);

    float l0[4], l1[4], l2[4];
    l0[0] = cz * sx;
    l0[1] = t15_fneg_f32(sz * sy);
    l0[2] = 0.0f;
    l0[3] = tx;

    l1[0] = sz * sx;
    l1[1] = cz * sy;
    l1[2] = 0.0f;
    l1[3] = ty;

    l2[0] = 0.0f;
    l2[1] = 0.0f;
    l2[2] = 1.0f;
    l2[3] = tz;

    ui2d_mul_3x4_store(m, pane + 0x70u, parent_mtx, l0, l1, l2);
}

// ============================================================================
// 2. 0x0292a500: nn::ui2d::Material::CalculateColors
// ============================================================================

ACNH_HOT void hle_game_0292a500(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t mat      = (uint32_t)c->x[0];
    uint32_t drawInfo = (uint32_t)c->x[1];

    uint32_t w9 = m_ld32(m, mat + 0x14u);
    if (__builtin_expect((w9 & 0x30000u) != 0u, 0)) {
        if ((w9 & 0x10000u) != 0u) {
            t15_tail_call(c, 0x0292b950ull);
        } else {
            t15_tail_call(c, 0x0292bf40ull);
        }
        return;
    }

    uint32_t dst = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
    if (dst != 0u) {
        dst += m_ld32(m, mat + 0x34u);
    }

    const float inv255 = u32_to_f32(0x3b808081u); // [0x039d5bd8]
    uint8_t     flg49  = m_ld8(m, mat + 0x49u);

    if ((w9 & 3u) == 0u) {
        if ((flg49 & 0x10u) != 0u) {
            uint32_t ext = m_ldp32(m, mat + 0x08u);
            m_straw32(m, dst + 0x00u, m_ldraw32(m, ext + 0x10u));
            m_straw32(m, dst + 0x04u, m_ldraw32(m, ext + 0x14u));
            m_straw32(m, dst + 0x08u, m_ldraw32(m, ext + 0x18u));
            m_straw32(m, dst + 0x0cu, m_ldraw32(m, ext + 0x1cu));
        } else {
            m_stf32(m, dst + 0x00u, (float)m_ld8(m, mat + 0x0cu) * inv255);
            m_stf32(m, dst + 0x04u, (float)m_ld8(m, mat + 0x0du) * inv255);
            m_stf32(m, dst + 0x08u, (float)m_ld8(m, mat + 0x0eu) * inv255);
            m_stf32(m, dst + 0x0cu, (float)m_ld8(m, mat + 0x0fu) * inv255);
        }
        m_st64(m, dst + 0x10u, 0ull);
        m_st64(m, dst + 0x18u, 0ull);
    } else {
        float wR, wG, wB, wA;
        if ((flg49 & 0x10u) != 0u) {
            uint32_t ext = m_ldp32(m, mat + 0x08u);
            wR = m_ldf32(m, ext + 0x10u);
            wG = m_ldf32(m, ext + 0x14u);
            wB = m_ldf32(m, ext + 0x18u);
            wA = m_ldf32(m, ext + 0x1cu);
        } else {
            wR = (float)m_ld8(m, mat + 0x0cu) * inv255;
            wG = (float)m_ld8(m, mat + 0x0du) * inv255;
            wB = (float)m_ld8(m, mat + 0x0eu) * inv255;
            wA = (float)m_ld8(m, mat + 0x0fu) * inv255;
        }

        float bR, bG, bB, bA;
        if ((flg49 & 0x08u) != 0u) {
            uint32_t ext = m_ldp32(m, mat + 0x08u);
            bR = m_ldf32(m, ext + 0x00u);
            bG = m_ldf32(m, ext + 0x04u);
            bB = m_ldf32(m, ext + 0x08u);
            bA = m_ldf32(m, ext + 0x0cu);
        } else {
            bR = (float)m_ld8(m, mat + 0x08u) * inv255;
            bG = (float)m_ld8(m, mat + 0x09u) * inv255;
            bB = (float)m_ld8(m, mat + 0x0au) * inv255;
            bA = (float)m_ld8(m, mat + 0x0bu) * inv255;
        }

        m_stf32(m, dst + 0x00u, wR - bR);
        m_stf32(m, dst + 0x04u, wG - bG);
        m_stf32(m, dst + 0x08u, wB - bB);
        m_stf32(m, dst + 0x10u, bR);
        m_stf32(m, dst + 0x14u, bG);
        m_stf32(m, dst + 0x18u, bB);

        float dA = wA - bA;
        flg49 = m_ld8(m, mat + 0x49u);
        if ((flg49 & 0x04u) != 0u) {
            const float eps = u32_to_f32(0x38d1b717u); // [0x039d5b54]
            float r = 1.0f / (dA + eps);
            m_stf32(m, dst + 0x0cu, r);
            m_stf32(m, dst + 0x1cu, t15_fneg_f32(bA * r));
        } else {
            m_stf32(m, dst + 0x0cu, dA);
            m_stf32(m, dst + 0x1cu, bA);
        }
    }

    w9 = m_ld32(m, mat + 0x14u);
    if ((w9 & 0x1c0u) == 0u) {
        return;
    }

    uint32_t w10 = w9 & 3u;
    if (w10 < 2u) {
        m_st32(m, dst + 0x80u, w10);
        return;
    }

    uint32_t cnt = (w9 >> 6) & 7u;
    uint32_t tev_mask = 0u;
    if (cnt != 0u) {
        uint32_t b10 = m_ld32(m, mat + 0x10u);
        uint32_t x12 = (((b10 & 3u) << 4) + (b10 & 0x30u)) | ((b10 >> 6) & 8u);
        uint32_t x13 = ((b10 >> 2) & 3u) * 0x14u + ((b10 >> 8) & 0xcu);
        uint32_t off = (((b10 >> 12) & 1u) * 0xcu + x13) + x12;
        uint32_t tev = m_ldp32(m, mat + 0x18u) + off;

        tev_mask = (m_ld8(m, tev + 0x01u) == 1u) ? 0x80u : 0u;
        if (cnt >= 2u) {
            if (m_ld8(m, tev + 0x05u) == 1u) tev_mask |= 0x8000u;
            if (cnt >= 3u) {
                if (m_ld8(m, tev + 0x09u) == 1u) tev_mask |= 0x800000u;
                if (cnt >= 4u) {
                    if (m_ld8(m, tev + 0x0du) == 1u) tev_mask |= 0x80000000u;
                    if (cnt >= 5u) {
                        if (m_ld8(m, tev + 0x11u) == 1u) tev_mask = 0xffffffffu;
                        if (cnt >= 6u) {
                            if (m_ld8(m, tev + 0x15u) == 1u) tev_mask = 0xffffffffu;
                            if (cnt >= 7u) {
                                if (m_ld8(m, tev + 0x19u) == 1u) tev_mask = 0xffffffffu;
                            }
                        }
                    }
                }
            }
        }
    }
    m_st32(m, dst + 0x80u, tev_mask);

    uint32_t b10 = m_ld32(m, mat + 0x10u);
    if ((b10 & 0x1000u) == 0u) {
        return;
    }

    // Indirect texture matrix (0x0292a7d0..0x0292a8d8)
    float    ascale = ui2d_angle_scale(m);
    uint32_t x11    = ((b10 >> 2) & 3u) * 0x14u + ((b10 >> 8) & 0xcu);
    uint32_t x13    = (((b10 & 3u) << 4) + (b10 & 0x30u)) | ((b10 >> 6) & 8u);
    uint32_t ind    = m_ldp32(m, mat + 0x18u) + x11 + x13;

    float rot = m_ldf32(m, ind + 0u);
    float sx  = m_ldf32(m, ind + 4u);
    float sy  = m_ldf32(m, ind + 8u);

    uint32_t tab = m_ldp32(m, 0x043179e8u);
    float    cv, sv;
    ui2d_sincos_est(m, tab, rot * ascale, &cv, &sv);

    m_st32(m, dst + 0x28u, 0u);
    m_st32(m, dst + 0x38u, 0u);

    float s6 = sx * cv;
    float s7 = sy * sv;
    float s1 = sx * sv;
    float s2 = sy * cv;

    float r00 = s6 + s6;
    float r01 = s7 * -2.0f;
    float r11 = s2 + s2;
    float r10 = s1 + s1;

    float r03 = (r01 * -0.5f) - (r00 * 0.5f);
    float r13 = (r11 * -0.5f) - (r10 * 0.5f);

    m_stf32(m, dst + 0x20u, r00);
    m_stf32(m, dst + 0x24u, r01);
    m_stf32(m, dst + 0x2cu, r03);
    m_stf32(m, dst + 0x30u, r10);
    m_stf32(m, dst + 0x34u, r11);
    m_stf32(m, dst + 0x3cu, r13);
}

// ============================================================================
// 3. 0x0292a1c0: nn::ui2d::Material::CalculateTexCoords
// ============================================================================

ACNH_HOT void hle_game_0292a1c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t mat      = (uint32_t)c->x[0];
    uint32_t drawInfo = (uint32_t)c->x[1];
    uint64_t a2       = c->x[2];
    uint64_t a3       = c->x[3];

    uint32_t w9 = m_ld32(m, mat + 0x14u);
    if ((w9 & 0x0cu) != 0u) {
        uint32_t t_srts  = (w9 >> 2) & 3u;
        uint32_t t_maps  = w9 & 3u;
        uint32_t n       = (t_maps < t_srts) ? t_maps : t_srts;
        int32_t  max_tex = (int8_t)m_ld8(m, drawInfo + 0x18du);
        uint32_t count   = ((int32_t)n > max_tex) ? (uint32_t)max_tex : n;

        if (count != 0u) {
            float    ascale = ui2d_angle_scale(m);
            uint32_t tab    = m_ldp32(m, 0x043179e8u);

            for (uint32_t i = 0u; i < count; i++) {
                uint32_t b10     = m_ld32(m, mat + 0x10u);
                uint32_t tex_off = (b10 & 3u) << 4;
                uint32_t tcg_off = ((b10 >> 2) & 3u) * 0x14u + tex_off;
                uint32_t blob    = m_ldp32(m, mat + 0x18u);
                uint8_t  gtype   = m_ld8(m, blob + tcg_off + (i << 4) + 1u);

                if ((uint32_t)(uint8_t)(gtype - 5u) < 2u) {
                    uint32_t cb = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
                    if (cb != 0u) cb += m_ld32(m, mat + 0x30u);
                    if (i <= 2u) {
                        uint32_t r0 = cb + 0x70u + (i << 5);
                        uint32_t r1 = cb + 0x80u + (i << 5);
                        m_st64(m, r0 + 0u, 0x000000003f800000ull);
                        m_st64(m, r0 + 8u, 0ull);
                        m_st64(m, r1 + 0u, 0xbf80000000000000ull);
                        m_st64(m, r1 + 8u, 0x3f80000000000000ull);
                    }
                } else {
                    uint32_t srt = blob + tex_off + i * 0x14u;
                    float    tx  = m_ldf32(m, srt + 0u);
                    float    ty  = m_ldf32(m, srt + 4u);
                    float    rot = m_ldf32(m, srt + 8u);
                    float    sx  = m_ldf32(m, srt + 12u);
                    float    sy  = m_ldf32(m, srt + 16u);

                    float cv, sv;
                    ui2d_sincos_est(m, tab, rot * ascale, &cv, &sv);

                    uint32_t cb = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
                    if (cb != 0u) cb += m_ld32(m, mat + 0x30u);

                    if (i <= 2u) {
                        uint32_t r0 = cb + 0x70u + (i << 5);
                        uint32_t r1 = cb + 0x80u + (i << 5);

                        float s17   = sx * sv;
                        float s19   = sx * cv;
                        float s20   = sy * cv;
                        float s7_a  = ty + 0.5f;
                        float s24_a = s17 * 0.5f;
                        float s21   = sy * sv;
                        float s6_a  = tx + 0.5f;
                        float s22   = s19 * 0.5f;
                        float s6_b  = s6_a - s22;
                        float s7_b  = s7_a - s24_a;
                        float s24_b = s20 * 0.5f;
                        float s20_b = s21 * 0.5f;
                        float s7_c  = s24_b - s7_b;

                        float m01 = t15_fneg_f32(sy * sv);
                        float m03 = s20_b + s6_b;
                        float m10 = t15_fneg_f32(sx * sv);
                        float m11 = t15_fneg_f32(sy * cv);
                        float m13 = s7_c + 1.0f;

                        m_stf32(m, r0 + 0u,  s19);
                        m_stf32(m, r0 + 4u,  m01);
                        m_st32(m,  r0 + 8u,  0u);
                        m_stf32(m, r0 + 12u, m03);
                        m_stf32(m, r1 + 0u,  m10);
                        m_stf32(m, r1 + 4u,  m11);
                        m_st32(m,  r1 + 8u,  0u);
                        m_stf32(m, r1 + 12u, m13);
                    }
                }
            }
        }
        w9 = m_ld32(m, mat + 0x14u);
    }

    if ((w9 & 0x30u) == 0u) {
        m_st8(m, drawInfo + 0x188u, 0xffu);
    } else {
        uint32_t n_tcg = (w9 >> 4) & 3u;
        for (uint32_t k = 0u; k < n_tcg; k++) {
            uint32_t b10     = m_ld32(m, mat + 0x10u);
            uint32_t tcg_off = ((b10 & 3u) << 4) + ((b10 >> 2) & 3u) * 0x14u;
            uint8_t  src_id  = m_ld8(m, m_ldp32(m, mat + 0x18u) + tcg_off + (k << 4) + 1u);
            m_st8(m, drawInfo + 0x188u + k, src_id);
        }
        for (uint32_t k = n_tcg; k < 3u; k++) {
            m_st8(m, drawInfo + 0x188u + k, 0xffu);
        }
    }

    c->x[0] = (uint64_t)mat;
    c->x[1] = (uint64_t)drawInfo;
    c->x[2] = a2;
    c->x[3] = a3;
    t15_tail_call(c, 0x0292a8e0ull);
}

// ============================================================================
// 4. 0x02929e10: nn::ui2d::Material::SetupConstantBuffer
// ============================================================================

ACNH_HOT void hle_game_02929e10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t mat      = (uint32_t)c->x[0];
    uint32_t drawInfo = (uint32_t)c->x[1];
    uint32_t alpha    = (uint32_t)c->x[2];
    uint32_t a3       = (uint32_t)c->x[3];
    uint32_t a4       = (uint32_t)c->x[4];
    uint64_t a5       = c->x[5];
    uint64_t a6       = c->x[6];
    uint64_t a7       = c->x[7];
    uint16_t arg8     = m_ld16(m, (uint32_t)c->sp);

    uint8_t flg49 = m_ld8(m, mat + 0x49u);
    if ((flg49 & 2u) == 0u) {
        m_st8(m, drawInfo + 0x18du, (uint8_t)(m_ld8(m, mat + 0x14u) & 3u));
    }
    m_st8(m, drawInfo + 0x18bu, 0u);

    uint32_t hi48 = (uint32_t)(m_ld8(m, mat + 0x48u) >> 4);
    if (hi48 == 0xfu) {
        uint32_t h4a = (uint32_t)m_ld16(m, mat + 0x4au);
        uint32_t q   = h4a / 3u;
        uint32_t nv  = q * 3u + a3;
        m_st16(m, mat + 0x4au, (uint16_t)nv);
    } else {
        if (m_ld64(m, mat + 0x20u) == 0ull) {
            m_st64(m, mat + 0x20u, m_ld64(m, drawInfo + 0xb8u));
        }
        m_st16(m, mat + 0x4au, (uint16_t)(a3 * 14u + hi48));
    }

    uint32_t cb_base = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
    uint32_t cb      = (cb_base != 0u) ? (cb_base + m_ld32(m, mat + 0x30u)) : 0u;

    if (a3 == 1u) {
        const uint64_t ff255 = 0x437f0000437f0000ull;
        m_st64(m, cb + 0x1d0u, ff255);
        m_st64(m, cb + 0x1d8u, ff255);
        m_st64(m, cb + 0x1e0u, ff255);
        m_st64(m, cb + 0x1e8u, ff255);
        m_st64(m, cb + 0x1f0u, ff255);
        m_st64(m, cb + 0x1f8u, ff255);
        m_st64(m, cb + 0x200u, ff255);
        m_st64(m, cb + 0x208u, ff255);
    }

    m_st64(m, cb + 0xd0u, 0x3b8080813b808081ull);
    m_st32(m, cb + 0xd8u, 0x3b808081u);
    float a_norm = (float)(alpha & 0xffu) * u32_to_f32(0x37810183u); // [0x039d61c4]
    m_stf32(m, cb + 0xdcu, a_norm);

    // Inline 0x02916e60(drawInfo, cb): raw 64-byte copy from drawInfo+0x10 to cb+0x00.
    memcpy(m + cb, m + drawInfo + 0x10u, 64u);

    if ((a4 & 1u) != 0u) {
        m_st32(m, cb + 0x22cu, 0u);
    }

    // Direct C call to 0x0292a1c0 (Material::CalculateTexCoords).
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02929f70ull;
        c->x[0]  = (uint64_t)mat;
        c->x[1]  = (uint64_t)drawInfo;
        c->x[2]  = a5;
        c->x[3]  = a6;
        hle_game_0292a1c0(c);
        c->x[30] = saved_lr;
    }

    // Texture 0 inverse dimensions if textures enabled and active count >= 1.
    if ((m_ld8(m, mat + 0x14u) & 3u) != 0u && (int8_t)m_ld8(m, drawInfo + 0x18du) >= 1) {
        uint32_t cb2_base = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
        uint32_t cb2      = (cb2_base != 0u) ? (cb2_base + m_ld32(m, mat + 0x30u)) : 0u;
        uint32_t tex_obj  = m_ldp32(m, m_ldp32(m, mat + 0x18u) + 8u);
        if (tex_obj != 0u) {
            uint64_t vtbl = m_ld64(m, tex_obj);
            uint64_t vfn  = m_ld64(m, (uint32_t)vtbl + 0x20u);
            c->sp -= 16ull;
            uint32_t ret_slot = (uint32_t)c->sp;
            c->x[0] = (uint64_t)tex_obj;
            c->x[8] = (uint64_t)ret_slot;
            t15_call(c, vfn, 0x02929fb8ull);
            uint16_t tw = m_ld16(m, ret_slot + 0u);
            uint16_t th = m_ld16(m, ret_slot + 2u);
            c->sp += 16ull;

            m_stf32(m, cb2 + 0x1c0u, 1.0f / (float)tw);
            m_stf32(m, cb2 + 0x1c4u, 1.0f / (float)th);
            m_st64(m,  cb2 + 0x1c8u, 0ull);
        }
    }

    // Direct C call to 0x0292a500 (Material::CalculateColors).
    if ((flg49 & 2u) == 0u) {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02929ffcull;
        c->x[0]  = (uint64_t)mat;
        c->x[1]  = (uint64_t)drawInfo;
        c->x[2]  = a7;
        c->x[3]  = (uint64_t)arg8;
        c->x[4]  = a6;
        hle_game_0292a500(c);
        c->x[30] = saved_lr;
    }

    // Shader/user-data parameter updates (0x02929ffc..0x0292a158) with inlined 0x0294a180.
    uint32_t w8 = m_ld32(m, mat + 0x14u);
    if ((w8 & 0xc0000u) != 0u) {
        uint32_t base27   = m_ldp32(m, mat + 0x18u) + ui2d_mat_shader_param_off(m_ld32(m, mat + 0x10u)) + 0x18u;
        uint32_t i        = 0u;
        uint32_t byte_off = 0u;
        do {
            uint32_t target = m_ldp32(m, base27 + byte_off);
            if (target != 0u) {
                uint32_t pbase = m_ldp32(m, mat + 0x18u) + ui2d_mat_shader_param_off(m_ld32(m, mat + 0x10u));
                float    val   = m_ldf32(m, pbase + byte_off);
                // Inline 0x0294a180(target, val)
                if (!(m_ldf32(m, target + 0x150u) == val)) {
                    m_stf32(m, target + 0x150u, val);
                    m_st8(m, target + 0x158u, (uint8_t)(m_ld8(m, target + 0x158u) | 1u));
                }
                uint32_t target2 = m_ldp32(m, base27 + byte_off);
                m_st8(m, target2 + 0x158u, (uint8_t)(m_ld8(m, target2 + 0x158u) | 2u));
                w8 = m_ld32(m, mat + 0x14u);
            }
            i++;
            byte_off += 0x20u;
        } while (i < ((w8 >> 18) & 3u));
    }

    uint8_t lo = m_ld8(m, drawInfo + 0x18du) & 0x0fu;
    uint8_t v48 = m_ld8(m, mat + 0x48u);
    m_st8(m, mat + 0x48u, (uint8_t)((v48 & 0xf0u) | lo));
#ifndef GAME_HOT_HLE_STANDALONE
    if (acnh_render_trace_active()) {
        uint32_t trace_base = m_ldp32(m, m_ldp32(m, drawInfo + 0xc8u) + 0x38u);
        uint32_t trace_cb = trace_base ? trace_base + m_ld32(m, mat + 0x30u) : 0u;
        if (trace_cb >= GUEST_LO && trace_cb <= GUEST_HI - 0x240u)
            acnh_render_trace_emit(6u, mat, drawInfo, 0u, trace_cb, m + trace_cb, 0x240u);
    }
#endif

}

// ============================================================================
// Group B: Havok / Phive
// ============================================================================

// 5. 0x0311cc80: Havok cloth inverse-transpose matrix loop
// Inlines 0x02fcbfd0 (hkTransform inverse) + 0x0301aeb0 (4x4 transpose) directly in native FP registers.
ACNH_HOT void hle_game_0311cc80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];

    int32_t cap = (int32_t)(m_ld32(m, obj + 0x34u) & 0x3fffffffu);
    int32_t cnt = (int32_t)m_ld32(m, obj + 0x20u);

    if (cap < cnt) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x043275e8u));
        c->x[1] = (uint64_t)(uint32_t)cnt;
        c->x[2] = 0x40ull;
        c->x[3] = m_ld64(m, obj + 0x28u);
        c->x[4] = (uint64_t)m_ld32(m, obj + 0x30u);
        c->x[5] = (uint64_t)(obj + 0x34u);
        t15_call(c, 0x02f6c750ull, 0x0311cce8ull);
        m_st64(m, obj + 0x28u, c->x[0]);
    }

    if ((int32_t)m_ld32(m, obj + 0x30u) != cnt) {
        m_st32(m, obj + 0x30u, (uint32_t)cnt);
    }

    if (cnt < 1) {
        return;
    }

    uint32_t q0_va = m_ldp32(m, 0x043275e0u) + 0x230u;
    uint32_t q0_w0 = m_ldraw32(m, q0_va + 0u);
    uint32_t q0_w1 = m_ldraw32(m, q0_va + 4u);
    uint32_t q0_w2 = m_ldraw32(m, q0_va + 8u);
    uint32_t q0_w3 = m_ldraw32(m, q0_va + 12u);

    uint32_t dst_base = m_ldp32(m, obj + 0x28u);
    uint32_t src_base = m_ldp32(m, obj + 0x18u);

    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t off = i << 6;
        uint32_t s   = src_base + off;
        uint32_t d   = dst_base + off;

        uint32_t a0_raw = m_ldraw32(m, s + 0x00u);
        uint32_t a1_raw = m_ldraw32(m, s + 0x04u);
        uint32_t a2_raw = m_ldraw32(m, s + 0x08u);
        uint32_t b0_raw = m_ldraw32(m, s + 0x10u);
        uint32_t b1_raw = m_ldraw32(m, s + 0x14u);
        uint32_t b2_raw = m_ldraw32(m, s + 0x18u);
        uint32_t c0_raw = m_ldraw32(m, s + 0x20u);
        uint32_t c1_raw = m_ldraw32(m, s + 0x24u);
        uint32_t c2_raw = m_ldraw32(m, s + 0x28u);

        float a0 = m_ldf32(m, s + 0x00u);
        float a1 = m_ldf32(m, s + 0x04u);
        float a2 = m_ldf32(m, s + 0x08u);
        float b0 = m_ldf32(m, s + 0x10u);
        float b1 = m_ldf32(m, s + 0x14u);
        float b2 = m_ldf32(m, s + 0x18u);
        float c0 = m_ldf32(m, s + 0x20u);
        float c1 = m_ldf32(m, s + 0x24u);
        float c2 = m_ldf32(m, s + 0x28u);

        float nt0 = t15_fneg_f32(m_ldf32(m, s + 0x30u));
        float nt1 = t15_fneg_f32(m_ldf32(m, s + 0x34u));
        float nt2 = t15_fneg_f32(m_ldf32(m, s + 0x38u));

        // Exact 0x02fcbfd0 op order: (col2 * -t2) + ((col0 * -t0) + (col1 * -t1))
        float d03 = (a2 * nt2) + ((a0 * nt0) + (a1 * nt1));
        float d13 = (b2 * nt2) + ((b0 * nt0) + (b1 * nt1));
        float d23 = (c2 * nt2) + ((c0 * nt0) + (c1 * nt1));

        m_straw32(m, d + 0x00u, a0_raw);
        m_straw32(m, d + 0x04u, a1_raw);
        m_straw32(m, d + 0x08u, a2_raw);
        m_stf32(m,   d + 0x0cu, d03);

        m_straw32(m, d + 0x10u, b0_raw);
        m_straw32(m, d + 0x14u, b1_raw);
        m_straw32(m, d + 0x18u, b2_raw);
        m_stf32(m,   d + 0x1cu, d13);

        m_straw32(m, d + 0x20u, c0_raw);
        m_straw32(m, d + 0x24u, c1_raw);
        m_straw32(m, d + 0x28u, c2_raw);
        m_stf32(m,   d + 0x2cu, d23);

        m_straw32(m, d + 0x30u, q0_w0);
        m_straw32(m, d + 0x34u, q0_w1);
        m_straw32(m, d + 0x38u, q0_w2);
        m_straw32(m, d + 0x3cu, q0_w3);
    }
}

// 6. 0x02f57ac0: phive skeleton bone-transform getter (tail-calls HLE 0x02f57b20)
ACNH_HOT void hle_game_02f57ac0(Cpu *c) {
    const uint8_t *m       = c->mem;
    uint32_t       skel    = (uint32_t)c->x[0];
    uint32_t       idx_u   = (uint32_t)c->x[1];
    int64_t        idx_s   = (int64_t)(int32_t)idx_u;

    uint32_t n_flags   = m_ld32(m, skel + 0x30u);
    uint64_t flags_ptr = m_ld64(m, skel + 0x38u);
    uint32_t flag_va   = (n_flags > idx_u) ? (uint32_t)(flags_ptr + (uint64_t)idx_s) : (uint32_t)flags_ptr;

    if ((m_ld8(m, flag_va) & 2u) != 0u) {
#ifdef GAME_HOT_HLE_STANDALONE
        t15_tail_call(c, 0x02f57b20ull);
#else
        hle_game_02f57b20(c);
#endif
        return;
    }

    uint32_t n_xf   = m_ld32(m, skel + 0x20u);
    uint64_t xf_ptr = m_ld64(m, skel + 0x28u);
    c->x[0] = (n_xf > idx_u) ? (xf_ptr + (uint64_t)(idx_s * 0x1cll)) : xf_ptr;
}

// ============================================================================
// Group C: aal / Audio Worker
// ============================================================================

// Exact ARM64 non-negative float combine helper used across 0x02b87da0:
//   if (b < 0 || isnan(b)) return a;
//   if (a < 0)             return b;
//   return b * a;
ACNH_ALWAYS_INLINE float aal_combine_nonneg(float a, float b) {
    if (!(b >= 0.0f)) return a;
    if (a < 0.0f) return b;
    return b * a;
}

// 7. 0x02b87da0: aal param combine (pure leaf; elides 3 calls to no-op 0x02b82140)
ACNH_HOT void hle_game_02b87da0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t a   = (uint32_t)c->x[1];
    uint32_t b   = (uint32_t)c->x[2];

    m_stf32(m, dst + 0x08u, m_ldf32(m, a + 0x08u) * m_ldf32(m, b + 0x08u));
    m_stf32(m, dst + 0x0cu, aal_combine_nonneg(m_ldf32(m, a + 0x0cu), m_ldf32(m, b + 0x0cu)));
    m_stf32(m, dst + 0x10u, aal_combine_nonneg(m_ldf32(m, a + 0x10u), m_ldf32(m, b + 0x10u)));
    m_stf32(m, dst + 0x14u, aal_combine_nonneg(m_ldf32(m, a + 0x14u), m_ldf32(m, b + 0x14u)));
    m_stf32(m, dst + 0x18u, aal_combine_nonneg(m_ldf32(m, a + 0x18u), m_ldf32(m, b + 0x18u)));
    m_stf32(m, dst + 0x1cu, aal_combine_nonneg(m_ldf32(m, a + 0x1cu), m_ldf32(m, b + 0x1cu)));

    uint32_t d40 = m_ldp32(m, dst + 0x40u);
    if (d40 != 0u) {
        uint32_t a40 = m_ldp32(m, a + 0x40u);
        uint32_t b40 = m_ldp32(m, b + 0x40u);
        // 0x02b82140 is a 1-instruction `ret` no-op.
        m_stf32(m, d40 + 0x10u, aal_combine_nonneg(m_ldf32(m, a40 + 0x10u), m_ldf32(m, b40 + 0x10u)));

        int32_t n = (int32_t)m_ld32(m, d40);
        if (n >= 1) {
            uint32_t i = 0u;
            do {
                uint32_t bn   = m_ld32(m, b40);
                uint32_t bbuf = m_ldp32(m, b40 + 8u);
                float    bv   = m_ldf32(m, bbuf + ((i < bn) ? (i << 2) : 0u));

                uint32_t an   = m_ld32(m, a40);
                uint32_t abuf = m_ldp32(m, a40 + 8u);
                float    av   = m_ldf32(m, abuf + ((i < an) ? (i << 2) : 0u));

                float    rv   = aal_combine_nonneg(av, bv);
                uint32_t dbuf = m_ldp32(m, d40 + 8u);
                m_stf32(m, dbuf + ((i < (uint32_t)n) ? (i << 2) : 0u), rv);

                n = (int32_t)m_ld32(m, d40);
                i++;
            } while ((int64_t)i < (int64_t)n);
        }

        if (m_ld8(m, b + 0x48u) != 0u) {
            m_st8(m,  dst + 0x48u, 1u);
            m_st8(m,  dst + 0x49u, m_ld8(m, b + 0x49u));
            m_st16(m, dst + 0x4au, m_ld16(m, b + 0x4au));
        } else {
            m_st8(m,  dst + 0x48u, m_ld8(m, a + 0x48u));
            m_st8(m,  dst + 0x49u, m_ld8(m, a + 0x49u));
            m_st16(m, dst + 0x4au, m_ld16(m, a + 0x4au));
        }
    }

    m_stf32(m, dst + 0x20u, m_ldf32(m, a + 0x20u) * m_ldf32(m, b + 0x20u));
    m_stf32(m, dst + 0x24u, m_ldf32(m, a + 0x24u) + m_ldf32(m, b + 0x24u));
    m_stf32(m, dst + 0x28u, m_ldf32(m, a + 0x28u) + m_ldf32(m, b + 0x28u));

    uint32_t v2c = m_ld32(m, b + 0x2cu);
    if ((v2c & 0x80000000u) != 0u) {
        v2c = m_ld32(m, a + 0x2cu);
    }
    m_st32(m, dst + 0x2cu, v2c);

    m_stf32(m, dst + 0x30u, m_ldf32(m, a + 0x30u) + m_ldf32(m, b + 0x30u));
    m_st32(m,  dst + 0x34u, m_ld32(m, b + 0x34u) + m_ld32(m, a + 0x34u));
    m_stf32(m, dst + 0x38u, m_ldf32(m, a + 0x38u) + m_ldf32(m, b + 0x38u));
}

// 8. 0x02b92ad0: aal elapsed audio frame updater
ACNH_HOT void hle_game_02b92ad0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t sys  = m_ldp32(m, self);
    uint64_t prev = t15_lda64(c, sys + 8u);

    sys = m_ldp32(m, self);
    c->x[0] = (uint64_t)(sys + 0x98u);
    t15_call(c, 0x03210900ull, 0x02b92af8ull); // nn::audio::GetAudioRendererElapsedFrameCount
    uint64_t cur = c->x[0];

    sys = m_ldp32(m, self);
    t15_stl64(c, sys + 8u, cur);

    sys = m_ldp32(m, self);
    t15_stl32(c, sys + 4u, (uint32_t)cur - (uint32_t)prev);

    sys = m_ldp32(m, self);
    uint32_t obj1b8 = m_ldp32(m, sys + 0x1b8u);
    if (obj1b8 != 0u) {
        uint64_t v = t15_lda64(c, sys + 8u);
        c->x[0] = (uint64_t)obj1b8;
        c->x[1] = v;
        t15_tail_call(c, 0x02b99280ull);
    }
}

// 9. 0x02b91780: aal::drainCmdQueue (inlines memmove, elides no-op 0x02b92be0/0x02b92bf0)
ACNH_HOT void hle_game_02b91780(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t queue = (uint32_t)c->x[0];
    if (queue == 0u) {
        return;
    }

    uint64_t sys_ptr = m_ld64(m, m_ldp32(m, 0x0431b670u));
    c->sp -= 16ull;
    uint32_t ctx_va = (uint32_t)c->sp;
    m_st64(m, ctx_va, sys_ptr);
    // 0x02b92be0 is a 1-instruction `ret` no-op.

    int32_t cnt = (int32_t)m_ld32(m, queue);
    while (cnt >= 1) {
        uint32_t arr        = m_ldp32(m, queue + 8u);
        uint64_t cmd        = m_ld64(m, arr);
        int32_t  move_bytes = (cnt << 3) - 8;
        if (move_bytes > 0) {
            memmove(m + arr, m + arr + 8u, (size_t)move_bytes);
        }
        m_st32(m, queue, m_ld32(m, queue) - 1u);

        if (cmd == 0ull) {
            break;
        }
        // 0x02b92bf0 is a 1-instruction `ret` no-op.

        uint64_t vfn_exec = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)cmd) + 0x40u);
        c->x[0] = cmd;
        t15_call(c, vfn_exec, 0x02b91808ull);

        if ((c->x[0] & 1ull) != 0ull) {
            uint64_t vfn_done = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)cmd) + 0x10u);
            c->x[0] = cmd;
            t15_call(c, vfn_done, 0x02b9181cull);
        } else {
            uint64_t vfn_kind = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)cmd) + 0x38u);
            c->x[0] = cmd;
            t15_call(c, vfn_kind, 0x02b9183cull);
            uint32_t kind = (uint32_t)c->x[0];
            if (kind == 2u) {
                c->x[0] = (uint64_t)ctx_va;
                c->x[1] = cmd;
                t15_call(c, 0x02b92d50ull, 0x02b91858ull);
            } else if (kind == 3u) {
                c->x[0] = (uint64_t)ctx_va;
                c->x[1] = cmd;
                t15_call(c, 0x02b92dc0ull, 0x02b91874ull);
            }
        }
        cnt = (int32_t)m_ld32(m, queue);
    }

    // Inline 3-insn wrapper 0x02b92ff0(ctx_va, queue) -> 0x02b9ee30([[ctx_va]+0x190], queue).
    c->x[0] = m_ld64(m, m_ldp32(m, ctx_va) + 0x190u);
    c->x[1] = (uint64_t)queue;
    t15_call(c, 0x02b9ee30ull, 0x02b9188cull);

    c->sp += 16ull;
}

// Inline helper for 0x02b92b40 (prev_off=0x20, dt_off=0x28) and 0x02b92b90 (prev_off=0x10, dt_off=0x18).
ACNH_ALWAYS_INLINE void aal_update_frame_delta(Cpu *c, uint32_t ctx, uint32_t prev_off, uint32_t dt_off) {
    uint8_t *m    = c->mem;
    uint32_t s    = m_ldp32(m, ctx);
    uint64_t cur  = t15_lda64(c, s + 8u);
    s = m_ldp32(m, ctx);
    uint64_t prev = m_ld64(m, s + prev_off);
    uint64_t diff = (cur >= prev) ? (cur - prev) : (cur + ~prev);
    float    dt   = t15_ucvtf_f32_u64(diff) * u32_to_f32(0x3ba3d70au); // [0x039d6424] = 0.005f
    m_stf32(m, s + dt_off, dt);

    s = m_ldp32(m, ctx);
    uint64_t cur2 = t15_lda64(c, s + 8u);
    s = m_ldp32(m, ctx);
    m_st64(m, s + prev_off, cur2);
}

// 10. 0x02b91690: aal::System::calcAudioFrame
ACNH_HOT void hle_game_02b91690(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t ctx = (uint32_t)c->x[0];
    uint32_t sys = (uint32_t)c->x[1];

    // 1. Direct C call to 0x02b92ad0(ctx)
    {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02b916acull;
        c->x[0]  = (uint64_t)ctx;
        hle_game_02b92ad0(c);
        c->x[30] = saved_lr;
    }

    // 2. 0x02b92f90(ctx) -> 0x02b9f1c0(mgr, mgr+0x401b0) -> 0x02b91780(queue)
    {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, ctx) + 0x190u);
        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)(mgr + 0x401b0u);
        t15_call(c, 0x02b9f1c0ull, 0x02b916b4ull);
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02b916b8ull;
        hle_game_02b91780(c);
        c->x[30] = saved_lr;
    }

    // 3. Every 3rd frame: inline 0x02b92b40(ctx), 0x02b92fd0(ctx) -> 0x02b91780
    if (t15_is_div3_u64(t15_lda64(c, sys + 8u))) {
        aal_update_frame_delta(c, ctx, 0x20u, 0x28u);
        uint32_t mgr = m_ldp32(m, m_ldp32(m, ctx) + 0x190u);
        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)(mgr + 0x40228u);
        t15_call(c, 0x02b9f1c0ull, 0x02b916ecull);
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02b916f0ull;
        hle_game_02b91780(c);
        c->x[30] = saved_lr;
    }

    // 4. Inline 0x02b92b90(ctx), 0x02b92fb0(ctx) -> 0x02b91780
    aal_update_frame_delta(c, ctx, 0x10u, 0x18u);
    {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, ctx) + 0x190u);
        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)(mgr + 0x40200u);
        t15_call(c, 0x02b9f1c0ull, 0x02b91700ull);
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02b91704ull;
        hle_game_02b91780(c);
        c->x[30] = saved_lr;
    }

    // 5. Inline 4-insn wrapper 0x02b92aa0(ctx) -> 0x032108f0(a0, a1, s+0x98)
    {
        uint32_t s = m_ldp32(m, ctx);
        c->x[0] = m_ld64(m, s + 0x88u);
        c->x[1] = m_ld64(m, s + 0x90u);
        c->x[2] = (uint64_t)(s + 0x98u);
        t15_call(c, 0x032108f0ull, 0x02b9170cull);
    }

    // 6. 0x02b92ab0 is a 1-instruction `ret` no-op -> elided.
    // 7. 0x02b92a20(ctx)
    c->x[0] = (uint64_t)ctx;
    t15_call(c, 0x02b92a20ull, 0x02b91734ull);

    // 8. Every 3rd frame: 0x02b92f20(ctx)
    if (t15_is_div3_u64(t15_lda64(c, sys + 8u))) {
        c->x[0] = (uint64_t)ctx;
        t15_call(c, 0x02b92f20ull, 0x02b91758ull);
    }

    // 9. 0x02b92eb0(ctx)
    c->x[0] = (uint64_t)ctx;
    t15_call(c, 0x02b92eb0ull, 0x02b91760ull);

    // 10. Tail-call 3-insn wrapper 0x02b92ea0(ctx) -> 0x02b9efe0([[ctx]+0x190])
    c->x[0] = m_ld64(m, m_ldp32(m, ctx) + 0x190u);
    t15_tail_call(c, 0x02b9efe0ull);
}

// Inline helper for 0x02b89ee0 (20-insn effective volume getter).
ACNH_ALWAYS_INLINE float aal_effective_vol_02b89ee0(Cpu *c, uint32_t obj, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    float          v = m_ldf32(m, obj + 0xf4u) * m_ldf32(m, obj + 0xfcu);
    uint32_t       p1e8 = m_ldp32(m, obj + 0x1e8u);
    if (p1e8 != 0u) {
        return v * m_ldf32(m, p1e8 + 0x18u);
    }
    uint32_t p118 = m_ldp32(m, obj + 0x118u);
    if (p118 == 0u) {
        return v;
    }
    uint64_t vfn = m_ld64(m, (uint32_t)m_ld64(m, p118) + 0x48u);
    c->x[0] = (uint64_t)p118;
    t15_call(c, vfn, ret_lr);
    float s0 = le_ldf32(c->v[0].b);
    return v * s0;
}

// 11. 0x02bd5320: aal sound priority comparator (inlined 0x02b89ee0 fast-path)
ACNH_HOT void hle_game_02bd5320(Cpu *c) {
    uint32_t a = (uint32_t)c->x[0];
    uint32_t b = (uint32_t)c->x[1];
    if (a == 0u || b == 0u) {
        c->x[0] = 0ull;
        return;
    }

    const float scale = 255.0f; // [0x039d6060] = 0x437f0000
    float   va = aal_effective_vol_02b89ee0(c, a, 0x02bd5350ull);
    int32_t ia = t15_fcvtzs_i32_f32(va * scale);

    float   vb = aal_effective_vol_02b89ee0(c, b, 0x02bd5368ull);
    int32_t ib = t15_fcvtzs_i32_f32(vb * scale);

    uint32_t diff = (uint32_t)ib - (uint32_t)ia;
    if (diff != 0u) {
        c->x[0] = (uint64_t)diff;
        return;
    }

    float fa = m_ldf32(c->mem, a + 0x1cu);
    float fb = m_ldf32(c->mem, b + 0x1cu);
    c->x[0]  = (uint64_t)((fa > fb) ? 0xffffffffu : ((fa < fb) ? 1u : 0u));
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t15_ui_hk_table[] = {
    // Group A: nn::ui2d
    { 0x0292f060u, hle_game_0292f060, "game_0292f060_ui2d_Pane_CalculateMtx" },
    { 0x0292a500u, hle_game_0292a500, "game_0292a500_ui2d_Material_CalculateColors" },
    { 0x0292a1c0u, hle_game_0292a1c0, "game_0292a1c0_ui2d_Material_CalculateTexCoords" },
    { 0x02929e10u, hle_game_02929e10, "game_02929e10_ui2d_Material_SetupConstantBuffer" },
    // Group B: Havok / Phive
    { 0x0311cc80u, hle_game_0311cc80, "game_0311cc80_havok_cloth_inv_transpose" },
    { 0x02f57ac0u, hle_game_02f57ac0, "game_02f57ac0_phive_get_bone_xf" },
    // Group C: aal / Audio Worker
    { 0x02b87da0u, hle_game_02b87da0, "game_02b87da0_aal_combine_param" },
    { 0x02b91690u, hle_game_02b91690, "game_02b91690_aal_System_calcAudioFrame" },
    { 0x02b91780u, hle_game_02b91780, "game_02b91780_aal_drainCmdQueue" },
    { 0x02b92ad0u, hle_game_02b92ad0, "game_02b92ad0_aal_update_elapsed_frames" },
    { 0x02bd5320u, hle_game_02bd5320, "game_02bd5320_aal_compare_sound_prio" },
};

const uint32_t g_game_hot_hle_t15_ui_hk_count =
    (uint32_t)(sizeof(g_game_hot_hle_t15_ui_hk_table) / sizeof(g_game_hot_hle_t15_ui_hk_table[0]));

const GameHotHleEntry *game_hot_hle_t15_ui_hk_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t15_ui_hk_count;
    }
    return g_game_hot_hle_t15_ui_hk_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_ui_trace.inc"

void game_hot_hle_t15_ui_hk_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t15_ui_hk_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t15_ui_hk_table[i].guest_pc,
                     g_game_hot_hle_t15_ui_hk_table[i].fn,
                     g_game_hot_hle_t15_ui_hk_table[i].name);
    }
    ui_trace_register();
}
#endif
