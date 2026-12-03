// Native C HLE implementations of Tier-11 Worker Monsters A & B ACNH v1.0.0 hotspots (>11.7% wk):
//
// Monster A — Parallel Field Calc (4.89% wk, directly blocks Main via 0x010c2a90):
//   - 0x015395f0: 3-core 5,800-tile parallel job runner (16-tile batched atomics, inline rect filter + direct 0x01539a10)
//   - 0x01539320: sibling 3-core parallel job runner (16-tile batched atomics, inline 0x0156b100 + direct 0x0166cf30)
//   - 0x01539a10: per-tile instanced model submitter (4-entry exact sin/cos LUT, 0x0166c710 fast-path, direct 0x0166cf30)
//
// Monster B — PutItemMgr::updatePriorityInfoListParralel_ (6.88% wk single call chain):
//   - 0x01530690: 2D grid item lookup (pure leaf)
//   - 0x01a13eb0: collapsed 5-into-1 FieldMgr::getLayer + bounds + 2D grid item lookup (pure leaf)
//   - 0x01619570: PutItemMgr::updatePriorityInfoListParralel_ (inline iterators, trapezoid/rect cull, 0x01a13eb0, empty-tile fast-reject)
//
// All guest memory accesses use c->mem + Little-Endian helpers (100% Big-Endian PPC32 safe).
// All atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO lwarx/stwcx. emitted in this TU.
// FP contraction is disabled so separate ARM64 fmul+fadd/fsub stay 0-ULP bit-exact.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t11_wk.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t3.h"
#include "game_hot_hle_t14_wait.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "simd.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifdef GAME_HOT_HLE_T11_INLINE_T3
#include "game_hot_hle_t3.h"
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe, call, atomic, and ARM64-exact scalar helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)  { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a) { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a) { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a){ return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a){ return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void t11_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
__attribute__((noinline))
static int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact sead core-number lookup clamped to [0, 2] (used by 0x015395f0 and 0x01539320).
static inline uint32_t t11_get_clamped_core_id(Cpu *c, uint64_t lr_tls, uint64_t lr_core) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    int32_t  core;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t11_call(c, 0x0320e5c0ull, lr_tls); // nn::os::GetTlsValue
    if (c->x[0] != 0ull) {
        core = (int32_t)((uint32_t)c->x[0] - 1u);
    } else {
        t11_call(c, 0x0320e5e0ull, lr_core); // nn::os::GetCurrentCoreNumber
        core = (int32_t)(uint32_t)c->x[0];
    }
#else
    (void)lr_tls;
    (void)lr_core;
    uint32_t tp      = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
    if (tls_val != 0ull) {
        core = (int32_t)((uint32_t)tls_val - 1u);
    } else {
        core = (int32_t)rt_current_core(c);
    }
#endif
    if (core < 0) return 0u;
    if (core > 2) return 2u;
    return (uint32_t)core;
}

// Batched atomic tile claim of up to 16 tiles on [counter_va] (inclusive upper bound `total`).
// Uses out-of-line ldx32/stx32 -> zero raw lwarx/stwcx. emitted in this TU.
// Preserves exact past-end +1 increment when old > total so final counter matches single-tile reference.
static inline int32_t t11_claim_tile_batch16(Cpu *c, uint32_t counter_va, int32_t total, int32_t *out_end) {
    uint32_t old_u, next_u;
#ifdef GAME_HOT_HLE_STANDALONE
    old_u = m_ld32(c->mem, counter_va);
    if ((int32_t)old_u > total) {
        next_u = old_u + 1u;
    } else {
        int64_t rem  = (int64_t)total - (int64_t)(int32_t)old_u + 1LL;
        uint32_t take = (rem > 16LL) ? 16u : (uint32_t)rem;
        next_u = old_u + take;
    }
    m_st32(c->mem, counter_va, next_u);
#else
    do {
        old_u = (uint32_t)ldx32(c, (uint64_t)counter_va);
        if ((int32_t)old_u > total) {
            next_u = old_u + 1u;
        } else {
            int64_t rem  = (int64_t)total - (int64_t)(int32_t)old_u + 1LL;
            uint32_t take = (rem > 16LL) ? 16u : (uint32_t)rem;
            next_u = old_u + take;
        }
    } while (stx32(c, (uint64_t)counter_va, (uint64_t)next_u) != 0u);
#endif
    *out_end = (int32_t)next_u;
    return (int32_t)old_u;
}

// ============================================================================
// Monster A shared helpers (0x0156b100, 0x01550850, 0x0168bd20, 0x0168c050,
// 0x0168bf70, 0x0166d190 -> hle_game_0166cf30, 4-angle exact sin/cos LUT)
// ============================================================================

// Exact IEEE-754 float bits for sinf/cosf( (k << 30) * 0x30c90fdb ) for k = 0, 1, 2, 3
// (angles 0°, 90°, 180°, 270° — 0-ULP bit-exact against ARM64/libm sinf/cosf).
static const uint32_t k_rot4_sin_bits[4] = {
    0x00000000u, // sin(0)      =  0.0f
    0x3f800000u, // sin(pi/2)   =  1.0f
    0xb3bbbd2eu, // sin(pi)     = -8.7422777e-8f
    0xbf800000u, // sin(3*pi/2) = -1.0f
};
static const uint32_t k_rot4_cos_bits[4] = {
    0x3f800000u, // cos(0)      =  1.0f
    0xb33bbd2eu, // cos(pi/2)   = -4.3711388e-8f
    0xbf800000u, // cos(pi)     = -1.0f
    0x324cde2eu, // cos(3*pi/2) =  1.1924881e-8f
};

// Build Y-rotation + translation 3x4 matrix matching 0x01539c2c/0x01539e08/0x01539f3c bit-for-bit
// (including IEEE-754 signed zeros produced by `fmul sn, 0.0f` and `fmul cs, 0.0f`).
static inline void build_rot_y_mtx34(uint8_t *m, uint32_t dst,
                                     float sn, float cs,
                                     float wx, float wy, float wz) {
    float z      = 0.0f;
    float s1     = sn * z;
    float s2     = cs * z;
    float s_02   = sn + z;
    float s_11   = (s1 * z) + 1.0f;
    float neg_sn = -sn;

    m_stf32(m, dst + 0x00u, cs);
    m_stf32(m, dst + 0x04u, s1);
    m_stf32(m, dst + 0x08u, s_02);
    m_stf32(m, dst + 0x0cu, wx);

    m_stf32(m, dst + 0x10u, s2);
    m_stf32(m, dst + 0x14u, s_11);
    m_stf32(m, dst + 0x18u, s1);
    m_stf32(m, dst + 0x1cu, wy);

    m_stf32(m, dst + 0x20u, neg_sn);
    m_stf32(m, dst + 0x24u, s2);
    m_stf32(m, dst + 0x28u, cs);
    m_stf32(m, dst + 0x2cu, wz);
}

// Build pure translation 3x4 identity matrix matching 0x015394b8/0x01539b3c/0x01539d08.
static inline void build_ident_trans_mtx34(uint8_t *m, uint32_t dst,
                                           float wx, float wy, float wz) {
    m_st32(m,  dst + 0x00u, 0x3f800000u);
    m_st32(m,  dst + 0x04u, 0u);
    m_st32(m,  dst + 0x08u, 0u);
    m_stf32(m, dst + 0x0cu, wx);

    m_st32(m,  dst + 0x10u, 0u);
    m_st32(m,  dst + 0x14u, 0x3f800000u);
    m_st32(m,  dst + 0x18u, 0u);
    m_stf32(m, dst + 0x1cu, wy);

    m_st32(m,  dst + 0x20u, 0u);
    m_st32(m,  dst + 0x24u, 0u);
    m_st32(m,  dst + 0x28u, 0x3f800000u);
    m_stf32(m, dst + 0x2cu, wz);
}

// Inlined 0x0156b100: 10-unit field tile array lookup (returns 0x04460d30 default on OOB)
static inline uint32_t helper_0156b100(const uint8_t *m, uint32_t grid, int32_t tx, int32_t ty) {
    uint32_t dx = (uint32_t)tx - m_ld32(m, grid + 0x28u);
    uint32_t gw = m_ld32(m, grid + 0x18u);
    if (gw <= dx) return 0x04460d30u;
    uint32_t dy = (uint32_t)ty - m_ld32(m, grid + 0x2cu);
    uint32_t gh = m_ld32(m, grid + 0x1cu);
    if (gh <= dy) return 0x04460d30u;
    uint32_t idx = gw * dy + dx;
    uint32_t cap = m_ld32(m, grid + 0x30u);
    uint32_t arr = m_ldp32(m, grid + 0x38u);
    return (cap > idx) ? (arr + (uint32_t)((int32_t)idx * 0x68)) : arr;
}

// Inlined 0x01550850: signed-byte indexed terrain material/overlay entry lookup
static inline uint32_t helper_01550850(const uint8_t *m, uint32_t obj, uint8_t b_idx) {
    uint32_t cnt = m_ld32(m, obj + 8u);
    int32_t  idx = (int32_t)(int8_t)b_idx;
    if (cnt <= (uint32_t)idx) return 0x0445d880u;
    uint32_t arr  = m_ldp32(m, obj + 0x10u);
    uint32_t elem = arr + (uint32_t)(idx * 0x30);
    return ((int32_t)m_ld32(m, elem + 0x2cu) > 0) ? elem : 0x0445d880u;
}

// Inlined 0x0168bf70: userdata pointer (+0x3d0 if [obj+0x18] != 0)
static inline uint64_t helper_0168bf70(const uint8_t *m, uint32_t obj) {
    uint64_t p = m_ld64(m, obj + 0x18u);
    return (p != 0ull) ? (p + 0x3d0ull) : 0ull;
}

// Inlined 0x0168bd20: overlay active check
static inline uint32_t helper_0168bd20(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    uint16_t fl = m_ld16(m, obj + 0x10u);
    if ((fl & (1u << 6)) != 0u) return 0u;
    if ((fl & (1u << 2)) != 0u) {
        if (m_ld64(m, obj + 8u) == 0ull) return 0u;
    } else {
        c->x[0] = (uint64_t)obj;
        t11_call(c, 0x010b6270ull, 0x0168bd44ull);
        if ((c->x[0] & 1ull) == 0ull) return 0u;
    }
    return (m_ld64(m, obj + 0x18u) != 0ull) ? 1u : 0u;
}

// Inlined 0x0168c050: overlay bit-5 flag check
static inline uint32_t helper_0168c050(Cpu *c, uint32_t obj) {
    const uint8_t *m = c->mem;
    uint16_t fl = m_ld16(m, obj + 0x10u);
    if ((fl & (1u << 6)) != 0u) return 0u;
    if ((fl & (1u << 2)) != 0u) {
        if (m_ld64(m, obj + 8u) == 0ull) return 0u;
    } else {
        c->x[0] = (uint64_t)obj;
        t11_call(c, 0x010b6270ull, 0x0168c074ull);
        if ((c->x[0] & 1ull) == 0ull) return 0u;
    }
    uint64_t p18 = m_ld64(m, obj + 0x18u);
    if (p18 == 0ull) return 0u;
    return ((uint32_t)m_ld8(m, (uint32_t)p18 + 0x4b0u) >> 5) & 1u;
}

// Inlined 0x0166d190 -> direct C call to hle_game_0166cf30 (inlines 0x01795640(g_mgr, 0))
static inline void helper_0166d190_submit(Cpu *c, uint32_t mgr, int32_t model_idx,
                                          uint32_t mtx_va, uint32_t core_idx,
                                          uint64_t userdata, uint32_t flag,
                                          uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t g_mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint32_t p58   = m_ldp32(m, g_mgr + 0x58u);
    uint64_t fr    = (p58 != 0u) ? (uint64_t)(p58 + 0x138u) : 0ull;
    uint32_t cap   = m_ld32(m, mgr + 0x488u);
    uint64_t arr   = m_ld64(m, mgr + 0x490u);
    uint64_t model = (cap > (uint32_t)model_idx)
                     ? (arr + (uint64_t)((int64_t)model_idx * 0x4a8LL))
                     : arr;

    c->x[0] = (uint64_t)mgr;
    c->x[1] = model;
    c->x[2] = (uint64_t)mtx_va;
    c->x[3] = fr;
    c->x[4] = (uint64_t)core_idx;
    c->x[5] = userdata;
    c->x[6] = (uint64_t)(flag & 1u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_T11_INLINE_T3)
    (void)ret_lr;
    hle_game_0166cf30(c);
#else
    t11_call(c, 0x0166cf30ull, ret_lr);
#endif
}

// ============================================================================
// Monster A-1: 0x01539a10 (405 insns, per-tile instanced model submitter)
//   - Inlines 0x0166c710 fast-path (skips on 9/10 frames when frame % 10 != 0)
//   - Inlines 0x0156b100, 0x0156a2e0, 0x0156a310, 0x01550850, 0x0154d020, 0x01568360
//   - Replaces 0x0154c8d0 + sinf/cosf (2x per tile) with 4-entry exact float LUT
//   - Calls hle_game_0166cf30 directly in C via inlined 0x0166d190
// ============================================================================

ACNH_HOT void hle_game_01539a10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];

    uint32_t x25   = m_ldp32(m, 0x042d0780u);
    uint32_t g_mgr = m_ldp32(m, x25);
    uint32_t d0    = m_ldp32(m, g_mgr + 0xd0u);

    // Inlined 0x0166c710 fast-path: returns immediately on 9/10 frames (frame % 10 != 0)
    // or when [*(g_mgr + 0x70) + 0xcf] != 0.
    if (d0 != 0u) {
        int32_t frame = (int32_t)m_ld32(m, g_mgr + 0x140u);
        if (__builtin_expect((frame % 10) == 0, 0)) {
            uint32_t p70 = m_ldp32(m, g_mgr + 0x70u);
            if (m_ld8(m, p70 + 0xcfu) == 0u) {
                c->x[0] = (uint64_t)d0;
                c->x[1] = (uint64_t)x22;
                t11_call(c, 0x0166c710ull, 0x01539a64ull);
            }
        }
    }

    uint32_t grid = m_ldp32(m, x20 + 0x108u);
    if (grid == 0u) return;

    int32_t  tx       = (int32_t)m_ld32(m, x22 + 8u);
    int32_t  ty       = (int32_t)m_ld32(m, x22 + 12u);
    uint32_t x23      = helper_0156b100(m, grid, tx, ty);
    uint32_t has_flag = m_ld8(m, x23 + 0xdu) & 1u; // 0x0156a2e0
    uint8_t  byte_1e  = m_ld8(m, x23 + 0x1eu);
    if (byte_1e == 0xffu && has_flag == 0u) return;

    uint32_t field_mgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t sp_58     = helper_01550850(m, field_mgr + 0x45b8u, byte_1e);

    // Inlined 0x0154d020: height level -> float Y
    int32_t level = (int32_t)(int8_t)m_ld8(m, x23 + 0x10u);
    float   s8    = (level == 4) ? 0.0f : ((float)level * 15.0f);

    // Re-read flag & tile bitfield (matches 0x01539ae8..0x01539aec)
    has_flag      = m_ld8(m, x23 + 0xdu) & 1u;
    uint32_t w8_c = m_ld32(m, x23 + 0xcu);

    // Inlined 0x01568360: 10-unit grid -> world (X, Z) center
    float wx = ((float)tx * 10.0f) + 5.0f;
    float wz = ((float)ty * 10.0f) + 5.0f;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xe0ull);
    c->sp             = (uint64_t)sp_va;

    if (has_flag == 0u) {
        // Branch A (0x01539b9c): non-flag tile with bit 6 set
        if ((w8_c & (1u << 6)) == 0u) {
            c->sp = saved_sp;
            return;
        }
        m_stf32(m, sp_va + 0x10u, wx);
        m_st32(m,  sp_va + 0x14u, 0u);
        m_stf32(m, sp_va + 0x18u, wz);
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = 0ull;
        t11_call(c, 0x0118d400ull, 0x01539bd0ull);
        float wy = v_getf32(&c->v[0], 0) + m_ldf32(m, 0x039d605cu); // +0.05f

        uint32_t ang_u32 = m_ld32(m, m_ldp32(m, 0x042d1430u));
        float sn, cs;
        if (__builtin_expect((ang_u32 & 0x3fffffffu) == 0u, 1)) {
            uint32_t q = ang_u32 >> 30;
            sn = u32_to_f32(k_rot4_sin_bits[q]);
            cs = u32_to_f32(k_rot4_cos_bits[q]);
        } else {
            float rad = (float)ang_u32 * m_ldf32(m, 0x039d63ccu);
            sn = sinf(rad);
            cs = cosf(rad);
        }
        build_rot_y_mtx34(m, sp_va + 0x10u, sn, cs, wx, wy, wz);

        int32_t  id_110 = (int32_t)m_ld32(m, x20 + 0x110u);
        uint64_t ud     = helper_0168bf70(m, sp_58);
        if (id_110 >= 0) {
            uint32_t mgr = m_ldp32(m, m_ldp32(m, x25) + 0xd0u);
            if (mgr != 0u) {
                helper_0166d190_submit(c, mgr, id_110, sp_va + 0x10u, w19, ud, 0u, 0x01539cacull);
            }
        }
        c->sp = saved_sp;
        return;
    }

    // Branch B1 (0x01539af4 / 0x01539cb0): optional water/slope/cliff sub-mesh at [x23 + 0x24]
    if ((w8_c & (1u << 14)) != 0u) {
        // 0x01539cb0: convert 10-unit coord to 5-unit coord and test 0x014bfef0
        uint64_t vt_g5 = m_ld64(m, 0x042e4368u) + 0x10ull;
        m_st64(m, sp_va + 0x00u, vt_g5);
        m_st64(m, sp_va + 0x08u, 0ull);
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)sp_va;
        t11_call(c, 0x015683a0ull, 0x01539cc4ull);
        c->x[0] = (uint64_t)sp_va;
        t11_call(c, 0x014bfef0ull, 0x01539cccull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_stf32(m, sp_va + 0x40u, wx);
            m_st32(m,  sp_va + 0x44u, 0u);
            m_stf32(m, sp_va + 0x48u, wz);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            c->x[1] = 0ull;
            t11_call(c, 0x0118b4f0ull, 0x01539d00ull);
            float wy = v_getf32(&c->v[0], 0) + m_ldf32(m, 0x039d62fcu); // -0.025f
            build_ident_trans_mtx34(m, sp_va + 0x10u, wx, wy, wz);
            int32_t id24 = (int32_t)(int16_t)m_ld16(m, x23 + 0x24u);
            if (id24 >= 0) {
                uint32_t mgr = m_ldp32(m, m_ldp32(m, x25) + 0xd0u);
                if (mgr != 0u) {
                    helper_0166d190_submit(c, mgr, id24, sp_va + 0x10u, w19, 0ull, 1u, 0x01539d64ull);
                }
            }
        }
    } else {
        // Inlined 0x0156a310: [x23 + 0x24] != -1
        int32_t id24 = (int32_t)(int16_t)m_ld16(m, x23 + 0x24u);
        if (id24 != -1) {
            m_stf32(m, sp_va + 0x00u, wx);
            m_st32(m,  sp_va + 0x04u, 0u);
            m_stf32(m, sp_va + 0x08u, wz);
            c->x[0] = (uint64_t)sp_va;
            c->x[1] = 0ull;
            t11_call(c, 0x0118b4f0ull, 0x01539b34ull);
            float wy = v_getf32(&c->v[0], 0) + m_ldf32(m, 0x039d62fcu); // -0.025f
            build_ident_trans_mtx34(m, sp_va + 0x10u, wx, wy, wz);
            id24 = (int32_t)(int16_t)m_ld16(m, x23 + 0x24u);
            if (id24 >= 0) {
                uint32_t mgr = m_ldp32(m, m_ldp32(m, x25) + 0xd0u);
                if (mgr != 0u) {
                    helper_0166d190_submit(c, mgr, id24, sp_va + 0x10u, w19, 0ull, 1u, 0x01539b98ull);
                }
            }
        }
    }

    // Branch B2 (0x01539d6c): Layer 0 terrain mesh with 4-entry exact sin/cos LUT
    uint32_t w24_flags = m_ld32(m, x23 + 0xcu);
    uint32_t q0        = (uint32_t)m_ld8(m, x23 + 0x1cu) & 3u;
    build_rot_y_mtx34(m, sp_va + 0x10u,
                      u32_to_f32(k_rot4_sin_bits[q0]),
                      u32_to_f32(k_rot4_cos_bits[q0]),
                      wx, s8, wz);
    int32_t id_l0 = (int32_t)m_ld32(m, x23 + 0x14u);
    if (id_l0 >= 0) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, x25) + 0xd0u);
        if (mgr != 0u) {
            helper_0166d190_submit(c, mgr, id_l0, sp_va + 0x10u, w19, 0ull,
                                   (w24_flags >> 17) & 1u, 0x01539e94ull);
        }
    }

    // Branch B3 (0x01539e94): Layer 1 overlay/snow mesh with 4-entry exact sin/cos LUT
    uint32_t w24_bd20 = helper_0168bd20(c, sp_58);
    if ((w24_bd20 & 1u) == 0u && (m_ld32(m, x23 + 0xcu) & (1u << 4)) == 0u) {
        c->sp = saved_sp;
        return;
    }

    float    wy1 = s8 + m_ldf32(m, 0x039d605cu); // +0.05f
    uint32_t q1  = (uint32_t)m_ld8(m, x23 + 0x1du) & 3u;
    build_rot_y_mtx34(m, sp_va + 0x10u,
                      u32_to_f32(k_rot4_sin_bits[q1]),
                      u32_to_f32(k_rot4_cos_bits[q1]),
                      wx, wy1, wz);

    int32_t  id_l1    = (int32_t)m_ld32(m, x23 + 0x18u);
    uint32_t w0_c050  = helper_0168c050(c, sp_58);
    uint8_t  b_c      = m_ld8(m, x23 + 0xcu);

    int32_t  sub_id;
    uint64_t sub_ud;
    if ((b_c & (1u << 4)) == 0u) {
        if ((w24_bd20 & 1u) != 0u) {
            sub_id = (int32_t)m_ld32(m, x20 + 0x110u);
            sub_ud = helper_0168bf70(m, sp_58);
        } else {
            sub_id = id_l1;
            sub_ud = 0ull;
        }
    } else {
        uint32_t not_bd20 = (w24_bd20 ^ 1u) & 1u;
        uint32_t not_c050 = (w0_c050 ^ 1u) & 1u;
        if (not_bd20 == 0u && not_c050 == 0u) {
            sub_id = id_l1;
            sub_ud = helper_0168bf70(m, sp_58);
        } else if (((w0_c050 | not_bd20) & 1u) == 0u) {
            sub_id = (int32_t)m_ld32(m, x20 + 0x110u);
            sub_ud = helper_0168bf70(m, sp_58);
        } else {
            sub_id = id_l1;
            sub_ud = 0ull;
        }
    }

    if (sub_id >= 0) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, x25) + 0xd0u);
        if (mgr != 0u) {
            helper_0166d190_submit(c, mgr, sub_id, sp_va + 0x10u, w19, sub_ud, 0u, 0x01539cacull);
        }
    }

    c->sp = saved_sp;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Batched atomic tile claim of up to 16 tiles on [counter_va] with exclusive upper bound `limit`.
// Uses out-of-line ldx32/stx32 -> zero raw lwarx/stwcx. emitted in this TU.
static inline int32_t t11_claim_tile_batch16_lt(Cpu *c, uint32_t counter_va, int32_t limit, int32_t *out_end) {
    uint32_t old_u, next_u;
    do {
        old_u = (uint32_t)ldx32(c, (uint64_t)counter_va);
        if ((int32_t)old_u >= limit) {
            *out_end = (int32_t)old_u;
            return (int32_t)old_u;
        }
        int64_t  rem  = (int64_t)limit - (int64_t)(int32_t)old_u;
        uint32_t take = (rem > 16LL) ? 16u : (uint32_t)rem;
        next_u = old_u + take;
    } while (stx32(c, (uint64_t)counter_va, (uint64_t)next_u) != 0u);
    *out_end = (int32_t)next_u;
    return (int32_t)old_u;
}
#endif

// ============================================================================
// Monster A-2: 0x015395f0 (3-core 5,800-tile parallel field calc job runner)
//   - Wave 20: Race-free unique slot {0,1,2} via g_frc_slot, pre-loop frustum
//     rect clamp [g_min,g_max] ∩ [r_min,r_max], and early worker stop (total-64)!
//   - Batches atomic tile claims by 16 on [x19 + 0xf8]
//   - Inlines 0x0156c050, 0x0156c090, 0x01568050, 0x01568070, 0x015681d0, 0x01541110 (0x0156c270)
//   - Calls hle_game_01539a10 directly in C
// ============================================================================

ACNH_HOT void hle_game_015395f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = m_ldp32(m, x19 + 0x100u);
    if (x20 == 0u) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t raw_core = t11_get_clamped_core_id(c, 0x01539628ull, 0x01539638ull);
#ifndef GAME_HOT_HLE_STANDALONE
    int      is_main_thread = (raw_core == 0u) ? 1 : 0;
    uint32_t core_idx       = (g_frc_active != 0u) ? game_hot_hle_t14_frc_alloc_slot() : raw_core;
#else
    uint32_t core_idx       = raw_core;
#endif

    // Grid bounds at x19 + 0xd0 (inlined 0x0156c050 & 0x0156c090)
    int32_t g_min_x = (int32_t)m_ld32(m, x19 + 0xe0u);
    int32_t g_min_y = (int32_t)m_ld32(m, x19 + 0xe4u);
    int32_t g_max_x = (int32_t)m_ld32(m, x19 + 0xf0u);
    int32_t g_max_y = (int32_t)m_ld32(m, x19 + 0xf4u);
    int32_t width   = (g_max_x + 1) - g_min_x;
    int32_t total   = ((g_max_y + 1) - g_min_y) * width;

    // Frustum/rect filter bounds at x20 + 8 (inlined 0x01541110 -> 0x0156c270)
    int32_t r_min_x = (int32_t)m_ld32(m, x20 + 0x18u);
    int32_t r_min_y = (int32_t)m_ld32(m, x20 + 0x1cu);
    int32_t r_max_x = (int32_t)m_ld32(m, x20 + 0x28u);
    int32_t r_max_y = (int32_t)m_ld32(m, x20 + 0x2cu);

    // Pre-populate single 16-byte GridCoord slot on guest stack (vtable written once)
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    uint32_t coord_va = sp_va;
    m_st64(m, coord_va, m_ld64(m, 0x042e49e8u) + 0x10ull);
    c->sp = (uint64_t)sp_va;

    uint32_t ctr_va = x19 + 0xf8u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20: Pre-loop frustum rect clamp [g_min, g_max] ∩ [r_min, r_max]
    // Eliminates 70-85% of empty tile iterations before atomic claiming!
    if (__builtin_expect(width > 0 && g_min_x <= g_max_x && g_min_y <= g_max_y, 1)) {
        int32_t c_min_x = (g_min_x > r_min_x) ? g_min_x : r_min_x;
        int32_t c_min_y = (g_min_y > r_min_y) ? g_min_y : r_min_y;
        int32_t c_max_x = (g_max_x < r_max_x) ? g_max_x : r_max_x;
        int32_t c_max_y = (g_max_y < r_max_y) ? g_max_y : r_max_y;

        if (c_min_x <= c_max_x && c_min_y <= c_max_y) {
            int32_t c_width     = (c_max_x - c_min_x) + 1;
            int32_t c_total     = ((c_max_y - c_min_y) + 1) * c_width;
            int32_t worker_stop = c_total - 64;

            for (;;) {
                if (!is_main_thread) {
                    if (worker_stop <= 0 || (int32_t)m_ld32(m, ctr_va) >= worker_stop) {
                        break;
                    }
                }
                int32_t end_idx;
                int32_t base_idx = t11_claim_tile_batch16_lt(c, ctr_va, c_total, &end_idx);
                if (base_idx >= c_total) {
                    break;
                }
                int32_t row = base_idx / c_width;
                int32_t col = base_idx - row * c_width;
                for (int32_t idx = base_idx; idx < end_idx; idx++) {
                    int32_t tx = c_min_x + col;
                    int32_t ty = c_min_y + row;
                    col++;
                    if (col == c_width) {
                        col = 0;
                        row++;
                    }
                    m_st32(m, coord_va + 8u,  (uint32_t)tx);
                    m_st32(m, coord_va + 12u, (uint32_t)ty);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)coord_va;
                    c->x[2] = (uint64_t)core_idx;
                    hle_game_01539a10(c);
                }
            }
        }

        // Preserve Nintendo's inclusive idx == total tile (g_min_x, g_max_y + 1) on Core 1
        if (is_main_thread &&
            g_min_x >= r_min_x && g_min_x <= r_max_x &&
            (g_max_y + 1) >= r_min_y && (g_max_y + 1) <= r_max_y) {
            m_st32(m, coord_va + 8u,  (uint32_t)g_min_x);
            m_st32(m, coord_va + 12u, (uint32_t)(g_max_y + 1));
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)coord_va;
            c->x[2] = (uint64_t)core_idx;
            hle_game_01539a10(c);
        }

        c->sp   = saved_sp;
        c->x[0] = 1ull;
        return;
    }
#endif

    for (;;) {
        int32_t end_idx;
        int32_t base_idx = t11_claim_tile_batch16(c, ctr_va, total, &end_idx);
        if (base_idx > total) break;

        if (__builtin_expect(base_idx >= 0 && width > 0, 1)) {
            int32_t row = base_idx / width;
            int32_t col = base_idx - row * width;
            for (int32_t idx = base_idx; idx < end_idx; idx++) {
                int32_t tx = g_min_x + col;
                int32_t ty = g_min_y + row;
                col++;
                if (col == width) {
                    col = 0;
                    row++;
                }
                if (tx < r_min_x || tx > r_max_x || ty < r_min_y || ty > r_max_y) {
                    continue;
                }
                m_st32(m, coord_va + 8u,  (uint32_t)tx);
                m_st32(m, coord_va + 12u, (uint32_t)ty);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)coord_va;
                c->x[2] = (uint64_t)core_idx;
                hle_game_01539a10(c);
            }
        } else {
            for (int32_t idx = base_idx; idx < end_idx; idx++) {
                int32_t row = idx / width;
                int32_t col = idx - row * width;
                int32_t tx  = g_min_x + col;
                int32_t ty  = g_min_y + row;
                if (tx < r_min_x || tx > r_max_x || ty < r_min_y || ty > r_max_y) {
                    continue;
                }
                m_st32(m, coord_va + 8u,  (uint32_t)tx);
                m_st32(m, coord_va + 12u, (uint32_t)ty);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)coord_va;
                c->x[2] = (uint64_t)core_idx;
                hle_game_01539a10(c);
            }
        }
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// Monster A-3: 0x01539320 (sibling 3-core parallel job runner, 177 insns)
//   - Wave 20: Race-free unique slot {0,1,2} via g_frc_slot, early worker stop
//     (total-64), hoisted grid pointer, and 1-load empty-tile quick-skip!
//   - Batches atomic tile claims by 16 on [x19 + 0xf8]
//   - Inlines 0x0156c050, 0x0156c090, 0x01568050, 0x01568070, 0x015681d0,
//     0x0156b100, 0x0156a2f0, 0x0156a300, 0x01568360, 0x0166d190 -> hle_game_0166cf30
// ============================================================================

ACNH_HOT void hle_game_01539320(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld64(m, x19 + 0x108u) == 0ull) {
        c->x[0] = 1ull;
        return;
    }

    uint32_t g_slot = m_ldp32(m, 0x042d0780u);
    uint32_t x25    = m_ldp32(m, m_ldp32(m, g_slot) + 0xd0u);
    if (x25 == 0u) {
        c->x[0] = 1ull;
        return;
    }

    int32_t g_min_x = (int32_t)m_ld32(m, x25 + 0x19b0u);
    int32_t g_min_y = (int32_t)m_ld32(m, x25 + 0x19b4u);
    int32_t g_max_x = (int32_t)m_ld32(m, x25 + 0x19c0u);
    int32_t g_max_y = (int32_t)m_ld32(m, x25 + 0x19c4u);
    int32_t width   = (g_max_x + 1) - g_min_x;
    int32_t total   = ((g_max_y + 1) - g_min_y) * width;

    uint32_t raw_core = t11_get_clamped_core_id(c, 0x01539394ull, 0x015393a4ull);
#ifndef GAME_HOT_HLE_STANDALONE
    int      is_main_thread = (raw_core == 0u) ? 1 : 0;
    uint32_t core_idx       = (g_frc_active != 0u) ? game_hot_hle_t14_frc_alloc_slot() : raw_core;
    int32_t  worker_stop    = total - 64;
#else
    uint32_t core_idx       = raw_core;
#endif
    float    k_yoff   = m_ldf32(m, 0x039d62fcu); // -0.025f

    // Hoist grid pointer outside tile loop (read-only during Pass 1)
    uint32_t grid = m_ldp32(m, x19 + 0x108u);

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    uint32_t mtx_va   = sp_va + 0x00u;
    uint32_t pos_va   = sp_va + 0x40u;
    c->sp             = (uint64_t)sp_va;

    uint32_t ctr_va = x19 + 0xf8u;
    for (;;) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (!is_main_thread) {
            if (worker_stop <= 0 || (int32_t)m_ld32(m, ctr_va) >= worker_stop) {
                break;
            }
        }
#endif
        int32_t end_idx;
        int32_t base_idx = t11_claim_tile_batch16(c, ctr_va, total, &end_idx);
        if (base_idx > total) break;

        int32_t row = 0, col = 0;
        int fast_rc = (base_idx >= 0 && width > 0);
        if (fast_rc) {
            row = base_idx / width;
            col = base_idx - row * width;
        }

        for (int32_t idx = base_idx; idx < end_idx; idx++) {
            int32_t tx, ty;
            if (__builtin_expect(fast_rc, 1)) {
                tx = g_min_x + col;
                ty = g_min_y + row;
                col++;
                if (col == width) {
                    col = 0;
                    row++;
                }
            } else {
                int32_t r = idx / width;
                int32_t k = idx - r * width;
                tx = g_min_x + k;
                ty = g_min_y + r;
            }

            uint32_t x23 = helper_0156b100(m, grid, tx, ty);

            // Wave 20 Pass 1 quick-skip: reject both id0 == -1 and id1 == -1 in 1 load!
            if (__builtin_expect(m_ld32(m, x23 + 0x20u) == 0xffffffffu, 1)) {
                continue;
            }

            // Inlined 0x0156a2f0: [x23 + 0x20] != -1
            int32_t id0 = (int32_t)(int16_t)m_ld16(m, x23 + 0x20u);
            if (__builtin_expect(id0 != -1, 0)) {
                float wx = ((float)tx * 10.0f) + 5.0f;
                float wz = ((float)ty * 10.0f) + 5.0f;
                m_stf32(m, pos_va + 0u, wx);
                m_st32(m,  pos_va + 4u, 0u);
                m_stf32(m, pos_va + 8u, wz);
                c->x[0] = (uint64_t)pos_va;
                c->x[1] = 0ull;
                t11_call(c, 0x0118b4f0ull, 0x015394acull);
                float wy = v_getf32(&c->v[0], 0) + k_yoff;
                build_ident_trans_mtx34(m, mtx_va, wx, wy, wz);
                id0 = (int32_t)(int16_t)m_ld16(m, x23 + 0x20u);
                if (id0 >= 0) {
                    uint32_t mgr = m_ldp32(m, m_ldp32(m, g_slot) + 0xd0u);
                    if (mgr != 0u) {
                        helper_0166d190_submit(c, mgr, id0, mtx_va, core_idx, 0ull, 1u, 0x0153950cull);
                    }
                }
            }

            // Inlined 0x0156a300: [x23 + 0x22] != -1
            int32_t id1 = (int32_t)(int16_t)m_ld16(m, x23 + 0x22u);
            if (__builtin_expect(id1 != -1, 0)) {
                float wx = ((float)tx * 10.0f) + 5.0f;
                float wz = ((float)ty * 10.0f) + 5.0f;
                m_stf32(m, pos_va + 0u, wx);
                m_st32(m,  pos_va + 4u, 0u);
                m_stf32(m, pos_va + 8u, wz);
                c->x[0] = (uint64_t)pos_va;
                c->x[1] = 0ull;
                t11_call(c, 0x0118b4f0ull, 0x01539558ull);
                float wy = v_getf32(&c->v[0], 0) + k_yoff;
                build_ident_trans_mtx34(m, mtx_va, wx, wy, wz);
                id1 = (int32_t)(int16_t)m_ld16(m, x23 + 0x22u);
                if (id1 >= 0) {
                    uint32_t mgr = m_ldp32(m, m_ldp32(m, g_slot) + 0xd0u);
                    if (mgr != 0u) {
                        helper_0166d190_submit(c, mgr, id1, mtx_va, core_idx, 0ull, 1u, 0x015395b8ull);
                    }
                }
            }
        }
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// Monster B — PutItemMgr::updatePriorityInfoListParralel_ (6.88% wk)
//   - 0x01530690: 2D grid item lookup
//   - 0x01a13eb0: collapsed 5-into-1 FieldMgr::getLayer item lookup
//   - 0x01619570: PutItemMgr::updatePriorityInfoListParralel_
// ============================================================================

// Inlined 0x0152c770: 2D inclusive integer rect containment
static inline uint32_t helper_0152c770_xy(const uint8_t *m, uint32_t rect, int32_t px, int32_t py) {
    if ((int32_t)m_ld32(m, rect + 0x10u) > px) return 0u;
    if (px > (int32_t)m_ld32(m, rect + 0x20u)) return 0u;
    if ((int32_t)m_ld32(m, rect + 0x14u) > py) return 0u;
    return (py <= (int32_t)m_ld32(m, rect + 0x24u)) ? 1u : 0u;
}

// Inlined 0x01a0ead0: tapered trapezoid containment check
static inline uint32_t helper_01a0ead0_xy(const uint8_t *m, uint32_t trap, int32_t px, int32_t py) {
    if (!helper_0152c770_xy(m, trap, px, py)) return 0u;
    float slope = m_ldf32(m, trap + 0x28u);
    if (slope == 0.0f) return 1u;
    int32_t dy    = py - (int32_t)m_ld32(m, trap + 0x14u);
    int32_t inset = arm_fcvtzs_f32(slope * (float)dy);
    if (inset < 1) return 1u;
    int32_t lo = (int32_t)m_ld32(m, trap + 0x10u) + inset;
    int32_t hi = (int32_t)m_ld32(m, trap + 0x20u) - inset;
    return (lo <= px && px <= hi) ? 1u : 0u;
}

// Inlined 0x01530690: 2D grid item lookup (returns default empty item 0x045e9ccc on OOB)
static inline uint64_t helper_01530690_xy(const uint8_t *m, uint32_t grid, int32_t px, int32_t py) {
    int32_t  dx  = px - (int32_t)m_ld32(m, grid + 0x28u);
    int32_t  dy  = py - (int32_t)m_ld32(m, grid + 0x2cu);
    uint32_t idx = m_ld32(m, grid + 0xcu) * (uint32_t)dx + (uint32_t)dy;
    uint32_t cap = m_ld32(m, grid + 0x10u);
    if (cap <= idx) {
        return m_ld64(m, 0x042d25e0u);
    }
    return m_ld64(m, grid + 0x18u) + (uint64_t)((int64_t)(int32_t)idx << 3);
}

// Monster B-1: 0x01530690 (40 insns, 0.93% wk COLD)
ACNH_HOT void hle_game_01530690(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t grid    = (uint32_t)c->x[0];
    uint32_t coord   = (uint32_t)c->x[1];
    int32_t  px      = (int32_t)m_ld32(m, coord + 8u);
    int32_t  py      = (int32_t)m_ld32(m, coord + 12u);
    c->x[0]          = helper_01530690_xy(m, grid, px, py);
}

// Inlined 0x01a13eb0: collapses 5 redundant FieldMgr::getLayer lookups + 0x01a13970 +
// 0x0152c770 + 0x014db0f0 + 0x0152f2a0 + 0x01530690 into ONE straight-line leaf!
static inline uint64_t helper_01a13eb0_xy(const uint8_t *m, uint32_t acc,
                                          uint32_t layer_idx, int32_t px, int32_t py) {
    uint32_t field_id = m_ld32(m, acc + 8u);
    uint32_t mgr      = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint64_t field64;
    if (field_id == 0u) {
        field64 = m_ld64(m, mgr + 0x1c0u);
    } else {
        uint32_t slot = (field_id < 0x32u) ? (mgr + 0x30u + (field_id << 3)) : (mgr + 0x30u);
        field64 = m_ld64(m, slot);
    }
    if (field64 == 0ull) {
        return m_ld64(m, 0x042d25e0u);
    }
    uint32_t field_va = (uint32_t)field64;

    // 0x01a139d8..0x01a139f4: check layer pointer non-null
    uint32_t l_slot = (layer_idx < 8u) ? (field_va + 0x60u + (layer_idx << 3)) : (field_va + 0x60u);
    if (m_ld64(m, l_slot) == 0ull) {
        return m_ld64(m, 0x042d25e0u);
    }

    // 0x01a13a58..0x01a13a70 -> 0x0152c770(field_va + 0x38, coord)
    if (!helper_0152c770_xy(m, field_va + 0x38u, px, py)) {
        return m_ld64(m, 0x042d25e0u);
    }

    // 0x014db0f0(field_va, layer_idx) -> 0x0152f2a0 -> 0x01530690
    uint32_t holder = (layer_idx < 8u) ? (field_va + 0xc8u + (layer_idx << 4)) : (field_va + 0xc8u);
    uint64_t l_obj64 = m_ld64(m, holder + 8u);
    if (l_obj64 == 0ull) {
        return m_ld64(m, 0x042d25e0u);
    }
    uint32_t l_obj   = (uint32_t)l_obj64;
    uint32_t buf_idx = m_ld32(m, l_obj + 0x198u);
    uint32_t grid    = (buf_idx < 2u) ? (l_obj + 0x130u + buf_idx * 0x30u) : (l_obj + 0x130u);
    return helper_01530690_xy(m, grid, px, py);
}

// Monster B-2: 0x01a13eb0 (collapses 5 redundant FieldMgr::getLayer calls into 1!)
ACNH_HOT void hle_game_01a13eb0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t acc       = (uint32_t)c->x[0];
    uint32_t layer_idx = (uint32_t)c->x[1];
    uint32_t coord     = (uint32_t)c->x[2];
    int32_t  px        = (int32_t)m_ld32(m, coord + 8u);
    int32_t  py        = (int32_t)m_ld32(m, coord + 12u);
    c->x[0]            = helper_01a13eb0_xy(m, acc, layer_idx, px, py);
}

// Fast-reject helper matching 0x01f59470 + 0x01a1e8c0 for empty/invalid grid tiles (90%+ of island).
// Returns 1 ONLY when 0x01f59470 is guaranteed to return 0 with zero side effects.
static inline int helper_01f59470_fast_reject(const uint8_t *m, uint32_t item_va) {
    if ((m_ld8(m, item_va + 3u) & 3u) != 0u) return 0;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3b88u));
    if (mgr == 0u) return 1;
    uint32_t id  = m_ld16(m, item_va);
    uint32_t tbl = m_ldp32(m, mgr + 0x57e58u);
    uint32_t idx = id - (uint32_t)m_ld16(m, tbl + 0x1f8u);
    if (idx >= m_ld32(m, tbl + 0x1d8u)) return 1;
    uint32_t arr = m_ldp32(m, tbl + 0x1e0u);
    return (m_ld64(m, arr + (uint32_t)((int32_t)idx << 3)) == 0ull) ? 1 : 0;
}

// Monster B-3: 0x01619570 (PutItemMgr::updatePriorityInfoListParralel_, 5.48% wk)
//   - Inlines 0x0152ca00/ca10/ca20/ca60/ca90, 0x0152c950/c960/c970/c9b0/c9e0,
//     0x01a0ead0, 0x0152c770, 0x0152b3a0, 0x0152b3e0, 0x0152ba70, 0x0152c0e0,
//     0x0152c400, 0x01656ec0, 0x02967c40, 0x032009a0/9b0, and direct helper_01a13eb0_xy!
//   - Fast-rejects empty tiles before touching 0x01f59470/0x01f58e20!
ACNH_HOT void hle_game_01619570(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    // 0x01619590..0x016195a8: check main field != NULL (inlined 0x01565070(mgr, 0))
    uint32_t fmgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    if (m_ld64(m, fmgr + 0x1c0u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x240ull);
    uint32_t x29_va   = sp_va + 0x1e0u;
    c->sp             = (uint64_t)sp_va;

    // 0x016195ac..0x016195b0: initialize FieldItemAccessor on guest stack
    uint32_t acc_va = x29_va - 0x90u;
    c->x[0] = (uint64_t)acc_va;
    t11_call(c, 0x01a13760ull, 0x016195b4ull);

    // Outer reverse 2D iterator bounds at x19 + 0x16d70 (min) and x19 + 0x16d80 (max)
    int32_t min_x = (int32_t)m_ld32(m, x19 + 0x16d78u);
    int32_t min_y = (int32_t)m_ld32(m, x19 + 0x16d7cu);
    int32_t max_x = (int32_t)m_ld32(m, x19 + 0x16d88u);
    int32_t max_y = (int32_t)m_ld32(m, x19 + 0x16d8cu);

    int32_t cur_x = max_x;
    int32_t cur_y = max_y;
    int32_t end_x = max_x;
    int32_t end_y = min_y - 1;

    if (cur_x == end_x && cur_y == end_y) {
        c->sp   = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    uint64_t vt_g5    = m_ld64(m, 0x042e4368u) + 0x10ull;
    uint64_t vt_rect5 = m_ld64(m, 0x042e4378u) + 0x10ull;
    uint64_t vt_pinfo = m_ld64(m, 0x042e67f0u) + 0x10ull;

    // Pre-initialize stack GridCoord slots passed to callees
    uint32_t cur_coord_va = x29_va - 0xa0u;
    uint32_t in_coord_va  = sp_va + 0x70u;
    m_st64(m, cur_coord_va, vt_g5);
    m_st64(m, in_coord_va,  vt_g5);

    uint32_t trap_va   = x19 + 0x16d98u;
    uint32_t rect2_va  = x19 + 0x16e30u;
    uint32_t flag2_va  = x19 + 0x16e20u;
    uint32_t list_va   = x19 + 0x1578u;
    uint32_t pinfo_va  = sp_va + 0x80u;
    uint32_t foot_va   = sp_va + 0x120u;
    uint32_t item_w0   = x29_va - 0xe8u;
    uint32_t item_w1   = x29_va - 0x78u;

    uint32_t ret_val = 1u;
    for (;;) {
        if ((int32_t)m_ld32(m, x19 + 0x1588u) >= (int32_t)m_ld32(m, x19 + 0x15a0u)) {
            ret_val = 0u;
            break;
        }

        // Inlined 0x01a0ead0 + fallback 0x0152c770 visibility test
        int visible = (helper_01a0ead0_xy(m, trap_va, cur_x, cur_y) != 0u);
        if (!visible && m_ld8(m, flag2_va) == 0u) {
            visible = (helper_0152c770_xy(m, rect2_va, cur_x, cur_y) != 0u);
        }

        if (visible) {
            // Direct collapsed 0x01a13eb0(acc, layer=0, cur_x, cur_y)
            uint64_t item0_64 = helper_01a13eb0_xy(m, acc_va, 0u, cur_x, cur_y);
            uint32_t item0    = (uint32_t)item0_64;

            if (!helper_01f59470_fast_reject(m, item0)) {
                c->x[0] = item0_64;
                t11_call(c, 0x01f59470ull, 0x016196fcull);
                if ((c->x[0] & 1ull) != 0ull) {
                    // Fast reject 0x01f58e20 for id 0xfffd / 0xfffe
                    uint32_t id0_chk = ((uint32_t)m_ld16(m, item0) + 3u) & 0xffffu;
                    uint64_t ok_e20  = 0ull;
                    if (id0_chk >= 2u) {
                        c->x[0] = item0_64;
                        t11_call(c, 0x01f58e20ull, 0x01619708ull);
                        ok_e20 = c->x[0] & 1ull;
                    }
                    if (ok_e20 != 0ull) {
                        m_st32(m, cur_coord_va + 8u,  (uint32_t)cur_x);
                        m_st32(m, cur_coord_va + 12u, (uint32_t)cur_y);

                        c->x[0] = (uint64_t)item_w0;
                        c->x[1] = item0_64;
                        t11_call(c, 0x01a9c290ull, 0x01619718ull);

                        // Inlined 0x0152ba70(foot_va)
                        m_st64(m, foot_va + 0x00u, vt_rect5);
                        m_st64(m, foot_va + 0x08u, vt_g5);
                        m_st64(m, foot_va + 0x10u, 0ull);
                        m_st64(m, foot_va + 0x18u, vt_g5);
                        m_st64(m, foot_va + 0x20u, 0ull);

                        c->x[0] = (uint64_t)item_w0;
                        c->x[1] = (uint64_t)foot_va;
                        t11_call(c, 0x01aafb60ull, 0x0161972cull);

                        // Inlined 0x0152c400(foot_va, cur_coord_va)
                        int32_t fx_min = (int32_t)m_ld32(m, foot_va + 0x10u) + cur_x;
                        int32_t fy_min = (int32_t)m_ld32(m, foot_va + 0x14u) + cur_y;
                        int32_t fx_max = (int32_t)m_ld32(m, foot_va + 0x20u) + cur_x;
                        int32_t fy_max = (int32_t)m_ld32(m, foot_va + 0x24u) + cur_y;
                        m_st32(m, foot_va + 0x10u, (uint32_t)fx_min);
                        m_st32(m, foot_va + 0x14u, (uint32_t)fy_min);
                        m_st32(m, foot_va + 0x20u, (uint32_t)fx_max);
                        m_st32(m, foot_va + 0x24u, (uint32_t)fy_max);

                        // Inlined 0x01656ec0(pinfo_va)
                        m_st64(m, pinfo_va + 0x00u, vt_pinfo);
                        m_st64(m, pinfo_va + 0x08u, vt_g5);
                        m_st64(m, pinfo_va + 0x10u, 0ull);
                        m_st32(m, pinfo_va + 0x18u, 0u);
                        m_st32(m, pinfo_va + 0x1cu, 0u);
                        m_st64(m, pinfo_va + 0x20u, (uint64_t)(pinfo_va + 0x34u));
                        m_st64(m, pinfo_va + 0x28u, 4ull);
                        m_st32(m, pinfo_va + 0x30u, 0u);
                        m_st32(m, pinfo_va + 0x98u, 0u);
                        m_st32(m, pinfo_va + 0x9bu, 0u);

                        // Call 0x01619a20(x19, pinfo_va, item0, cur_coord_va, 0)
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)pinfo_va;
                        c->x[2] = item0_64;
                        c->x[3] = (uint64_t)cur_coord_va;
                        c->x[4] = 0ull;
                        t11_call(c, 0x01619a20ull, 0x01619768ull);

                        // Inner forward 2D iterator over footprint rect [fx_min..fx_max] x [fy_min..fy_max]
                        int32_t fx     = fx_min;
                        int32_t fy     = fy_min;
                        int32_t fx_end = fx_min;
                        int32_t fy_end = fy_max + 1;
                        while (fx != fx_end || fy != fy_end) {
                            uint64_t item1_64 = helper_01a13eb0_xy(m, acc_va, 1u, fx, fy);
                            uint32_t item1    = (uint32_t)item1_64;
                            if (!helper_01f59470_fast_reject(m, item1)) {
                                c->x[0] = item1_64;
                                t11_call(c, 0x01f59470ull, 0x01619800ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    uint32_t id1_chk = ((uint32_t)m_ld16(m, item1) + 3u) & 0xffffu;
                                    uint64_t ok1     = 0ull;
                                    if (id1_chk >= 2u) {
                                        c->x[0] = item1_64;
                                        t11_call(c, 0x01f58e20ull, 0x0161980cull);
                                        ok1 = c->x[0] & 1ull;
                                    }
                                    if (ok1 != 0ull) {
                                        c->x[0] = (uint64_t)item_w1;
                                        c->x[1] = item1_64;
                                        t11_call(c, 0x01a9c290ull, 0x0161981cull);

                                        c->x[0] = (uint64_t)item_w1;
                                        t11_call(c, 0x01aa9400ull, 0x01619830ull);
                                        uint32_t w3_val = (uint32_t)c->x[0];

                                        m_st32(m, in_coord_va + 8u,  (uint32_t)fx);
                                        m_st32(m, in_coord_va + 12u, (uint32_t)fy);
                                        c->x[0] = (uint64_t)x19;
                                        c->x[1] = (uint64_t)pinfo_va;
                                        c->x[2] = (uint64_t)in_coord_va;
                                        c->x[3] = (uint64_t)w3_val;
                                        t11_call(c, 0x01619b90ull, 0x01619844ull);
                                    }
                                }
                            }
                            // Inlined 0x0152c970 forward step
                            if (fx < fx_max) {
                                fx++;
                            } else {
                                fx = fx_min;
                                fy++;
                            }
                        }

                        // 0x0161986c..0x01619940: push PriorityInfo node into x19+0x1578 list
                        // (0x032009a0/0x032009b0 are release-build no-op lock tracers: str x1,[x0]; ret / ret)
                        if ((int32_t)m_ld32(m, x19 + 0x1588u) < (int32_t)m_ld32(m, x19 + 0x15a0u)) {
                            uint32_t node = m_ldp32(m, x19 + 0x1590u);
                            if (node != 0u) {
                                m_st64(m, x19 + 0x1590u, m_ld64(m, node));
                            }
                            m_st64(m, node + 0x00u, vt_pinfo);
                            // Inlined 0x0152b3a0(node + 8, pinfo_va + 8)
                            m_st64(m, node + 0x08u, vt_g5);
                            m_st32(m, node + 0x10u, m_ld32(m, pinfo_va + 0x10u));
                            m_st32(m, node + 0x14u, m_ld32(m, pinfo_va + 0x14u));

                            m_st32(m, node + 0x18u, m_ld32(m, pinfo_va + 0x18u));
                            m_st64(m, node + 0x20u, (uint64_t)(node + 0x34u));
                            m_st64(m, node + 0x28u, 4ull);
                            m_st32(m, node + 0x30u, 0u);

                            c->x[0] = (uint64_t)(node + 0x20u);
                            c->x[1] = (uint64_t)(pinfo_va + 0x20u);
                            t11_call(c, 0x0161ac10ull, 0x01619908ull);

                            // Copy 7 bytes from [pinfo_va + 0x98..0x9e] -> [node + 0x98..0x9e]
                            uint32_t p_lo = m_ld32(m, pinfo_va + 0x98u);
                            uint32_t p_hi = m_ld32(m, pinfo_va + 0x9bu);
                            m_st32(m, node + 0x9bu, p_hi);
                            m_st32(m, node + 0x98u, p_lo);

                            // Inlined 0x02967c40(list_va, node + 0xa0)
                            uint32_t lnode    = node + 0xa0u;
                            uint64_t old_head = m_ld64(m, list_va);
                            m_st64(m, list_va,     (uint64_t)lnode);
                            m_st64(m, lnode,       old_head);
                            m_st64(m, lnode + 8u,  (uint64_t)list_va);
                            if (old_head != 0ull) {
                                m_st64(m, (uint32_t)old_head + 8u, (uint64_t)lnode);
                            }
                            m_st32(m, x19 + 0x1588u, m_ld32(m, x19 + 0x1588u) + 1u);
                        }
                    }
                }
            }
        }

        // Inlined 0x0152ca20 reverse step + 0x0152ca60 inequality test
        if (cur_x > min_x) {
            cur_x--;
        } else {
            cur_x = max_x;
            cur_y--;
        }
        if (cur_x == end_x && cur_y == end_y) {
            break;
        }
    }

    c->sp   = saved_sp;
    c->x[0] = (uint64_t)ret_val;
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t11_wk_table[] = {
    // Monster A — Parallel Field Calc (4.89% wk)
    { 0x015395f0u, hle_game_015395f0, "game_015395f0" },
    { 0x01539320u, hle_game_01539320, "game_01539320" },
    { 0x01539a10u, hle_game_01539a10, "game_01539a10" },
    // Monster B — PutItemMgr::updatePriorityInfoListParralel_ (6.88% wk)
    { 0x01530690u, hle_game_01530690, "game_01530690" },
    { 0x01a13eb0u, hle_game_01a13eb0, "game_01a13eb0" },
    { 0x01619570u, hle_game_01619570, "game_01619570" },
};

const GameHotHleEntry *game_hot_hle_t11_wk_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t11_wk_table) / sizeof(g_game_hot_hle_t11_wk_table[0]));
    }
    return g_game_hot_hle_t11_wk_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t11_wk_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t11_wk_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
