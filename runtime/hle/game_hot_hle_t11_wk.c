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
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t3.h"
#include "game_hot_hle_t14_wait.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "simd.h"
extern volatile uint32_t g_audren_active;
__attribute__((weak)) volatile uint32_t g_gx2_replaying = 0u;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
__attribute__((weak)) bool acnh_perf_is_shadow_skipped(void) { return false; }
__attribute__((weak)) bool acnh_perf_shadow_preeval_will_skip(void) { return false; }
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_get_cam_at_xz(float *out_x, float *out_z) {
    (void)out_x;
    (void)out_z;
    return false;
}
__attribute__((weak)) float acnh_perf_get_cam_dist(void) { return -1.0f; }
__attribute__((weak)) bool acnh_perf_offscreen_shadow_blk_params(bool *out_has_sun,
                                                                 float *out_lx, float *out_ly, float *out_lz) {
    if (out_has_sun) *out_has_sun = false;
    if (out_lx) *out_lx = 0.0f;
    if (out_ly) *out_ly = 0.0f;
    if (out_lz) *out_lz = 0.0f;
    return false;
}
#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_acnh_perf_flags = 0u;
#endif
static inline uint32_t t11_perf_flags(void) {
#ifdef __WIIU__
    return acnh_perf_fast_flags();
#else
    uint32_t pf = acnh_perf_fast_flags();
    if (pf != 0u) return pf;
    if (acnh_perf_is_shadow_skipped())             pf |= ACNH_PF_SHADOW_SKIPPED;
    if (acnh_perf_shadow_preeval_will_skip())      pf |= ACNH_PF_SHD_PREEVAL_SKIP;
    if (acnh_perf_depth_shadow_clean_off_active()) pf |= ACNH_PF_CLEAN_SHD_OFF;
    if (acnh_perf_outdoor_dialogue_ev_active())    pf |= ACNH_PF_OUTDOOR_DLG_EV;
    return pf;
#endif
}

// Wave W.6 Finding 2: Advisory scheduler polls do NOT guard payload memory ->
// __ATOMIC_RELAXED eliminates heavyweight PPC750CL lwsync (= full sync) bus drains!
static inline uint32_t t11_audren_active(void) {
    return __atomic_load_n(&g_audren_active, __ATOMIC_RELAXED);
}

static inline uint32_t t11_gx2_busy(void) {
    return __atomic_load_n(&g_gx2_replaying, __ATOMIC_RELAXED) |
           __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_RELAXED);
}

// Weak fallback bodies (0 undefined weak relocs; overridden by strong defs in t48 / t19)
__attribute__((weak)) void hle_game_0166c710(Cpu *c) {
    c->pc = 0x0166c710ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_011577a0(Cpu *c) {
    c->pc = 0x011577a0ull;
    rt_dispatch(c);
}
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

ACNH_ALWAYS_INLINE void t11_v_setf32_zero_hi(V128 *v, float f) {
    memset(v, 0, sizeof(*v));
    v_putf32(v, 0, f);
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

// Wave N Arch 1 E2: 0x0118b4f0 (16 insns): FieldCol::getBaseHeight wrapper -> tail hle_game_011577a0
ACNH_HOT void hle_game_0118b4f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x8 = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (x8 == 0u || m_ld64(m, x8 + 0xa0u) == 0ull || m_ld8(m, x8 + 0xf60u) != 0u) {
        float def_h = m_ldf32(m, m_ldp32(m, 0x042d6d70u));
        t11_v_setf32_zero_hi(&c->v[0], def_h);
        return;
    }
    uint64_t x0_in = c->x[0];
    uint64_t x1_in = c->x[1];
    c->x[0] = (uint64_t)(x8 + 0x28u);
    c->x[1] = x0_in;
    c->x[2] = x1_in;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_011577a0(c);
#else
    t11_call(c, 0x011577a0ull, c->x[30]);
#endif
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

#ifdef GAME_HOT_HLE_STANDALONE
// Inlined 0x01550850: signed-byte indexed terrain material/overlay entry lookup
static inline uint32_t helper_01550850(const uint8_t *m, uint32_t obj, uint8_t b_idx) {
    uint32_t cnt = m_ld32(m, obj + 8u);
    int32_t  idx = (int32_t)(int8_t)b_idx;
    if (cnt <= (uint32_t)idx) return 0x0445d880u;
    uint32_t arr  = m_ldp32(m, obj + 0x10u);
    uint32_t elem = arr + (uint32_t)(idx * 0x30);
    return ((int32_t)m_ld32(m, elem + 0x2cu) > 0) ? elem : 0x0445d880u;
}
#endif

// Inlined 0x0168bf70: userdata pointer (+0x3d0 if [obj+0x18] != 0)
static inline uint64_t helper_0168bf70(const uint8_t *m, uint32_t obj) {
    uint64_t p = m_ld64(m, obj + 0x18u);
    return (p != 0ull) ? (p + 0x3d0ull) : 0ull;
}

// Wave M NAMC-1: 0x010b6270 (7 insns, pc=0.70%, pure leaf):
// Returns 1 iff *(uint16_t*)x0 != *(uint16_t*)(*(uint64_t*)0x042d2598).
ACNH_HOT void hle_game_010b6270(Cpu *c) {
    const uint8_t *m = c->mem;
    uint16_t a = m_ld16(m, (uint32_t)c->x[0]);
    uint16_t b = m_ld16(m, m_ldp32(m, 0x042d2598u));
    c->x[0] = (a != b) ? 1ull : 0ull;
}

#ifdef GAME_HOT_HLE_STANDALONE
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
#endif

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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave W.8.2: Hoisted per-pass invariants for 0x015395f0 -> 0x01539a10 (0-ULP bit-exact):
//   - Eliminates per-tile reloads of g_mgr, d0, frame % 10 (divw), p70, grid, field_mgr,
//     material table, 0x014bfef0/0x017b0230 field_id=1 rect bounds, id_110, 0x042d2598,
//     frustum ptr, and d0 model table (cap/arr)!
//   - Inlines 0x014bfef0 -> 0x017b0230 bitset query with zero guest-stack GridCoord5 stores.
//   - Fuses side-effect-free 0x0168bd20 + 0x0168c050 + 0x0168bf70 into a single check.
typedef struct T11TileCtx {
    uint32_t d0;
    uint32_t d0_cap;
    uint64_t d0_arr;
    uint64_t fr;
    uint32_t grid;
    uint32_t grid_ox;
    uint32_t grid_oy;
    uint32_t grid_w;
    uint32_t grid_h;
    uint32_t grid_cap;
    uint32_t grid_arr;
    uint32_t mat_cnt;
    uint32_t mat_arr;
    int32_t  f_min_x;
    int32_t  f_max_x;
    int32_t  f_min_y;
    int32_t  f_max_y;
    int32_t  id_110;
    uint16_t k_2598_val;
    uint8_t  splash_active;
    uint8_t  has_f_rect;
    float    k_yoff_05;
    float    k_yoff_neg025;
} T11TileCtx;

static inline int32_t t11_asr32_1(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (int32_t)((u >> 1) | (u & 0x80000000u));
}

static void t11_init_tile_ctx(const uint8_t *m, uint32_t x20, T11TileCtx *ctx) {
    uint32_t g_mgr = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    uint32_t d0    = m_ldp32(m, g_mgr + 0xd0u);
    ctx->d0            = d0;
    ctx->splash_active = 0u;
    if (d0 != 0u) {
        int32_t frame = (int32_t)m_ld32(m, g_mgr + 0x140u);
        if (__builtin_expect((frame % 10) == 0, 0)) {
            uint32_t p70 = m_ldp32(m, g_mgr + 0x70u);
            if (m_ld8(m, p70 + 0xcfu) == 0u) {
                ctx->splash_active = 1u;
            }
        }
        uint32_t p58 = m_ldp32(m, g_mgr + 0x58u);
        ctx->fr      = (p58 != 0u) ? (uint64_t)(p58 + 0x138u) : 0ull;
        ctx->d0_cap  = m_ld32(m, d0 + 0x488u);
        ctx->d0_arr  = m_ld64(m, d0 + 0x490u);
    } else {
        ctx->fr     = 0ull;
        ctx->d0_cap = 0u;
        ctx->d0_arr = 0ull;
    }

    uint32_t grid = m_ldp32(m, x20 + 0x108u);
    ctx->grid = grid;
    if (grid != 0u) {
        ctx->grid_ox  = m_ld32(m, grid + 0x28u);
        ctx->grid_oy  = m_ld32(m, grid + 0x2cu);
        ctx->grid_w   = m_ld32(m, grid + 0x18u);
        ctx->grid_h   = m_ld32(m, grid + 0x1cu);
        ctx->grid_cap = m_ld32(m, grid + 0x30u);
        ctx->grid_arr = m_ldp32(m, grid + 0x38u);
    } else {
        ctx->grid_ox = ctx->grid_oy = ctx->grid_w = ctx->grid_h = ctx->grid_cap = ctx->grid_arr = 0u;
    }

    ctx->id_110     = (int32_t)m_ld32(m, x20 + 0x110u);
    ctx->mat_cnt    = 0u;
    ctx->mat_arr    = 0u;
    ctx->has_f_rect = 0u;
    ctx->f_min_x = ctx->f_max_x = ctx->f_min_y = ctx->f_max_y = 0;

    uint32_t fmgr_slot = m_ldp32(m, 0x042d1ba8u);
    uint32_t field_mgr = (fmgr_slot != 0u) ? m_ldp32(m, fmgr_slot) : 0u;
    if (field_mgr != 0u) {
        ctx->mat_cnt = m_ld32(m, field_mgr + 0x45b8u + 8u);
        ctx->mat_arr = m_ldp32(m, field_mgr + 0x45b8u + 0x10u);
        // 0x017b0230 -> 0x01a13a80(field_id=1): entry = *(field_mgr + 0x38), rect = entry ? entry + 0x38 : *(0x042e6d40)
        uint32_t entry = m_ldp32(m, field_mgr + 0x38u);
        uint32_t rect  = entry ? (entry + 0x38u) : m_ldp32(m, 0x042e6d40u);
        if (rect != 0u) {
            ctx->f_min_x    = (int32_t)m_ld32(m, rect + 0x10u);
            ctx->f_max_x    = (int32_t)m_ld32(m, rect + 0x20u);
            ctx->f_min_y    = (int32_t)m_ld32(m, rect + 0x14u);
            ctx->f_max_y    = (int32_t)m_ld32(m, rect + 0x24u);
            ctx->has_f_rect = 1u;
        }
    }

    uint32_t p2598    = m_ldp32(m, 0x042d2598u);
    ctx->k_2598_val   = (p2598 != 0u) ? m_ld16(m, p2598) : 0u;
    ctx->k_yoff_05    = m_ldf32(m, 0x039d605cu); // +0.05f
    ctx->k_yoff_neg025 = m_ldf32(m, 0x039d62fcu); // -0.025f
}

static inline uint32_t helper_0156b100_ctx(const T11TileCtx *ctx, int32_t tx, int32_t ty) {
    uint32_t dx = (uint32_t)tx - ctx->grid_ox;
    if (ctx->grid_w <= dx) return 0x04460d30u;
    uint32_t dy = (uint32_t)ty - ctx->grid_oy;
    if (ctx->grid_h <= dy) return 0x04460d30u;
    uint32_t idx = ctx->grid_w * dy + dx;
    return (ctx->grid_cap > idx) ? (ctx->grid_arr + (uint32_t)((int32_t)idx * 0x68)) : ctx->grid_arr;
}

static inline uint32_t helper_01550850_ctx(const uint8_t *m, const T11TileCtx *ctx, uint8_t b_idx) {
    int32_t idx = (int32_t)(int8_t)b_idx;
    if (ctx->mat_cnt <= (uint32_t)idx) return 0x0445d880u;
    uint32_t elem = ctx->mat_arr + (uint32_t)(idx * 0x30);
    return ((int32_t)m_ld32(m, elem + 0x2cu) > 0) ? elem : 0x0445d880u;
}

// Fused side-effect-free 0x0168bd20 + 0x0168c050 prefix: returns non-zero p18 iff 0x0168bd20 == 1.
static inline uint64_t helper_0168bd20_p18(const uint8_t *m, uint32_t obj, uint16_t k_2598_val) {
    uint16_t fl = m_ld16(m, obj + 0x10u);
    if ((fl & (1u << 6)) != 0u) return 0ull;
    if ((fl & (1u << 2)) != 0u) {
        if (m_ld64(m, obj + 8u) == 0ull) return 0ull;
    } else {
        if (m_ld16(m, obj) == k_2598_val) return 0ull;
    }
    return m_ld64(m, obj + 0x18u);
}

// Inlined 0x015683a0 (10u -> 5u GridCoord) + 0x014bfef0 -> 0x017b0230(0x0444be58, {gx,gz}, w2=0)
// 100% 0-ULP bit-exact, zero guest-stack stores, zero dispatch!
static inline uint32_t t11_014bfef0_inline(const uint8_t *m, const T11TileCtx *ctx,
                                           int32_t tx, int32_t ty) {
    if (__builtin_expect(ctx->has_f_rect == 0u, 0)) return 0u;
    int32_t gx, gz;
    // Exact identity proven across all |tx|,|ty| <= 100000 (0 mismatches vs 0x015683a0 float math)
    if (__builtin_expect((uint32_t)(tx + 100000) <= 200000u &&
                         (uint32_t)(ty + 100000) <= 200000u, 1)) {
        gx = tx * 2;
        gz = ty * 2;
    } else {
        float px = ((float)tx * 10.0f) + (5.0f * 0.5f);
        float pz = ((float)ty * 10.0f) + (5.0f * 0.5f);
        gx = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(px) / 5.0f) -
                       ((px < 0.0f) ? 1u : 0u));
        gz = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(pz) / 5.0f) -
                       ((pz < 0.0f) ? 1u : 0u));
    }
    if (ctx->f_min_x <= gx && gx <= ctx->f_max_x &&
        ctx->f_min_y <= gz && gz <= ctx->f_max_y) {
        uint32_t w9 = ((uint32_t)gz << 7) & 0xffffff00u;
        uint32_t w8 = w9 + (uint32_t)t11_asr32_1(gx);
        if ((w8 >> 15) != 0u) {
            return 0u;
        }
        uint32_t word = m_ld32(m, 0x0444be58u + ((w8 >> 5) << 2) + 8u);
        return (word >> (w8 & 31u)) & 1u;
    }
    return 0u;
}

static inline void helper_0166d190_submit_ctx(Cpu *c, const T11TileCtx *ctx,
                                              int32_t model_idx, uint32_t mtx_va,
                                              uint32_t core_idx, uint64_t userdata,
                                              uint32_t flag) {
    uint64_t model = (ctx->d0_cap > (uint32_t)model_idx)
                     ? (ctx->d0_arr + (uint64_t)((int64_t)model_idx * 0x4a8LL))
                     : ctx->d0_arr;
    c->x[0] = (uint64_t)ctx->d0;
    c->x[1] = model;
    c->x[2] = (uint64_t)mtx_va;
    c->x[3] = ctx->fr;
    c->x[4] = (uint64_t)core_idx;
    c->x[5] = userdata;
    c->x[6] = (uint64_t)(flag & 1u);
    hle_game_0166cf30(c);
}

// Single non-duplicated hot body for 0x01539a10 (6 register args r3..r8 on PPC EABI -> zero stack args).
static __attribute__((noinline)) ACNH_HOT void t11_01539a10_body(
        Cpu *c, const T11TileCtx *ctx,
        int32_t tx, int32_t ty, uint32_t sp_va, uint32_t core_idx) {
    uint8_t *m = c->mem;

    uint32_t x23      = helper_0156b100_ctx(ctx, tx, ty);
    uint32_t w8_c     = m_ld32(m, x23 + 0xcu);
    uint32_t has_flag = (w8_c >> 8) & 1u; // 0x0156a2e0 (byte [x23+0xd] bit 0)
    uint8_t  byte_1e  = m_ld8(m, x23 + 0x1eu);
    if (byte_1e == 0xffu && has_flag == 0u) return;

    uint32_t sp_58 = helper_01550850_ctx(m, ctx, byte_1e);

    // Inlined 0x01568360: 10-unit grid -> world (X, Z) center
    float wx = ((float)tx * 10.0f) + 5.0f;
    float wz = ((float)ty * 10.0f) + 5.0f;

    if (has_flag == 0u) {
        // Branch A (0x01539b9c): non-flag tile with bit 6 set
        if ((w8_c & (1u << 6)) == 0u) return;
        m_stf32(m, sp_va + 0x10u, wx);
        m_st32(m,  sp_va + 0x14u, 0u);
        m_stf32(m, sp_va + 0x18u, wz);
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        c->x[1] = 0ull;
        t11_call(c, 0x0118d400ull, 0x01539bd0ull);
        if (ctx->id_110 >= 0 && ctx->d0 != 0u) {
            float wy = v_getf32(&c->v[0], 0) + ctx->k_yoff_05;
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
            uint64_t ud = helper_0168bf70(m, sp_58);
            helper_0166d190_submit_ctx(c, ctx, ctx->id_110, sp_va + 0x10u, core_idx, ud, 0u);
        }
        return;
    }

    // Inlined 0x0154d020: height level -> float Y
    int32_t level = (int32_t)(int8_t)m_ld8(m, x23 + 0x10u);
    float   s8    = (level == 4) ? 0.0f : ((float)level * 15.0f);

    // Branch B1 (0x01539af4 / 0x01539cb0): optional water/slope/cliff sub-mesh at [x23 + 0x24]
    if ((w8_c & (1u << 14)) != 0u) {
        if (t11_014bfef0_inline(m, ctx, tx, ty) == 0u) {
            m_stf32(m, sp_va + 0x40u, wx);
            m_st32(m,  sp_va + 0x44u, 0u);
            m_stf32(m, sp_va + 0x48u, wz);
            c->x[0] = (uint64_t)(sp_va + 0x40u);
            c->x[1] = 0ull;
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x01539d00ull;
                hle_game_0118b4f0(c);
                c->x[30] = saved_lr;
            }
            int32_t id24 = (int32_t)(int16_t)m_ld16(m, x23 + 0x24u);
            if (id24 >= 0 && ctx->d0 != 0u) {
                float wy = v_getf32(&c->v[0], 0) + ctx->k_yoff_neg025;
                build_ident_trans_mtx34(m, sp_va + 0x10u, wx, wy, wz);
                helper_0166d190_submit_ctx(c, ctx, id24, sp_va + 0x10u, core_idx, 0ull, 1u);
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
            {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x01539b34ull;
                hle_game_0118b4f0(c);
                c->x[30] = saved_lr;
            }
            if (id24 >= 0 && ctx->d0 != 0u) {
                float wy = v_getf32(&c->v[0], 0) + ctx->k_yoff_neg025;
                build_ident_trans_mtx34(m, sp_va + 0x10u, wx, wy, wz);
                helper_0166d190_submit_ctx(c, ctx, id24, sp_va + 0x10u, core_idx, 0ull, 1u);
            }
        }
    }

    // Branch B2 (0x01539d6c): Layer 0 terrain mesh with 4-entry exact sin/cos LUT
    int32_t id_l0 = (int32_t)m_ld32(m, x23 + 0x14u);
    if (id_l0 >= 0 && ctx->d0 != 0u) {
        uint32_t q0 = (uint32_t)m_ld8(m, x23 + 0x1cu) & 3u;
        build_rot_y_mtx34(m, sp_va + 0x10u,
                          u32_to_f32(k_rot4_sin_bits[q0]),
                          u32_to_f32(k_rot4_cos_bits[q0]),
                          wx, s8, wz);
        helper_0166d190_submit_ctx(c, ctx, id_l0, sp_va + 0x10u, core_idx, 0ull,
                                   (w8_c >> 17) & 1u);
    }

    // Branch B3 (0x01539e94): Layer 1 overlay/snow mesh (fused 0168bd20 + 0168c050 + 0168bf70)
    uint64_t p18_active = helper_0168bd20_p18(m, sp_58, ctx->k_2598_val);
    uint32_t has_b4     = w8_c & (1u << 4);
    if (p18_active == 0ull && has_b4 == 0u) {
        return;
    }

    int32_t  sub_id;
    uint64_t sub_ud;
    if (p18_active == 0ull) {
        sub_id = (int32_t)m_ld32(m, x23 + 0x18u);
        sub_ud = 0ull;
    } else if (has_b4 == 0u) {
        sub_id = ctx->id_110;
        sub_ud = p18_active + 0x3d0ull;
    } else {
        uint32_t bit5 = ((uint32_t)m_ld8(m, (uint32_t)p18_active + 0x4b0u) >> 5) & 1u;
        sub_id = bit5 ? (int32_t)m_ld32(m, x23 + 0x18u) : ctx->id_110;
        sub_ud = p18_active + 0x3d0ull;
    }

    if (sub_id >= 0 && ctx->d0 != 0u) {
        float    wy1 = s8 + ctx->k_yoff_05;
        uint32_t q1  = (uint32_t)m_ld8(m, x23 + 0x1du) & 3u;
        build_rot_y_mtx34(m, sp_va + 0x10u,
                          u32_to_f32(k_rot4_sin_bits[q1]),
                          u32_to_f32(k_rot4_cos_bits[q1]),
                          wx, wy1, wz);
        helper_0166d190_submit_ctx(c, ctx, sub_id, sp_va + 0x10u, core_idx, sub_ud, 0u);
    }
}

static inline void t11_01539a10_loop_tile(Cpu *c, const T11TileCtx *ctx,
                                          int32_t tx, int32_t ty,
                                          uint32_t coord_va, uint32_t tile_sp,
                                          uint32_t core_idx) {
    if (__builtin_expect(ctx->splash_active != 0u, 0)) {
        uint8_t *m = c->mem;
        m_st32(m, coord_va + 8u,  (uint32_t)tx);
        m_st32(m, coord_va + 12u, (uint32_t)ty);
        c->x[0] = (uint64_t)ctx->d0;
        c->x[1] = (uint64_t)coord_va;
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x01539a64ull;
        hle_game_0166c710(c);
        c->x[30] = saved_lr;
    }
    if (__builtin_expect(ctx->grid != 0u, 1)) {
        t11_01539a10_body(c, ctx, tx, ty, tile_sp, core_idx);
    }
}
#endif

// ============================================================================
// Monster A-1: 0x01539a10 (405 insns, per-tile instanced model submitter)
//   - Inlines 0x0166c710 fast-path (skips on 9/10 frames when frame % 10 != 0)
//   - Inlines 0x0156b100, 0x0156a2e0, 0x0156a310, 0x01550850, 0x0154d020, 0x01568360
//   - Wave W.8.2: Inlines 0x014bfef0 -> 0x017b0230, fuses 0168bd20/0168c050, hoists T11TileCtx
//   - Replaces 0x0154c8d0 + sinf/cosf (2x per tile) with 4-entry exact float LUT
//   - Calls hle_game_0166cf30 directly in C via inlined 0x0166d190
// ============================================================================

ACNH_HOT void hle_game_01539a10(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x22 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];

    T11TileCtx ctx;
    t11_init_tile_ctx(m, x20, &ctx);
    if (__builtin_expect(ctx.splash_active != 0u, 0)) {
        c->x[0] = (uint64_t)ctx.d0;
        c->x[1] = (uint64_t)x22;
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x01539a64ull;
        hle_game_0166c710(c);
        c->x[30] = saved_lr;
    }
    if (ctx.grid == 0u) return;

    int32_t  tx       = (int32_t)m_ld32(m, x22 + 8u);
    int32_t  ty       = (int32_t)m_ld32(m, x22 + 12u);
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xe0ull);
    c->sp             = (uint64_t)sp_va;
    t11_01539a10_body(c, &ctx, tx, ty, sp_va, w19);
    c->sp = saved_sp;
#else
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
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M NAMC-1: Adaptive batched atomic tile claim on [counter_va] with exclusive upper bound `limit`:
// 8 tiles/batch while rem > 64, 4 while rem > 16, 2 tail for tight Core-1/Core-2 finish.
// Uses out-of-line ldx32/stx32 -> zero raw lwarx/stwcx. emitted in this TU.
static inline int32_t t11_claim_tile_batch_lt(Cpu *c, uint32_t counter_va, int32_t limit, int32_t *out_end) {
    uint32_t old_u, next_u;
    do {
        old_u = (uint32_t)ldx32(c, (uint64_t)counter_va);
        if ((int32_t)old_u >= limit) {
            *out_end = (int32_t)old_u;
            return (int32_t)old_u;
        }
        int64_t  rem  = (int64_t)limit - (int64_t)(int32_t)old_u;
        uint32_t maxb = (rem > 64LL) ? 8u : ((rem > 16LL) ? 4u : 2u);
        uint32_t take = (rem > (int64_t)maxb) ? maxb : (uint32_t)rem;
        next_u = old_u + take;
    } while (stx32(c, (uint64_t)counter_va, (uint64_t)next_u) != 0u);
    *out_end = (int32_t)next_u;
    return (int32_t)old_u;
}

// Wave M NAMC-1: Conservative 4x4 coarse tile-block frustum + shadow-cascade test.
// Matches 0x0173ca90 curved-world transform + 0x01047660 main frustum + DepthShadow
// cascade union with conservative R_block = 52.0f (> 36.14f half-diagonal of 4x4x45 block
// + max tile mesh radius + curved-world sag) so ZERO tiles pop at screen edges or shadows!
#ifndef __WIIU__
__attribute__((weak)) size_t g_guest_arena_size = 0;
#endif
static inline int t11_va_ok(uint32_t va, uint32_t sz) {
#ifdef ACNH_RT_HAS_GUEST_VA_OK
    return guest_va_ok((uint64_t)va, sz);
#else
    uint64_t hi = (g_guest_arena_size > 0u &&
                   (uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size < (uint64_t)GUEST_HI)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    uint64_t va64 = (uint64_t)va;
    uint64_t sz64 = (uint64_t)sz;
    return (va64 >= (uint64_t)GUEST_LO && sz64 <= hi && va64 <= hi - sz64);
#endif
}

static inline int t11_frustum_sphere(const uint8_t *m, uint32_t fr,
                                     float px, float py, float pz, float rad) {
    float z = m_ldf32(m, fr + 0x2cu) +
              (((m_ldf32(m, fr + 0x20u) * px) + (m_ldf32(m, fr + 0x24u) * py)) +
               (m_ldf32(m, fr + 0x28u) * pz));
    float nz = -z;
    if ((m_ldf32(m, fr + 0xe0u) - rad) > nz) return 0;
    if (m_ldf32(m, fr + 0xe4u) < (nz - rad)) return 0;

    float x = m_ldf32(m, fr + 0x0cu) +
              (((px * m_ldf32(m, fr + 0x00u)) + (py * m_ldf32(m, fr + 0x04u))) +
               (pz * m_ldf32(m, fr + 0x08u)));
    float y = m_ldf32(m, fr + 0x1cu) +
              (((px * m_ldf32(m, fr + 0x10u)) + (py * m_ldf32(m, fr + 0x14u))) +
               (pz * m_ldf32(m, fr + 0x18u)));

    float d0 = (((x * m_ldf32(m, fr + 0x104u)) + (y * m_ldf32(m, fr + 0x108u))) +
                (z * m_ldf32(m, fr + 0x10cu))) - m_ldf32(m, fr + 0x134u);
    if (!(d0 < rad)) return 0;
    float d1 = (((x * m_ldf32(m, fr + 0x110u)) + (y * m_ldf32(m, fr + 0x114u))) +
                (z * m_ldf32(m, fr + 0x118u))) - m_ldf32(m, fr + 0x138u);
    if (!(d1 < rad)) return 0;
    float d2 = (((x * m_ldf32(m, fr + 0x11cu)) + (y * m_ldf32(m, fr + 0x120u))) +
                (z * m_ldf32(m, fr + 0x124u))) - m_ldf32(m, fr + 0x13cu);
    if (!(d2 < rad)) return 0;
    float d3 = (((x * m_ldf32(m, fr + 0x128u)) + (y * m_ldf32(m, fr + 0x12cu))) +
                (z * m_ldf32(m, fr + 0x130u))) - m_ldf32(m, fr + 0x140u);
    return (d3 < rad) ? 1 : 0;
}

// Wave W E#2: Exact conservative WorldCurve horizon plane (matching 0x0173ca00 in t3.c).
// Rejects an entire 4x4 (16-tile) block ONLY when blend > 0, plane normal is unit-length
// (0.95 <= |n|^2 <= 1.05), (cz + R_HORIZ) < z_gate, and -(n . (wx,cy,cz) - dist) > R_HORIZ
// with conservative R_HORIZ = 56.0f (matching shadow pad; > max 4x4 curved half-extent + 16.5u
// FieldUnit tile radius -> 0 false culls!).
typedef struct T11HorizonPlane {
    float z_gate;
    float nx;
    float ny;
    float nz;
    float dist;
    int   valid;
} T11HorizonPlane;

static inline void t11_load_horizon_plane(const uint8_t *m, uint32_t g_mgr,
                                          T11HorizonPlane *out) {
    out->valid = 0;
    uint32_t h78 = m_ldp32(m, g_mgr + 0x78u);
    if (!t11_va_ok(h78, 0x70u)) {
        return;
    }
    if (!(m_ldf32(m, h78 + 0x3cu) > 0.0f)) {
        return;
    }
    float z_gate = m_ldf32(m, h78 + 0x58u);
    float nx     = m_ldf32(m, h78 + 0x60u);
    float ny     = m_ldf32(m, h78 + 0x64u);
    float nz     = m_ldf32(m, h78 + 0x68u);
    float dist   = m_ldf32(m, h78 + 0x6cu);
    float n2     = ((nx * nx) + (ny * ny)) + (nz * nz);
    if (isfinite(z_gate) && isfinite(dist) && isfinite(n2) &&
        n2 >= 0.95f && n2 <= 1.05f) {
        out->z_gate = z_gate;
        out->nx     = nx;
        out->ny     = ny;
        out->nz     = nz;
        out->dist   = dist;
        out->valid  = 1;
    }
}

static inline int t11_horizon_culls_block(const T11HorizonPlane *hp,
                                          float wx, float cy, float cz) {
    const float R_HORIZ = 56.0f;
    if (hp == NULL || !hp->valid) {
        return 0;
    }
    if (!((cz + R_HORIZ) < hp->z_gate)) {
        return 0;
    }
    float d = (((hp->nx * wx) + (hp->ny * cy)) + (hp->nz * cz)) - hp->dist;
    return ((-d) > R_HORIZ) ? 1 : 0;
}

// Wave W.6 Rank #2: Per-frame conservative 4x4 block off-screen shadow-only rejector.
// Strictly matches acnh_perf_should_cull_offscreen_shadow (gov3 sun-aware margins + R_BLK=38.0f
// worst-case 3D curved-block offset norm) ONLY when main_vis == 0, eliminating ~80% of wasted
// per-tile t3.c calls with literal 0 shadow change!
typedef struct T11OffShdCull {
    int     valid;
    int     has_outer_cap;
    float   cat_x, cat_z;
    float   back_thr;
    float   horiz_thr;
    float   side_thr[4];
    uint8_t side_valid[4];
} T11OffShdCull;

static void t11_init_offshd_cull(const uint8_t *m, uint32_t fr, float max_spr,
                                 int ev_shd_clamp, T11OffShdCull *out) {
    out->valid         = 0;
    out->has_outer_cap = 0;
    if (!t11_va_ok(fr, 0x144u)) {
        return;
    }
    bool  has_sun = false;
    float sun_lx = 0.0f, sun_ly = 0.0f, sun_lz = 0.0f;
    if (!acnh_perf_offscreen_shadow_blk_params(&has_sun, &sun_lx, &sun_ly, &sun_lz)) {
        return;
    }
    float l_vx = 0.0f, l_vy = 0.0f, l_vz = 0.0f;
    if (has_sun) {
        l_vx = ((sun_lx * m_ldf32(m, fr + 0x00u)) + (sun_ly * m_ldf32(m, fr + 0x04u))) +
               (sun_lz * m_ldf32(m, fr + 0x08u));
        l_vy = ((sun_lx * m_ldf32(m, fr + 0x10u)) + (sun_ly * m_ldf32(m, fr + 0x14u))) +
               (sun_lz * m_ldf32(m, fr + 0x18u));
        l_vz = ((sun_lx * m_ldf32(m, fr + 0x20u)) + (sun_ly * m_ldf32(m, fr + 0x24u))) +
               (sun_lz * m_ldf32(m, fr + 0x28u));
        if (!isfinite(l_vx) || !isfinite(l_vy) || !isfinite(l_vz)) {
            has_sun = false;
        }
    }
    const float R_BLK     = 38.0f;
    const float tight_thr = max_spr + 2.0f + R_BLK;
    const float full_side = 9.0f + 1.1f * max_spr + R_BLK;
    out->back_thr  = (has_sun && l_vz >= 0.20f) ? tight_thr : (8.0f + 1.1f * max_spr + R_BLK);
    out->horiz_thr = 38.0f + max_spr + R_BLK;
    for (uint32_t k = 0u; k < 4u; k++) {
        float nx  = m_ldf32(m, fr + 0x104u + k * 12u);
        float ny  = m_ldf32(m, fr + 0x108u + k * 12u);
        float nzp = m_ldf32(m, fr + 0x10cu + k * 12u);
        float n2  = ((nx * nx) + (ny * ny)) + (nzp * nzp);
        if (isfinite(n2) && n2 >= 0.95f && n2 <= 1.05f) {
            float thr = full_side;
            if (has_sun) {
                float dot_out = ((nx * l_vx) + (ny * l_vy)) + (nzp * l_vz);
                if (isfinite(dot_out) && dot_out >= 0.20f) {
                    thr = tight_thr;
                }
            }
            out->side_thr[k]   = thr;
            out->side_valid[k] = 1u;
        } else {
            out->side_thr[k]   = 0.0f;
            out->side_valid[k] = 0u;
        }
    }
    if (!ev_shd_clamp) {
        float cdist = acnh_perf_get_cam_dist();
        float cx = 0.0f, cz = 0.0f;
        if (isfinite(cdist) && cdist > 0.0f && cdist <= 65.0f &&
            acnh_perf_get_cam_at_xz(&cx, &cz) && isfinite(cx) && isfinite(cz)) {
            out->cat_x         = cx;
            out->cat_z         = cz;
            out->has_outer_cap = 1;
        }
    }
    out->valid = 1;
}

static inline int t11_offshd_culls_block(const uint8_t *m, uint32_t fr,
                                         const T11OffShdCull *osc,
                                         float wx, float wz,
                                         float cx, float cy, float cz) {
    if (osc == NULL || !osc->valid) {
        return 0;
    }
    if (osc->has_outer_cap) {
        float dx = wx - osc->cat_x;
        float dz = wz - osc->cat_z;
        if (((dx * dx) + (dz * dz)) > 19600.0f) {
            return 1;
        }
    }
    float vz = m_ldf32(m, fr + 0x2cu) +
               (((cx * m_ldf32(m, fr + 0x20u)) + (cy * m_ldf32(m, fr + 0x24u))) +
                (cz * m_ldf32(m, fr + 0x28u)));
    float nz = -vz;
    if (!isfinite(nz)) {
        return 0;
    }
    if (nz < -osc->back_thr || nz > osc->horiz_thr) {
        return 1;
    }
    float vx = m_ldf32(m, fr + 0x0cu) +
               (((cx * m_ldf32(m, fr + 0x00u)) + (cy * m_ldf32(m, fr + 0x04u))) +
                (cz * m_ldf32(m, fr + 0x08u)));
    float vy = m_ldf32(m, fr + 0x1cu) +
               (((cx * m_ldf32(m, fr + 0x10u)) + (cy * m_ldf32(m, fr + 0x14u))) +
                (cz * m_ldf32(m, fr + 0x18u)));
    if (!isfinite(vx) || !isfinite(vy)) {
        return 0;
    }
    for (uint32_t k = 0u; k < 4u; k++) {
        if (!osc->side_valid[k]) continue;
        float d = (((vx * m_ldf32(m, fr + 0x104u + k * 12u)) +
                    (vy * m_ldf32(m, fr + 0x108u + k * 12u))) +
                   (vz * m_ldf32(m, fr + 0x10cu + k * 12u))) -
                  m_ldf32(m, fr + 0x134u + (k << 2));
        if (isfinite(d) && d > osc->side_thr[k]) {
            return 1;
        }
    }
    return 0;
}

static int t11_block4x4_visible(const uint8_t *m, uint32_t g_mgr, uint32_t fr,
                                const T11HorizonPlane *hp,
                                const T11OffShdCull *osc,
                                int32_t bx, int32_t by, int check_shadows,
                                int ev_shd_clamp, float cat_x, float cat_z) {
    const float R_BLOCK = 52.0f;
    float wx = ((float)bx * 10.0f) + 20.0f;
    float wy = 22.5f;
    float wz = ((float)by * 10.0f) + 20.0f;

    // Exact 0x0173ca90 curved-world projection for main frustum
    float cx = wx, cy = wy, cz = wz;
    uint32_t h78 = m_ldp32(m, g_mgr + 0x78u);
    if (t11_va_ok(h78, 0x44u)) {
        float  s2    = m_ldf32(m, h78 + 0x38u);
        float  blend = m_ldf32(m, h78 + 0x3cu);
        float  curv  = m_ldf32(m, h78 + 0x40u);
        if (blend > 0.0f && curv != 0.0f && isfinite(curv)) {
            double d12 = le_ldf64(m + 0x039d4fa8u);
            double d2  = le_ldf64(m + 0x039d4eb0u);
            double d6  = le_ldf64(m + 0x039d50b0u);
            float ang  = (curv * m_ldf32(m, 0x039d5eccu)) * ((wz + s2) / m_ldf32(m, 0x039d5bb4u));
            float s13  = (float)((d2 / ((double)curv * d12)) + (double)wy);
            float cs   = cosf(ang);
            if (cs == 0.0f) cs = m_ldf32(m, 0x039d6404u);
            float sn   = sinf(ang);
            float inv_b = 1.0f - blend;
            double d3  = (double)(cs * s13) + (d6 / ((double)curv * d12));
            cz = ((sn * s13) * blend) + (wz * inv_b);
            cy = (float)((d3 * (double)blend) + (double)(wy * inv_b));
        }
    }

    if (t11_horizon_culls_block(hp, cx, cy, cz)) {
        return 0;
    }

    if (t11_frustum_sphere(m, fr, cx, cy, cz, R_BLOCK)) {
        return 1;
    }

    if (!check_shadows) {
        return 0;
    }

    // Wave W-A: Outdoor dialogue > 80u shadow-only 4x4 block clamp (strictly main_vis == 0!).
    // Preserves every tile inside <= 51.7u (+11.7u margin past 40u) while dropping far offscreen shadows.
    if (ev_shd_clamp) {
        float dx = wx - cat_x;
        float dz = wz - cat_z;
        if (((dx * dx) + (dz * dz)) > 6400.0f) {
            return 0;
        }
    }
    // Wave W.6 Rank #2: Conservative sun-aware off-screen shadow-only 4x4 block reject (strictly main_vis == 0!).
    if (t11_offshd_culls_block(m, fr, osc, wx, wz, cx, cy, cz)) {
        return 0;
    }

    // Check ALL active DepthShadow cascades (conservative union, matching t3.c helper_shadow_in_any_cascade)
    uint32_t p58 = m_ldp32(m, g_mgr + 0x58u);
    if (!t11_va_ok(p58, 0xe90u)) return 1;
    uint32_t x25 = m_ldp32(m, p58 + 0xe88u);
    if (!t11_va_ok(x25, 0x1a80u)) return 1;
    uint32_t a_cnt = m_ld32(m, x25 + 0x1a70u);
    uint32_t a_arr = m_ldp32(m, x25 + 0x1a78u);
    if (a_cnt == 0u || !t11_va_ok(a_arr, 0x380u)) return 1;

    // Conservative Z-lerp (0x0173cd10)
    float sz = wz;
    if (t11_va_ok(h78, 0x40u)) {
        float off = m_ldf32(m, h78 + 0x38u);
        float t   = m_ldf32(m, h78 + 0x3cu);
        sz = (sz * (1.0f - t)) + (t * (sz + off));
    }
    const float eff_r = R_BLOCK + 4.0f;

    // Test cascade set 0 (active light set; if multiple sets exist, check conservatively)
    uint32_t n_sets = (a_cnt > 2u) ? 2u : a_cnt;
    for (uint32_t si = 0u; si < n_sets; si++) {
        uint32_t elem = a_arr + si * 0x1010u;
        if (!t11_va_ok(elem, 0x380u)) return 1;
        int32_t c_num = (int32_t)m_ld32(m, elem + 0x238u);
        int32_t c_cap = (int32_t)m_ld32(m, elem + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t n_casc = (c_num < c_cap) ? c_num : c_cap;
        uint32_t casc_arr = m_ldp32(m, elem + 0x378u);
        if (n_casc <= 0 || n_casc > 8 || !t11_va_ok(casc_arr, (uint32_t)n_casc * 0x5d0u)) {
            return 1;
        }
        for (int32_t ci = 0; ci < n_casc; ci++) {
            uint32_t casc = casc_arr + (uint32_t)ci * 0x5d0u;
            int32_t nplanes = (int32_t)m_ld32(m, casc + 0x438u);
            if (nplanes < 1 || nplanes > 0x18) return 1;
            uint32_t pbase = casc + 0x43cu;
            int outside_ci = 0;
            for (int32_t k = 0; k < nplanes; k++) {
                uint32_t pl = pbase + ((uint32_t)k << 4);
                float d = (((wx * m_ldf32(m, pl + 0u)) + (wy * m_ldf32(m, pl + 4u))) +
                           (sz * m_ldf32(m, pl + 8u))) - m_ldf32(m, pl + 12u);
                if (eff_r < d) {
                    outside_ci = 1;
                    break;
                }
            }
            if (!outside_ci) {
                return 1;
            }
        }
    }
    return 0;
}

static inline int32_t t11_floor_div4(int32_t v) {
    return (v >= 0) ? (v >> 2) : -(((-v) + 3) >> 2);
}

static inline int32_t t11_claim_blk_batch_lt(Cpu *c, uint32_t counter_va, int32_t limit,
                                             int is_main_thread, int32_t *out_end) {
    uint32_t old_u, next_u;
    do {
        old_u = (uint32_t)ldx32(c, (uint64_t)counter_va);
        if ((int32_t)old_u >= limit) {
            *out_end = (int32_t)old_u;
            return (int32_t)old_u;
        }
        int64_t  rem  = (int64_t)limit - (int64_t)(int32_t)old_u;
        // Wave O Arch 3 Cut O3b: Core 2 claims 1 block (<=16 tiles) at a time so AudRen yield
        // latency stays tiny; Core 1 claims up to 2 blocks while >12 remain.
        uint32_t maxb = is_main_thread ? ((rem > 12LL) ? 2u : 1u) : 1u;
        uint32_t take = (rem > (int64_t)maxb) ? maxb : (uint32_t)rem;
        next_u = old_u + take;
    } while (stx32(c, (uint64_t)counter_va, (uint64_t)next_u) != 0u);
    *out_end = (int32_t)next_u;
    return (int32_t)old_u;
}

// Wave N Arch 1 E2 + Wave O Cut O3b: Shared per-frame 32B 4x4 block frustum/shadow visibility
// bitmap computed ONCE on Core 1 before optional Core-2 fan-out (strictly read-only during
// execution!), plus lossless Core-2 AudRen mid-block handoff slot drained on Core 1 after join.
typedef struct T11FrcBlkVis {
    uint32_t self_va;
    int32_t  c_min_x, c_min_y, c_max_x, c_max_y;
    int32_t  bmin_x, bmin_y, nbx, nby;
    uint32_t vis_bits[8];   // 32-byte 4x4 block visibility bitmap (up to 256 blocks)
    uint16_t vis_blks[256]; // packed (by_i << 8) | bx_i for ONLY visible 4x4 blocks
    uint32_t n_vis_blks;
    uint8_t  use_blk_cull;
    uint8_t  ready;
    int32_t  c2_rem_bi;
    int32_t  c2_rem_ty;
    volatile uint32_t c2_rem_valid;
} T11FrcBlkVis;

static T11FrcBlkVis s_t11_frc_vis;

// Wave O Arch 3 Cut O3b: Cache the ~13 curved-world row terms (cosf/sinf + d2/(h_curv*d12))
// keyed by (bmin_y, nby, flags, h_curv_bits, h_blend_bits, h_s2_bits) on Core 1!
#define T11_CURV_ROW_CACHE_MAX 64
typedef struct T11CurvRowCache {
    int32_t  bmin_y;
    int32_t  nby;
    uint32_t h_curv_bits;
    uint32_t h_blend_bits;
    uint32_t h_s2_bits;
    uint8_t  flags;
    uint8_t  valid;
    float    cy[T11_CURV_ROW_CACHE_MAX];
    float    cz[T11_CURV_ROW_CACHE_MAX];
    float    sz[T11_CURV_ROW_CACHE_MAX];
} T11CurvRowCache;

static T11CurvRowCache s_t11_curv_rows;

static inline uint32_t t11_f32_bits(float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    return u;
}

static void t11_eval_curv_rows(const uint8_t *m, uint32_t g_mgr_va,
                               int32_t bmin_y, int32_t nby,
                               float *out_cy, float *out_cz, float *out_sz) {
    const float wy = 22.5f;
    uint32_t h78 = m_ldp32(m, g_mgr_va + 0x78u);
    int   has_h78_curv = t11_va_ok(h78, 0x44u);
    int   has_h78_zoff = t11_va_ok(h78, 0x40u);
    float h_s2    = has_h78_zoff ? m_ldf32(m, h78 + 0x38u) : 0.0f;
    float h_blend = has_h78_zoff ? m_ldf32(m, h78 + 0x3cu) : 0.0f;
    float h_curv  = has_h78_curv ? m_ldf32(m, h78 + 0x40u) : 0.0f;
    int   do_curv = (has_h78_curv && h_blend > 0.0f && h_curv != 0.0f && isfinite(h_curv));

    uint8_t  flags        = (uint8_t)((do_curv ? 1u : 0u) | (has_h78_zoff ? 2u : 0u));
    uint32_t h_curv_bits  = t11_f32_bits(h_curv);
    uint32_t h_blend_bits = t11_f32_bits(h_blend);
    uint32_t h_s2_bits    = t11_f32_bits(h_s2);

    if (__builtin_expect(
            nby <= T11_CURV_ROW_CACHE_MAX &&
            s_t11_curv_rows.valid != 0u &&
            s_t11_curv_rows.bmin_y == bmin_y &&
            s_t11_curv_rows.nby == nby &&
            s_t11_curv_rows.flags == flags &&
            s_t11_curv_rows.h_curv_bits == h_curv_bits &&
            s_t11_curv_rows.h_blend_bits == h_blend_bits &&
            s_t11_curv_rows.h_s2_bits == h_s2_bits, 1)) {
        memcpy(out_cy, s_t11_curv_rows.cy, (size_t)nby * sizeof(float));
        memcpy(out_cz, s_t11_curv_rows.cz, (size_t)nby * sizeof(float));
        memcpy(out_sz, s_t11_curv_rows.sz, (size_t)nby * sizeof(float));
        return;
    }

    float  c_ecc = 0.0f, c_bb4 = 0.0f, c_404 = 0.0f;
    float  s13 = 0.0f, inv_b = 1.0f - h_blend;
    double d6_div = 0.0;
    float  h_curv_ecc = 0.0f;
    if (do_curv) {
        double d12 = le_ldf64(m + 0x039d4fa8u);
        double d2  = le_ldf64(m + 0x039d4eb0u);
        double d6  = le_ldf64(m + 0x039d50b0u);
        c_ecc = m_ldf32(m, 0x039d5eccu);
        c_bb4 = m_ldf32(m, 0x039d5bb4u);
        c_404 = m_ldf32(m, 0x039d6404u);
        double curv_d12 = (double)h_curv * d12;
        s13        = (float)((d2 / curv_d12) + (double)wy);
        d6_div     = d6 / curv_d12;
        h_curv_ecc = h_curv * c_ecc;
    }

    for (int32_t by_i = 0; by_i < nby; by_i++) {
        int32_t by = (bmin_y + by_i) * 4;
        float wz = ((float)by * 10.0f) + 20.0f;
        float cy = wy, cz = wz;
        if (do_curv) {
            float ang = h_curv_ecc * ((wz + h_s2) / c_bb4);
            float cs  = cosf(ang);
            if (cs == 0.0f) cs = c_404;
            float sn  = sinf(ang);
            double d3 = (double)(cs * s13) + d6_div;
            cz = ((sn * s13) * h_blend) + (wz * inv_b);
            cy = (float)((d3 * (double)h_blend) + (double)(wy * inv_b));
        }
        float sz = wz;
        if (has_h78_zoff) {
            sz = (sz * inv_b) + (h_blend * (sz + h_s2));
        }
        out_cy[by_i] = cy;
        out_cz[by_i] = cz;
        out_sz[by_i] = sz;
    }

    if (nby <= T11_CURV_ROW_CACHE_MAX) {
        s_t11_curv_rows.bmin_y       = bmin_y;
        s_t11_curv_rows.nby          = nby;
        s_t11_curv_rows.h_curv_bits  = h_curv_bits;
        s_t11_curv_rows.h_blend_bits = h_blend_bits;
        s_t11_curv_rows.h_s2_bits    = h_s2_bits;
        s_t11_curv_rows.flags        = flags;
        memcpy(s_t11_curv_rows.cy, out_cy, (size_t)nby * sizeof(float));
        memcpy(s_t11_curv_rows.cz, out_cz, (size_t)nby * sizeof(float));
        memcpy(s_t11_curv_rows.sz, out_sz, (size_t)nby * sizeof(float));
        s_t11_curv_rows.valid        = 1u;
    }
}

static int t11_block4x4_visible_row(const uint8_t *m, uint32_t g_mgr, uint32_t fr,
                                    const T11HorizonPlane *hp,
                                    const T11OffShdCull *osc,
                                    int32_t bx, float wz, float cy, float cz, float sz,
                                    int check_shadows, int ev_shd_clamp,
                                    float cat_x, float cat_z) {
    const float R_BLOCK = 52.0f;
    float wx = ((float)bx * 10.0f) + 20.0f;
    float wy = 22.5f;

    if (t11_horizon_culls_block(hp, wx, cy, cz)) {
        return 0;
    }

    if (t11_frustum_sphere(m, fr, wx, cy, cz, R_BLOCK)) {
        return 1;
    }
    if (!check_shadows) {
        return 0;
    }
    // Wave W-A: Outdoor dialogue > 80u shadow-only 4x4 block clamp (strictly main_vis == 0!).
    if (ev_shd_clamp) {
        float dx = wx - cat_x;
        float dz = wz - cat_z;
        if (((dx * dx) + (dz * dz)) > 6400.0f) {
            return 0;
        }
    }
    // Wave W.6 Rank #2: Conservative sun-aware off-screen shadow-only 4x4 block reject (strictly main_vis == 0!).
    if (t11_offshd_culls_block(m, fr, osc, wx, wz, wx, cy, cz)) {
        return 0;
    }

    uint32_t p58 = m_ldp32(m, g_mgr + 0x58u);
    if (!t11_va_ok(p58, 0xe90u)) return 1;
    uint32_t x25 = m_ldp32(m, p58 + 0xe88u);
    if (!t11_va_ok(x25, 0x1a80u)) return 1;
    uint32_t a_cnt = m_ld32(m, x25 + 0x1a70u);
    uint32_t a_arr = m_ldp32(m, x25 + 0x1a78u);
    if (a_cnt == 0u || !t11_va_ok(a_arr, 0x380u)) return 1;

    const float eff_r = R_BLOCK + 4.0f;
    uint32_t n_sets = (a_cnt > 2u) ? 2u : a_cnt;
    for (uint32_t si = 0u; si < n_sets; si++) {
        uint32_t elem = a_arr + si * 0x1010u;
        if (!t11_va_ok(elem, 0x380u)) return 1;
        int32_t c_num = (int32_t)m_ld32(m, elem + 0x238u);
        int32_t c_cap = (int32_t)m_ld32(m, elem + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t n_casc = (c_num < c_cap) ? c_num : c_cap;
        uint32_t casc_arr = m_ldp32(m, elem + 0x378u);
        if (n_casc <= 0 || n_casc > 8 || !t11_va_ok(casc_arr, (uint32_t)n_casc * 0x5d0u)) {
            return 1;
        }
        for (int32_t ci = 0; ci < n_casc; ci++) {
            uint32_t casc = casc_arr + (uint32_t)ci * 0x5d0u;
            int32_t nplanes = (int32_t)m_ld32(m, casc + 0x438u);
            if (nplanes < 1 || nplanes > 0x18) return 1;
            uint32_t pbase = casc + 0x43cu;
            int outside_ci = 0;
            for (int32_t k = 0; k < nplanes; k++) {
                uint32_t pl = pbase + ((uint32_t)k << 4);
                float d = (((wx * m_ldf32(m, pl + 0u)) + (wy * m_ldf32(m, pl + 4u))) +
                           (sz * m_ldf32(m, pl + 8u))) - m_ldf32(m, pl + 12u);
                if (eff_r < d) {
                    outside_ci = 1;
                    break;
                }
            }
            if (!outside_ci) {
                return 1;
            }
        }
    }
    return 0;
}

void game_hot_hle_t11_frc_prep_blk_bitmap(const uint8_t *m, uint32_t self_va) {
    s_t11_frc_vis.ready = 0u;
    uint32_t x20 = m_ldp32(m, self_va + 0x100u);
    if (!t11_va_ok(x20, 0x30u)) return;

    int32_t g_min_x = (int32_t)m_ld32(m, self_va + 0xe0u);
    int32_t g_min_y = (int32_t)m_ld32(m, self_va + 0xe4u);
    int32_t g_max_x = (int32_t)m_ld32(m, self_va + 0xf0u);
    int32_t g_max_y = (int32_t)m_ld32(m, self_va + 0xf4u);
    if (g_min_x > g_max_x || g_min_y > g_max_y) return;

    int32_t r_min_x = (int32_t)m_ld32(m, x20 + 0x18u);
    int32_t r_min_y = (int32_t)m_ld32(m, x20 + 0x1cu);
    int32_t r_max_x = (int32_t)m_ld32(m, x20 + 0x28u);
    int32_t r_max_y = (int32_t)m_ld32(m, x20 + 0x2cu);

    int32_t c_min_x = (g_min_x > r_min_x) ? g_min_x : r_min_x;
    int32_t c_min_y = (g_min_y > r_min_y) ? g_min_y : r_min_y;
    int32_t c_max_x = (g_max_x < r_max_x) ? g_max_x : r_max_x;
    int32_t c_max_y = (g_max_y < r_max_y) ? g_max_y : r_max_y;
    if (c_min_x > c_max_x || c_min_y > c_max_y) return;

    int32_t bmin_x = t11_floor_div4(c_min_x);
    int32_t bmax_x = t11_floor_div4(c_max_x);
    int32_t bmin_y = t11_floor_div4(c_min_y);
    int32_t bmax_y = t11_floor_div4(c_max_y);
    int32_t nbx    = (bmax_x - bmin_x) + 1;
    int32_t nby    = (bmax_y - bmin_y) + 1;
    if (nbx <= 0 || nby <= 0 || nbx > 256 || nby > 256 || (nbx * nby) > 256) {
        return;
    }

    // Exact same block-cull eligibility & shadow check semantics as hle_game_015395f0
    uint32_t g_mgr_va = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (!t11_va_ok(g_mgr_va, 0x150u)) return;
    uint32_t p58 = m_ldp32(m, g_mgr_va + 0x58u);
    if (!t11_va_ok(p58, 0x280u)) return;
    uint32_t fr_va = p58 + 0x138u;
    uint32_t d0 = m_ldp32(m, g_mgr_va + 0xd0u);
    if (d0 != 0u && ((int32_t)m_ld32(m, g_mgr_va + 0x140u) % 10) == 0) {
        uint32_t p70 = m_ldp32(m, g_mgr_va + 0x70u);
        if (!t11_va_ok(p70, 0xd0u) || m_ld8(m, p70 + 0xcfu) == 0u) {
            return; // 1/10 water-splash frame: disable block cull
        }
    }
    // Wave O Arch 4 Cut C1 + Wave Q17 + Wave W-A/E#2: honor pre-evaluated Stage-1 shadow skip,
    // clean DepthShadow OFF, outdoor dialogue >80u shadow-only clamp, and WorldCurve horizon plane!
    // (t11_block4x4_visible_row still tests Main Color frustum first; chk_shadows==0 ONLY skips shadow cascades!)
    const uint32_t pf = t11_perf_flags();
    int chk_shadows = (pf & (ACNH_PF_SHADOW_SKIPPED |
                             ACNH_PF_SHD_PREEVAL_SKIP |
                             ACNH_PF_CLEAN_SHD_OFF)) ? 0 : 1;
    float cat_x = 0.0f, cat_z = 0.0f;
    int ev_shd_clamp = (chk_shadows &&
                        (pf & ACNH_PF_OUTDOOR_DLG_EV) != 0u &&
                        acnh_perf_get_cam_at_xz(&cat_x, &cat_z) &&
                        isfinite(cat_x) && isfinite(cat_z)) ? 1 : 0;
    T11HorizonPlane hp;
    t11_load_horizon_plane(m, g_mgr_va, &hp);
    T11OffShdCull osc;
    osc.valid = 0;
    if (chk_shadows) {
        t11_init_offshd_cull(m, fr_va, 24.0f, ev_shd_clamp, &osc);
    }

    float row_cy[256], row_cz[256], row_sz[256];
    t11_eval_curv_rows(m, g_mgr_va, bmin_y, nby, row_cy, row_cz, row_sz);

    memset(s_t11_frc_vis.vis_bits, 0, sizeof(s_t11_frc_vis.vis_bits));
    uint32_t n_vis = 0u;

    for (int32_t by_i = 0; by_i < nby; by_i++) {
        int32_t by = (bmin_y + by_i) * 4;
        float   wz = ((float)by * 10.0f) + 20.0f;
        float   cy = row_cy[by_i];
        float   cz = row_cz[by_i];
        float   sz = row_sz[by_i];
        const T11HorizonPlane *row_hp = (hp.valid && ((cz + 56.0f) < hp.z_gate)) ? &hp : NULL;
        uint32_t row_base = (uint32_t)(by_i * nbx);
        for (int32_t bx_i = 0; bx_i < nbx; bx_i++) {
            int32_t bx = (bmin_x + bx_i) * 4;
            if (t11_block4x4_visible_row(m, g_mgr_va, fr_va, row_hp, &osc, bx, wz, cy, cz, sz,
                                         chk_shadows, ev_shd_clamp, cat_x, cat_z)) {
                uint32_t bit = row_base + (uint32_t)bx_i;
                s_t11_frc_vis.vis_bits[bit >> 5] |= (1u << (bit & 31u));
                s_t11_frc_vis.vis_blks[n_vis++] = (uint16_t)(((uint32_t)by_i << 8) | (uint32_t)bx_i);
            }
        }
    }

    s_t11_frc_vis.self_va      = self_va;
    s_t11_frc_vis.c_min_x      = c_min_x;
    s_t11_frc_vis.c_min_y      = c_min_y;
    s_t11_frc_vis.c_max_x      = c_max_x;
    s_t11_frc_vis.c_max_y      = c_max_y;
    s_t11_frc_vis.bmin_x       = bmin_x;
    s_t11_frc_vis.bmin_y       = bmin_y;
    s_t11_frc_vis.nbx          = nbx;
    s_t11_frc_vis.nby          = nby;
    s_t11_frc_vis.n_vis_blks   = n_vis;
    s_t11_frc_vis.use_blk_cull = 1u;
    s_t11_frc_vis.c2_rem_bi    = 0;
    s_t11_frc_vis.c2_rem_ty    = 0;
    s_t11_frc_vis.c2_rem_valid = 0u;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    s_t11_frc_vis.ready        = 1u;
}

void game_hot_hle_t11_frc_finish_c2_handoff(Cpu *c, uint32_t self_va) {
    if (__builtin_expect(__atomic_load_n(&s_t11_frc_vis.c2_rem_valid, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return;
    }
    s_t11_frc_vis.c2_rem_valid = 0u;
    if (s_t11_frc_vis.ready == 0u || s_t11_frc_vis.self_va != self_va) {
        return;
    }
    int32_t bi = s_t11_frc_vis.c2_rem_bi;
    if (bi < 0 || (uint32_t)bi >= s_t11_frc_vis.n_vis_blks) {
        return;
    }
    uint16_t packed = s_t11_frc_vis.vis_blks[bi];
    int32_t bx  = (s_t11_frc_vis.bmin_x + (int32_t)(packed & 0xffu)) * 4;
    int32_t by  = (s_t11_frc_vis.bmin_y + (int32_t)(packed >> 8)) * 4;
    int32_t tx0 = (bx > s_t11_frc_vis.c_min_x) ? bx : s_t11_frc_vis.c_min_x;
    int32_t tx1 = (bx + 3 < s_t11_frc_vis.c_max_x) ? (bx + 3) : s_t11_frc_vis.c_max_x;
    int32_t ty0 = s_t11_frc_vis.c2_rem_ty;
    int32_t ty1 = (by + 3 < s_t11_frc_vis.c_max_y) ? (by + 3) : s_t11_frc_vis.c_max_y;
    if (ty0 > ty1 || tx0 > tx1) {
        return;
    }
    uint8_t *m = c->mem;
    T11TileCtx tile_ctx;
    t11_init_tile_ctx(m, self_va, &tile_ctx);
    uint64_t saved_sp = c->sp;
    uint32_t tile_sp  = (uint32_t)(saved_sp - 0x100ull);
    uint32_t coord_va = tile_sp + 0xe0u;
    m_st64(m, coord_va, m_ld64(m, 0x042e49e8u) + 0x10ull);
    c->sp = (uint64_t)tile_sp;
    for (int32_t ty = ty0; ty <= ty1; ty++) {
        for (int32_t tx = tx0; tx <= tx1; tx++) {
            t11_01539a10_loop_tile(c, &tile_ctx, tx, ty, coord_va, tile_sp, 0u);
        }
    }
    c->sp = saved_sp;
}

void game_hot_hle_t11_frc_clear_blk_bitmap(void) {
    s_t11_frc_vis.ready = 0u;
    s_t11_frc_vis.c2_rem_valid = 0u;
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
    uint32_t core_idx       = (__atomic_load_n(&g_frc_active, __ATOMIC_RELAXED) != 0u)
                                  ? game_hot_hle_t14_frc_alloc_slot()
                                  : raw_core;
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
    uint32_t ctr_va   = x19 + 0xf8u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20: Pre-loop frustum rect clamp [g_min, g_max] ∩ [r_min, r_max]
    // Eliminates 70-85% of empty tile iterations before atomic claiming!
    if (__builtin_expect(width > 0 && g_min_x <= g_max_x && g_min_y <= g_max_y, 1)) {
        // Wave W.8.2: Hoist all loop-invariant pointers/bounds/tables ONCE per pass!
        T11TileCtx tile_ctx;
        t11_init_tile_ctx(m, x19, &tile_ctx);
        uint32_t tile_sp  = (uint32_t)(saved_sp - 0x100ull);
        uint32_t coord_va = tile_sp + 0xe0u;
        m_st64(m, coord_va, m_ld64(m, 0x042e49e8u) + 0x10ull);
        c->sp = (uint64_t)tile_sp;

        int32_t c_min_x = (g_min_x > r_min_x) ? g_min_x : r_min_x;
        int32_t c_min_y = (g_min_y > r_min_y) ? g_min_y : r_min_y;
        int32_t c_max_x = (g_max_x < r_max_x) ? g_max_x : r_max_x;
        int32_t c_max_y = (g_max_y < r_max_y) ? g_max_y : r_max_y;

        if (c_min_x <= c_max_x && c_min_y <= c_max_y) {
            // Wave N Arch 1 E2: Fast path using precomputed 32B 4x4 block visibility bitmap
            // (computed ONCE on Core 1 before fan-out — zero duplicate trig/frustum math,
            // zero invisible tile claims!).
            if (__builtin_expect(
                    s_t11_frc_vis.ready != 0u &&
                    s_t11_frc_vis.use_blk_cull != 0u &&
                    s_t11_frc_vis.self_va == x19 &&
                    s_t11_frc_vis.c_min_x == c_min_x &&
                    s_t11_frc_vis.c_min_y == c_min_y &&
                    s_t11_frc_vis.c_max_x == c_max_x &&
                    s_t11_frc_vis.c_max_y == c_max_y, 1)) {
                int32_t n_vis = (int32_t)s_t11_frc_vis.n_vis_blks;
                int32_t blk_worker_stop = n_vis - 4;
                int32_t bmin_x = s_t11_frc_vis.bmin_x;
                int32_t bmin_y = s_t11_frc_vis.bmin_y;
                for (;;) {
                    if (!is_main_thread) {
                        if (blk_worker_stop <= 0 ||
                            (raw_core == 2u && t11_audren_active() != 0u) ||
                            (raw_core == 1u && t11_gx2_busy() != 0u) ||
                            (int32_t)m_ld32(m, ctr_va) >= blk_worker_stop) {
                            break;
                        }
                    }
                    int32_t end_blk;
                    int32_t base_blk = t11_claim_blk_batch_lt(c, ctr_va, n_vis, is_main_thread, &end_blk);
                    if (base_blk >= n_vis) {
                        break;
                    }
                    int c2_yielded = 0;
                    for (int32_t bi = base_blk; bi < end_blk; bi++) {
                        uint16_t packed = s_t11_frc_vis.vis_blks[bi];
                        int32_t bx = (bmin_x + (int32_t)(packed & 0xffu)) * 4;
                        int32_t by = (bmin_y + (int32_t)(packed >> 8)) * 4;
                        int32_t tx0 = (bx > c_min_x) ? bx : c_min_x;
                        int32_t tx1 = (bx + 3 < c_max_x) ? (bx + 3) : c_max_x;
                        int32_t ty0 = (by > c_min_y) ? by : c_min_y;
                        int32_t ty1 = (by + 3 < c_max_y) ? (by + 3) : c_max_y;
                        for (int32_t ty = ty0; ty <= ty1; ty++) {
                            if (raw_core == 2u && t11_audren_active() != 0u) {
                                // Wave O Cut O3b + Wave W C2#4a: lossless Core-2-ONLY AudRen yield
                                // mid-block (Core 0 raw_core==1u NEVER touches c2_rem_* -> zero race!);
                                // Core 2 claims 1 block at a time, so handing (bi, ty..ty1)
                                // to Core 1 after join guarantees 0 dropped tiles!
                                s_t11_frc_vis.c2_rem_bi = bi;
                                s_t11_frc_vis.c2_rem_ty = ty;
                                __atomic_thread_fence(__ATOMIC_RELEASE);
                                s_t11_frc_vis.c2_rem_valid = 1u;
                                c2_yielded = 1;
                                break;
                            }
                            for (int32_t tx = tx0; tx <= tx1; tx++) {
                                t11_01539a10_loop_tile(c, &tile_ctx, tx, ty, coord_va, tile_sp, core_idx);
                            }
                        }
                        if (c2_yielded) {
                            break;
                        }
                    }
                    if (c2_yielded) {
                        break;
                    }
                }
            } else {
                int32_t c_width     = (c_max_x - c_min_x) + 1;
                int32_t c_total     = ((c_max_y - c_min_y) + 1) * c_width;
                int32_t worker_stop = c_total - 16;

                // Wave M NAMC-1: 4x4 coarse tile-block frustum rejection setup
                // Disabled on 1/10 water-splash frames (frame % 10 == 0) so 0x0166c710 runs on all tiles.
                uint32_t g_mgr_va = m_ldp32(m, m_ldp32(m, 0x042d0780u));
                uint32_t fr_va    = 0u;
                int      use_blk_cull = 0;
                int      chk_shadows  = 1;
                int      ev_shd_clamp = 0;
                float    cat_x = 0.0f, cat_z = 0.0f;
                T11HorizonPlane hp;
                hp.valid = 0;
                T11OffShdCull osc;
                osc.valid = 0;
                if (t11_va_ok(g_mgr_va, 0x150u)) {
                    uint32_t p58 = m_ldp32(m, g_mgr_va + 0x58u);
                    if (t11_va_ok(p58, 0x280u)) {
                        fr_va = p58 + 0x138u;
                        if (tile_ctx.splash_active == 0u) {
                            use_blk_cull = 1;
                            {
                                const uint32_t pf = t11_perf_flags();
                                chk_shadows  = (pf & (ACNH_PF_SHADOW_SKIPPED |
                                                      ACNH_PF_SHD_PREEVAL_SKIP |
                                                      ACNH_PF_CLEAN_SHD_OFF)) ? 0 : 1;
                                ev_shd_clamp = (chk_shadows &&
                                                (pf & ACNH_PF_OUTDOOR_DLG_EV) != 0u &&
                                                acnh_perf_get_cam_at_xz(&cat_x, &cat_z) &&
                                                isfinite(cat_x) && isfinite(cat_z)) ? 1 : 0;
                            }
                            t11_load_horizon_plane(m, g_mgr_va, &hp);
                            if (chk_shadows) {
                                t11_init_offshd_cull(m, fr_va, 24.0f, ev_shd_clamp, &osc);
                            }
                        }
                    }
                }
                // 64-entry direct-mapped 4x4 block visibility cache (320 bytes on stack)
                uint32_t blk_tag[64];
                uint8_t  blk_vis[64];
                if (use_blk_cull) {
                    memset(blk_tag, 0xff, sizeof(blk_tag));
                }
                int32_t last_bx = INT32_MIN, last_by = INT32_MIN;
                int     last_bvis = 1;

                for (;;) {
                    if (!is_main_thread) {
                        if (worker_stop <= 0 ||
                            (raw_core == 2u && t11_audren_active() != 0u) ||
                            (raw_core == 1u && t11_gx2_busy() != 0u) ||
                            (int32_t)m_ld32(m, ctr_va) >= worker_stop) {
                            break;
                        }
                    }
                    int32_t end_idx;
                    int32_t base_idx = t11_claim_tile_batch_lt(c, ctr_va, c_total, &end_idx);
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
                        if (use_blk_cull) {
                            int32_t bx = tx & ~3;
                            int32_t by = ty & ~3;
                            int bvis;
                            if (bx == last_bx && by == last_by) {
                                bvis = last_bvis;
                            } else {
                                uint32_t tag  = (((uint32_t)bx & 0xffffu) << 16) | ((uint32_t)by & 0xffffu);
                                uint32_t slot = (((uint32_t)(bx >> 2) * 7u) ^ (uint32_t)(by >> 2)) & 63u;
                                if (blk_tag[slot] == tag) {
                                    bvis = (int)blk_vis[slot];
                                } else {
                                    bvis = t11_block4x4_visible(m, g_mgr_va, fr_va, &hp, &osc, bx, by,
                                                                chk_shadows, ev_shd_clamp, cat_x, cat_z);
                                    blk_tag[slot] = tag;
                                    blk_vis[slot] = (uint8_t)bvis;
                                }
                                last_bx   = bx;
                                last_by   = by;
                                last_bvis = bvis;
                            }
                            if (!bvis) {
                                continue;
                            }
                        }
                        t11_01539a10_loop_tile(c, &tile_ctx, tx, ty, coord_va, tile_sp, core_idx);
                    }
                }
            }
        }

        // Preserve Nintendo's inclusive idx == total tile (g_min_x, g_max_y + 1) on Core 1
        if (is_main_thread &&
            g_min_x >= r_min_x && g_min_x <= r_max_x &&
            (g_max_y + 1) >= r_min_y && (g_max_y + 1) <= r_max_y) {
            t11_01539a10_loop_tile(c, &tile_ctx, g_min_x, g_max_y + 1, coord_va, tile_sp, core_idx);
        }

        c->sp   = saved_sp;
        c->x[0] = 1ull;
        return;
    }
#endif

    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    uint32_t coord_va = sp_va;
    m_st64(m, coord_va, m_ld64(m, 0x042e49e8u) + 0x10ull);
    c->sp = (uint64_t)sp_va;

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

static inline void t11_01539320_run_tile(Cpu *c, uint8_t *m, uint32_t grid,
                                         uint32_t g_slot, uint32_t mtx_va, uint32_t pos_va,
                                         uint32_t core_idx, float k_yoff, int32_t tx, int32_t ty) {
    uint32_t x23 = helper_0156b100(m, grid, tx, ty);

    // Wave 20 Pass 1 quick-skip: reject both id0 == -1 and id1 == -1 in 1 load!
    if (__builtin_expect(m_ld32(m, x23 + 0x20u) == 0xffffffffu, 1)) {
        return;
    }

    // Inlined 0x0156a2f0 ([x23 + 0x20] != -1) & 0x0156a300 ([x23 + 0x22] != -1)
    int32_t id0 = (int32_t)(int16_t)m_ld16(m, x23 + 0x20u);
    int32_t id1 = (int32_t)(int16_t)m_ld16(m, x23 + 0x22u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave W E#3: Direct-call hle_game_0118b4f0(c) (pure FieldCol::getBaseHeight on (wx, wz)
    // with out_attr=NULL) ONCE per tile and reuse wy when both id0 != -1 && id1 != -1!
    if (__builtin_expect(id0 != -1 || id1 != -1, 0)) {
        float wx = ((float)tx * 10.0f) + 5.0f;
        float wz = ((float)ty * 10.0f) + 5.0f;
        m_stf32(m, pos_va + 0u, wx);
        m_st32(m,  pos_va + 4u, 0u);
        m_stf32(m, pos_va + 8u, wz);
        c->x[0] = (uint64_t)pos_va;
        c->x[1] = 0ull;
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = (id0 != -1) ? 0x015394acull : 0x01539558ull;
            hle_game_0118b4f0(c);
            c->x[30] = saved_lr;
        }
        float wy = v_getf32(&c->v[0], 0) + k_yoff;
        if (id0 >= 0) {
            build_ident_trans_mtx34(m, mtx_va, wx, wy, wz);
            uint32_t mgr = m_ldp32(m, m_ldp32(m, g_slot) + 0xd0u);
            if (mgr != 0u) {
                helper_0166d190_submit(c, mgr, id0, mtx_va, core_idx, 0ull, 1u, 0x0153950cull);
            }
        }
        if (id1 >= 0) {
            build_ident_trans_mtx34(m, mtx_va, wx, wy, wz);
            uint32_t mgr = m_ldp32(m, m_ldp32(m, g_slot) + 0xd0u);
            if (mgr != 0u) {
                helper_0166d190_submit(c, mgr, id1, mtx_va, core_idx, 0ull, 1u, 0x015395b8ull);
            }
        }
    }
#else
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
#endif
}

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
    uint32_t core_idx       = (__atomic_load_n(&g_frc_active, __ATOMIC_RELAXED) != 0u)
                                  ? game_hot_hle_t14_frc_alloc_slot()
                                  : raw_core;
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

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O Arch 3 Cut O3b + Arch 4 Cut C6: 4x4 block frustum + shadow-skip culling
    // (100% lossless conservative frustum test, matching 0x015395f0; never culls visible terrain!)
    // + zero-atomic single-threaded Pass-1 loop when g_frc_active == 0!
    uint32_t g_mgr_va = m_ldp32(m, g_slot);
    uint32_t fr_va    = 0u;
    int      use_blk_cull = 0;
    const uint32_t pf   = t11_perf_flags();
    int      chk_shadows  = (pf & (ACNH_PF_SHADOW_SKIPPED |
                                   ACNH_PF_SHD_PREEVAL_SKIP |
                                   ACNH_PF_CLEAN_SHD_OFF)) ? 0 : 1;
    int      ev_shd_clamp = 0;
    float    cat_x = 0.0f, cat_z = 0.0f;
    T11HorizonPlane hp;
    hp.valid = 0;
    T11OffShdCull osc;
    osc.valid = 0;
    if (t11_va_ok(g_mgr_va, 0x150u)) {
        uint32_t p58 = m_ldp32(m, g_mgr_va + 0x58u);
        if (t11_va_ok(p58, 0x280u)) {
            fr_va        = p58 + 0x138u;
            use_blk_cull = 1;
            ev_shd_clamp = (chk_shadows &&
                            (pf & ACNH_PF_OUTDOOR_DLG_EV) != 0u &&
                            acnh_perf_get_cam_at_xz(&cat_x, &cat_z) &&
                            isfinite(cat_x) && isfinite(cat_z)) ? 1 : 0;
            t11_load_horizon_plane(m, g_mgr_va, &hp);
            if (chk_shadows) {
                t11_init_offshd_cull(m, fr_va, 17.0f, ev_shd_clamp, &osc);
            }
        }
    }

    if (__builtin_expect(g_frc_active == 0u && width > 0 &&
                         g_min_x <= g_max_x && g_min_y <= g_max_y, 1)) {
        int32_t start_idx = (int32_t)m_ld32(m, ctr_va);
        if (start_idx <= total) {
            if (start_idx == 0 && use_blk_cull) {
                int32_t bmin_x = t11_floor_div4(g_min_x);
                int32_t bmax_x = t11_floor_div4(g_max_x);
                int32_t bmin_y = t11_floor_div4(g_min_y);
                int32_t bmax_y = t11_floor_div4(g_max_y);
                int32_t nby    = (bmax_y - bmin_y) + 1;
                if (nby > 0 && nby <= 256) {
                    float row_cy[256], row_cz[256], row_sz[256];
                    t11_eval_curv_rows(m, g_mgr_va, bmin_y, nby, row_cy, row_cz, row_sz);
                    for (int32_t by_i = 0; by_i < nby; by_i++) {
                        int32_t by  = (bmin_y + by_i) * 4;
                        int32_t ty0 = (by > g_min_y) ? by : g_min_y;
                        int32_t ty1 = (by + 3 < g_max_y) ? (by + 3) : g_max_y;
                        float   wz  = ((float)by * 10.0f) + 20.0f;
                        float   cy  = row_cy[by_i];
                        float   cz  = row_cz[by_i];
                        float   sz  = row_sz[by_i];
                        const T11HorizonPlane *row_hp = (hp.valid && ((cz + 56.0f) < hp.z_gate)) ? &hp : NULL;
                        for (int32_t bx_i = bmin_x; bx_i <= bmax_x; bx_i++) {
                            int32_t bx = bx_i * 4;
                            if (!t11_block4x4_visible_row(m, g_mgr_va, fr_va, row_hp, &osc, bx, wz, cy, cz, sz,
                                                          chk_shadows, ev_shd_clamp, cat_x, cat_z)) {
                                continue;
                            }
                            int32_t tx0 = (bx > g_min_x) ? bx : g_min_x;
                            int32_t tx1 = (bx + 3 < g_max_x) ? (bx + 3) : g_max_x;
                            for (int32_t ty = ty0; ty <= ty1; ty++) {
                                for (int32_t tx = tx0; tx <= tx1; tx++) {
                                    t11_01539320_run_tile(c, m, grid, g_slot, mtx_va, pos_va,
                                                          core_idx, k_yoff, tx, ty);
                                }
                            }
                        }
                    }
                    // Preserve inclusive idx == total tile (g_min_x, g_max_y + 1)
                    if (t11_block4x4_visible(m, g_mgr_va, fr_va, &hp, &osc,
                                             g_min_x & ~3, (g_max_y + 1) & ~3,
                                             chk_shadows, ev_shd_clamp, cat_x, cat_z)) {
                        t11_01539320_run_tile(c, m, grid, g_slot, mtx_va, pos_va,
                                              core_idx, k_yoff, g_min_x, g_max_y + 1);
                    }
                    m_st32(m, ctr_va, (uint32_t)(total + 1));
                    c->sp   = saved_sp;
                    c->x[0] = 1ull;
                    return;
                }
            }
            // Plain non-atomic linear index loop (zero ldx32/stx32 LL/SCs!)
            int32_t row = (start_idx >= 0) ? (start_idx / width) : 0;
            int32_t col = (start_idx >= 0) ? (start_idx - row * width) : 0;
            for (int32_t idx = start_idx; idx <= total; idx++) {
                int32_t tx, ty;
                if (start_idx >= 0) {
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
                t11_01539320_run_tile(c, m, grid, g_slot, mtx_va, pos_va,
                                      core_idx, k_yoff, tx, ty);
            }
            m_st32(m, ctr_va, (uint32_t)(total + 1));
        }
        c->sp   = saved_sp;
        c->x[0] = 1ull;
        return;
    }

    uint32_t blk_tag[64];
    uint8_t  blk_vis[64];
    if (use_blk_cull) {
        memset(blk_tag, 0xff, sizeof(blk_tag));
    }
    int32_t last_bx = INT32_MIN, last_by = INT32_MIN;
    int     last_bvis = 1;
#endif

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

#ifndef GAME_HOT_HLE_STANDALONE
            if (use_blk_cull) {
                int32_t bx = tx & ~3;
                int32_t by = ty & ~3;
                int bvis;
                if (bx == last_bx && by == last_by) {
                    bvis = last_bvis;
                } else {
                    uint32_t tag  = (((uint32_t)bx & 0xffffu) << 16) | ((uint32_t)by & 0xffffu);
                    uint32_t slot = (((uint32_t)(bx >> 2) * 7u) ^ (uint32_t)(by >> 2)) & 63u;
                    if (blk_tag[slot] == tag) {
                        bvis = (int)blk_vis[slot];
                    } else {
                        bvis = t11_block4x4_visible(m, g_mgr_va, fr_va, &hp, &osc, bx, by,
                                                    chk_shadows, ev_shd_clamp, cat_x, cat_z);
                        blk_tag[slot] = tag;
                        blk_vis[slot] = (uint8_t)bvis;
                    }
                    last_bx   = bx;
                    last_by   = by;
                    last_bvis = bvis;
                }
                if (!bvis) {
                    continue;
                }
            }
#endif
            t11_01539320_run_tile(c, m, grid, g_slot, mtx_va, pos_va,
                                  core_idx, k_yoff, tx, ty);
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
#ifndef GAME_HOT_HLE_STANDALONE
    { 0x010b6270u, hle_game_010b6270, "game_010b6270_Overlay_isActiveGen" },
    { 0x0118b4f0u, hle_game_0118b4f0, "game_0118b4f0_FieldCol_getBaseHeight" },
#endif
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
