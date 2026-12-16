// Native C HLE implementations of Tier-36 (Wave 32):
//   - 4 nn::gfx::CommandBuffer wrappers (0x028fa270, 0x028fb070, 0x028faff0, 0x028fa490)
//     with direct NVN C bridge dispatch + 0x029a25a0/25c0 CriticalSection forwarders
//   - Unified 0-ULP tbl1[0..15] visibility/LOD/cascade culling + inner helpers
//   - Job #1 (0x02afa720): thunk + 11 hot callees
//   - Job #2 (0x02af3540): calcView / calcShadowView / calcModelView (19 fns + 5 stubs)
//   - Job #3 (0x02a29050): agl::lyr::Renderer draw-layer job + 10 callees
//   - Job #4 (0x02b4f1a0): thunk + 4 Stage-0 prep callees
//   - Job #5 (0x02c6fea0): delegate thunk + 8 Field/Actor/Audio callees
//
// All guest memory accesses use endian-safe Little-Endian helpers (Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) minimize register pressure on Espresso PPC32.
// All guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c -> ZERO lwarx/stwcx.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef ACNH_HOT_O3
#if defined(__GNUC__) && !defined(__clang__)
#define ACNH_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define ACNH_HOT_O3
#endif
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "nvn.h"
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
#ifndef ACNH_COLD
#define ACNH_COLD
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, float, atomic, and dispatch helpers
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

ACNH_ALWAYS_INLINE float t36_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE uint32_t t36_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE void t36_v_set_f32_zero_hi(Cpu *c, unsigned reg, float val) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, t36_f32_to_u32(val));
    memset(dst + 4, 0, 12);
}

ACNH_ALWAYS_INLINE float t36_v_get_f32(const Cpu *c, unsigned reg) {
    return t36_u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 `fcvtzs w, s` (NaN -> 0, saturate to [INT32_MIN, INT32_MAX]).
ACNH_ALWAYS_INLINE int32_t t36_fcvtzs_f32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

ACNH_ALWAYS_INLINE void t36_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t36_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t36_atomic_fetch_add32(Cpu *c, uint32_t a, uint32_t add) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint32_t old = m_ld32(c->mem, a);
    m_st32(c->mem, a, old + add);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, (uint64_t)a);
    } while (stx32(c, (uint64_t)a, (uint64_t)(old + add)) != 0u);
    return old;
#endif
}

// Sibling HLE direct-call weak fallbacks (0 undefined weak relocations in RPX!).
// Overridden automatically at link time by strong definitions in sibling HLE TUs.
#ifndef GAME_HOT_HLE_STANDALONE
extern void     hle_sead_cs_lock(Cpu *c);
extern void     hle_sead_cs_unlock(Cpu *c);
extern uint32_t rt_current_core(const Cpu *c);

#define T36_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T36_WEAK_FALLBACK(hle_game_02af9640, 0x02af9640ull)
T36_WEAK_FALLBACK(hle_game_02b4e5c0, 0x02b4e5c0ull)
T36_WEAK_FALLBACK(hle_game_02ab6310, 0x02ab6310ull)
T36_WEAK_FALLBACK(hle_game_02ab7990, 0x02ab7990ull)
T36_WEAK_FALLBACK(hle_game_02ab7c60, 0x02ab7c60ull)
T36_WEAK_FALLBACK(hle_game_02abd050, 0x02abd050ull)
T36_WEAK_FALLBACK(hle_game_02a282f0, 0x02a282f0ull)
T36_WEAK_FALLBACK(hle_game_02a27fe0, 0x02a27fe0ull)
T36_WEAK_FALLBACK(hle_game_02a27dd0, 0x02a27dd0ull)
T36_WEAK_FALLBACK(hle_game_02aef0e0, 0x02aef0e0ull)
T36_WEAK_FALLBACK(hle_game_02af2f70, 0x02af2f70ull)
T36_WEAK_FALLBACK(hle_game_02a272f0, 0x02a272f0ull)
T36_WEAK_FALLBACK(hle_game_02a27210, 0x02a27210ull)
T36_WEAK_FALLBACK(hle_game_02a26ce0, 0x02a26ce0ull)
T36_WEAK_FALLBACK(hle_game_029c3a70, 0x029c3a70ull)
T36_WEAK_FALLBACK(hle_game_029c33b0, 0x029c33b0ull)
T36_WEAK_FALLBACK(hle_game_029cdba0, 0x029cdba0ull)
T36_WEAK_FALLBACK(hle_game_029cdc70, 0x029cdc70ull)
T36_WEAK_FALLBACK(hle_game_029cddb0, 0x029cddb0ull)
T36_WEAK_FALLBACK(hle_game_029cdee0, 0x029cdee0ull)
T36_WEAK_FALLBACK(hle_game_029daa30, 0x029daa30ull)
// Wave H Eng 4 (t40_render_jq.c) Job #2 + Layer3D direct weak call fallbacks
T36_WEAK_FALLBACK(hle_game_029e81c0, 0x029e81c0ull)
T36_WEAK_FALLBACK(hle_game_02b24990, 0x02b24990ull)
T36_WEAK_FALLBACK(hle_game_02afa4a0, 0x02afa4a0ull)
T36_WEAK_FALLBACK(hle_game_029e7ed0, 0x029e7ed0ull)
T36_WEAK_FALLBACK(hle_game_02b21b10, 0x02b21b10ull)
T36_WEAK_FALLBACK(hle_game_02b1d4e0, 0x02b1d4e0ull)
T36_WEAK_FALLBACK(hle_game_02b190d0, 0x02b190d0ull)
T36_WEAK_FALLBACK(hle_game_02b1e980, 0x02b1e980ull)
T36_WEAK_FALLBACK(hle_game_02b1cd80, 0x02b1cd80ull)
T36_WEAK_FALLBACK(hle_game_02b53020, 0x02b53020ull)
T36_WEAK_FALLBACK(hle_game_02b21c40, 0x02b21c40ull)
T36_WEAK_FALLBACK(hle_game_02b191c0, 0x02b191c0ull)
T36_WEAK_FALLBACK(hle_game_02b19ce0, 0x02b19ce0ull)
T36_WEAK_FALLBACK(hle_game_02b1ef60, 0x02b1ef60ull)
T36_WEAK_FALLBACK(hle_game_02b1d520, 0x02b1d520ull)
T36_WEAK_FALLBACK(hle_game_02b21bd0, 0x02b21bd0ull)
T36_WEAK_FALLBACK(hle_game_02b18c90, 0x02b18c90ull)
T36_WEAK_FALLBACK(hle_game_02b1e920, 0x02b1e920ull)
T36_WEAK_FALLBACK(hle_game_02b1d590, 0x02b1d590ull)
T36_WEAK_FALLBACK(hle_game_02b191f0, 0x02b191f0ull)
T36_WEAK_FALLBACK(hle_game_02b18c40, 0x02b18c40ull)
T36_WEAK_FALLBACK(hle_game_02b49c30, 0x02b49c30ull)
T36_WEAK_FALLBACK(hle_game_02a25050, 0x02a25050ull)
T36_WEAK_FALLBACK(hle_game_02b52f80, 0x02b52f80ull)
T36_WEAK_FALLBACK(hle_game_02b08c20, 0x02b08c20ull)
// Wave I Eng 3 + Wave R2 Eng 7: weak fallbacks for PlanarRefl & Clean DepthShadow OFF (overridden by acnh_perf_hooks.c)
__attribute__((weak)) bool     acnh_perf_is_refl_cut(void) { return false; }
__attribute__((weak)) bool     acnh_perf_depth_shadow_clean_off_active(void) { return false; }
#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_acnh_perf_flags = 0u;
#endif
static inline uint32_t t36_perf_flags(void) {
#ifdef __WIIU__
    return acnh_perf_fast_flags();
#else
    uint32_t pf = acnh_perf_fast_flags();
    if (pf != 0u) return pf;
    if (acnh_perf_depth_shadow_clean_off_active()) pf |= ACNH_PF_CLEAN_SHD_OFF;
    if (acnh_perf_outdoor_dialogue_ev_active())    pf |= ACNH_PF_OUTDOOR_DLG_EV;
    if (acnh_perf_dense_island_active())           pf |= ACNH_PF_DENSE_ISLAND;
    if (acnh_perf_is_cam_cut_cooldown())           pf |= ACNH_PF_CAM_CUT_CD;
    return pf;
#endif
}

// Wave W.6 Rank #3: Lightweight zero-BSS ModelUnitNW actor/skinned classifiers mirroring t12_mdl.c:316-407.
static inline bool t36_va_ok(uint64_t va, uint32_t len) {
#ifdef ACNH_RT_HAS_GUEST_VA_OK
    return guest_va_ok(va, len) != 0;
#else
    uint64_t hi = (g_guest_arena_size > 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)GUEST_HI;
    if (hi > (uint64_t)GUEST_HI) hi = (uint64_t)GUEST_HI;
    return va >= (uint64_t)GUEST_LO && (uint64_t)len <= hi && va <= hi - (uint64_t)len;
#endif
}

static inline int t36_is_model_unit_nw(const uint8_t *m, uint32_t this_p) {
    if (!t36_va_ok((uint64_t)this_p, 8u)) return 0;
    uint32_t vtbl = m_ldp32(m, this_p);
    if (!t36_va_ok((uint64_t)vtbl, 0x220u)) return 0;
    return (m_ld64(m, vtbl + 0x218u) == 0x02adaa40ull) ? 1 : 0;
}

static inline int t36_nw_is_skinned(const uint8_t *m, uint32_t this_p) {
    if (!t36_va_ok((uint64_t)this_p, 0x120u)) return 0;
    uint32_t skel = m_ldp32(m, this_p + 0x110u);
    if (!t36_va_ok((uint64_t)skel, 0x10u)) return 0;
    uint32_t res_skel = m_ldp32(m, skel);
    if (!t36_va_ok((uint64_t)res_skel, 0x40u)) return 0;
    return (m_ld16(m, res_skel + 0x3au) != 0u) ? 1 : 0;
}

static inline int t36_ascii_has_sub(const uint8_t *m, uint32_t str_va, uint32_t len,
                                    const char *pat, uint32_t pat_len) {
    if (len < pat_len) return 0;
    uint32_t lim = len - pat_len;
    for (uint32_t i = 0u; i <= lim; i++) {
        uint32_t j = 0u;
        while (j < pat_len && m_ld8(m, str_va + i + j) == (uint8_t)pat[j]) {
            j++;
        }
        if (j == pat_len) return 1;
    }
    return 0;
}

// Shields Player*, Npc*, Insect*, Fish*, *UnitIcon*, *Tool* (matching t12_mdl.c:389-406!).
static inline int t36_nw_is_actor(const uint8_t *m, uint32_t this_p) {
    if (!t36_va_ok((uint64_t)this_p, 0xe0u)) return 0;
    uint32_t res_mdl = m_ldp32(m, this_p + 0xd8u);
    if (!t36_va_ok((uint64_t)res_mdl, 0x10u)) return 0;
    uint32_t p_name = m_ldp32(m, res_mdl + 8u);
    if (!t36_va_ok((uint64_t)p_name, 0x10u)) return 0;
    uint32_t len = (uint32_t)m_ld16(m, p_name);
    if (len < 3u || len > 64u || !t36_va_ok((uint64_t)(p_name + 2u), len)) return 0;
    uint32_t s  = p_name + 2u;
    uint8_t  c0 = m_ld8(m, s);
    if ((c0 == (uint8_t)'P' && len >= 6u &&
         m_ld8(m, s + 1u) == (uint8_t)'l' && m_ld8(m, s + 2u) == (uint8_t)'a' &&
         m_ld8(m, s + 3u) == (uint8_t)'y' && m_ld8(m, s + 4u) == (uint8_t)'e' &&
         m_ld8(m, s + 5u) == (uint8_t)'r') ||
        (c0 == (uint8_t)'N' && len >= 3u &&
         m_ld8(m, s + 1u) == (uint8_t)'p' && m_ld8(m, s + 2u) == (uint8_t)'c') ||
        (c0 == (uint8_t)'I' && len >= 6u &&
         m_ld8(m, s + 1u) == (uint8_t)'n' && m_ld8(m, s + 2u) == (uint8_t)'s' &&
         m_ld8(m, s + 3u) == (uint8_t)'e' && m_ld8(m, s + 4u) == (uint8_t)'c' &&
         m_ld8(m, s + 5u) == (uint8_t)'t') ||
        (c0 == (uint8_t)'F' && len >= 4u &&
         m_ld8(m, s + 1u) == (uint8_t)'i' && m_ld8(m, s + 2u) == (uint8_t)'s' &&
         m_ld8(m, s + 3u) == (uint8_t)'h') ||
        t36_ascii_has_sub(m, s, len, "UnitIcon", 8u) ||
        t36_ascii_has_sub(m, s, len, "Tool", 4u)) {
        return 1;
    }
    return 0;
}

// Wave R2 Eng 7: Lockstep predicate matching hle_game_02aa1200 (t53_wave_q4.c) and
// hle_game_02af9a90 (t40_render_jq.c): true ONLY when Clean DepthShadow OFF is active
// for main view 0 AND its directional DepthShadow entry is single-cascade non-cube
// ([ds+0x3c8] != 1 && w9 == 1). Never touches shadows when clean-off is false!
ACNH_ALWAYS_INLINE bool t36_depth_shadow_view_clean_off(const uint8_t *m, uint32_t shad, uint32_t vid) {
    if (vid != 0u || (t36_perf_flags() & ACNH_PF_CLEAN_SHD_OFF) == 0u) return false;
    uint32_t cap478 = m_ld32(m, shad + 0x478u);
    uint32_t arr480 = m_ldp32(m, shad + 0x480u);
    if (arr480 == 0u) return false;
    uint32_t ds = (cap478 > vid) ? (arr480 + vid * 0x1010u) : arr480;
    if (m_ld32(m, ds + 0x3c8u) == 1u) return false;
    int32_t c_num = (int32_t)m_ld32(m, ds + 0x238u);
    int32_t c_cap = (int32_t)m_ld32(m, ds + 0x370u);
    int32_t w9    = (c_num > 1) ? c_num : 1;
    if (w9 >= c_cap) w9 = c_cap;
    return (w9 == 1);
}
// Wave Q13: weak fallbacks for FieldScanner::step 15 Hz dense-Island gate (0 undef weak relocs!)
__attribute__((weak)) bool     acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) { return 0u; }
__attribute__((weak)) bool     acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
// Wave Q8 Eng 3 (Cut B3): weak fallbacks for instanced small-prop / small-shadow / offscreen-shadow
// culling (strong defs in acnh_perf_hooks.c; 0 undefined weak relocs in RPX).
__attribute__((weak)) bool acnh_perf_should_cull_small_prop(const uint8_t *mem, uint32_t frustum_va,
                                                            float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_small_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                              float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_offscreen_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                  float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
// Wave W (W-A): weak fallbacks for outdoor dialogue far static shadow cull (0 undef weak relocs!)
__attribute__((weak)) bool acnh_perf_outdoor_dialogue_ev_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_far_horizon_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                                    float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}

// Wave I Eng 3: additional sibling HLE weak fallbacks (zero rt_dispatch hops)
T36_WEAK_FALLBACK(hle_game_010322f0, 0x010322f0ull)
T36_WEAK_FALLBACK(hle_game_01058f00, 0x01058f00ull)
T36_WEAK_FALLBACK(hle_game_0154f3b0, 0x0154f3b0ull)
T36_WEAK_FALLBACK(hle_game_01565070, 0x01565070ull)
T36_WEAK_FALLBACK(hle_game_01fe8230, 0x01fe8230ull)
T36_WEAK_FALLBACK(hle_game_01fe8ab0, 0x01fe8ab0ull)
T36_WEAK_FALLBACK(hle_game_02967c60, 0x02967c60ull)
T36_WEAK_FALLBACK(hle_game_029a6c70, 0x029a6c70ull)
T36_WEAK_FALLBACK(hle_game_02a25090, 0x02a25090ull)
T36_WEAK_FALLBACK(hle_game_02a25480, 0x02a25480ull)
T36_WEAK_FALLBACK(hle_game_02a26100, 0x02a26100ull)
T36_WEAK_FALLBACK(hle_game_02a27b50, 0x02a27b50ull)
T36_WEAK_FALLBACK(hle_game_02a2b790, 0x02a2b790ull)
T36_WEAK_FALLBACK(hle_game_02ab8640, 0x02ab8640ull)
// Wave J Eng 3: direct weak calls into t40_render_jq.c
T36_WEAK_FALLBACK(hle_game_02ade860, 0x02ade860ull)
T36_WEAK_FALLBACK(hle_game_02ad1a50, 0x02ad1a50ull)
// Wave K Eng 4: direct weak calls into t45_render_eui_k.c
T36_WEAK_FALLBACK(hle_game_02aeefe0, 0x02aeefe0ull)
T36_WEAK_FALLBACK(hle_game_02a29a70, 0x02a29a70ull)
T36_WEAK_FALLBACK(hle_game_029b6380, 0x029b6380ull)
T36_WEAK_FALLBACK(hle_game_029b6290, 0x029b6290ull)
T36_WEAK_FALLBACK(hle_game_02bb2040, 0x02bb2040ull)
T36_WEAK_FALLBACK(hle_game_02c9ed60, 0x02c9ed60ull)
T36_WEAK_FALLBACK(hle_game_02bb0900, 0x02bb0900ull)
T36_WEAK_FALLBACK(hle_game_02b8f090, 0x02b8f090ull)
#undef T36_WEAK_FALLBACK
#endif

// Fast-path agl::UniformBlock vfn+0x20 (almost always 0x029c4910: ldr w0, [x0, #0x7c]).
ACNH_ALWAYS_INLINE uint32_t t36_call_ubo_vfn20(Cpu *c, uint32_t ubo, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, ubo) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x029c4910ull, 1)) {
        uint32_t v = m_ld32(m, ubo + 0x7cu);
        c->x[0] = (uint64_t)v;
        return v;
    }
#endif
    c->x[0] = (uint64_t)ubo;
    t36_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// Inline sead core-number lookup (GOT 0x042d2198 -> ThreadType* at tpidrro+0x1f8 -> tls[slot]).
// Eliminates PLT/dispatch hops to nn::os::GetTlsValue (0x0320e5c0) and GetCurrentCoreNumber (0x0320e5e0).
ACNH_ALWAYS_INLINE int32_t t36_get_sead_core_id(Cpu *c, uint64_t tls_lr, uint64_t core_lr) {
    const uint8_t *m = c->mem;
    uint32_t slot = m_ld32(m, m_ldp32(m, 0x042d2198u));
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)slot;
    t36_call(c, 0x0320e5c0ull, tls_lr);
    if (c->x[0] != 0ull) {
        return (int32_t)((uint32_t)c->x[0] - 1u);
    }
    t36_call(c, 0x0320e5e0ull, core_lr);
    return (int32_t)(uint32_t)c->x[0];
#else
    (void)tls_lr;
    (void)core_lr;
    uint32_t tp      = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val = m_ld64(m, tp + 0x80u + (slot << 3));
    if (__builtin_expect(tls_val != 0ull, 1)) {
        return (int32_t)((uint32_t)tls_val - 1u);
    }
    return (int32_t)rt_current_core(c);
#endif
}

ACNH_ALWAYS_INLINE uint64_t t36_get_system_tick(Cpu *c, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t36_call(c, 0x0320e420ull, ret_lr);
    return c->x[0];
#else
    (void)c;
    (void)ret_lr;
    return rt_ticks();
#endif
}

ACNH_ALWAYS_INLINE void t36_cs_lock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_lock(c);
#else
    t36_call(c, 0x029a25a0ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t36_cs_unlock(Cpu *c, uint32_t cs_va, uint64_t ret_lr) {
    c->x[0] = (uint64_t)cs_va;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    hle_sead_cs_unlock(c);
#else
    t36_call(c, 0x029a25c0ull, ret_lr);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t36_call_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t36_tail_weak(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
    (void)pc;
    fn(c);
}
#else
#define t36_call_weak(c, fn, pc, ret_lr) t36_call((c), (pc), (ret_lr))
#define t36_tail_weak(c, fn, pc)         t36_tailcall((c), (pc))
#endif

ACNH_ALWAYS_INLINE void t36_call_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
#else
    (void)fn;
    t36_call(c, pc, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE void t36_tail_self(Cpu *c, void (*fn)(Cpu *), uint64_t pc) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)pc;
    fn(c);
#else
    (void)fn;
    t36_tailcall(c, pc);
#endif
}

// ============================================================================
// Non-static CriticalSection forwarders (PCs already owned by loader.c)
// ============================================================================

ACNH_HOT void hle_game_029a25a0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_lock(c);
#else
    t36_tailcall(c, 0x029a25a0ull);
#endif
}

ACNH_HOT void hle_game_029a25c0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    hle_sead_cs_unlock(c);
#else
    t36_tailcall(c, 0x029a25c0ull);
#endif
}

// ============================================================================
// Direct NVN C bridge dispatch for the 4 nn::gfx::CommandBuffer wrappers
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE

#define T36_NVN_PROCS(X) \
    X(nvnCommandBufferDrawElementsBaseVertex) \
    X(nvnCommandBufferBindUniformBuffer) \
    X(nvnDeviceGetTextureHandle) \
    X(nvnCommandBufferBindTexture) \
    X(nvnCommandBufferBindBlendState) \
    X(nvnCommandBufferBindChannelMaskState) \
    X(nvnCommandBufferBindColorState) \
    X(nvnCommandBufferSetBlendColor) \
    X(nvnCommandBufferInitialize) \
    X(nvnCommandBufferSetMemoryCallback) \
    X(nvnCommandBufferSetMemoryCallbackData) \
    X(nvnCommandBufferAddControlMemory) \
    X(nvnCommandBufferAddCommandMemory) \
    X(nvnCommandBufferBeginRecording)

#define T36_DECL_NVN(name) \
    static HostFn   s_fn_##name     = NULL; \
    static uint32_t s_va_##name     = 0u; \
    static uint32_t s_slot_##name   = 0u; \
    static uint32_t s_direct_##name = 0u;
T36_NVN_PROCS(T36_DECL_NVN)
#undef T36_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t36_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t36_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t36_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t36_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = m_ldp32(m, got_va);
        t36_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE int t36_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t *direct_latch,
                                         uint32_t expected_va, HostFn direct_fn) {
    if (__builtin_expect(t36_ld32_relaxed(direct_latch) != 0u, 1)) {
        return 1;
    }
    uint32_t slot = t36_nvn_resolve_slot(m, got_va, slot_cache);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         m_ld32(m, slot) == expected_va &&
                         m_ld32(m, slot + 4u) == 0u, 1)) {
        t36_st32_relaxed(direct_latch, 1u);
        return 1;
    }
    return 0;
}

ACNH_ALWAYS_INLINE void t36_call_nvn_direct(Cpu *c, uint32_t got_va, uint32_t *slot_cache,
                                            uint32_t *direct_latch, uint32_t expected_va,
                                            HostFn direct_fn, uint64_t ret_lr) {
    if (__builtin_expect(t36_ld32_relaxed(direct_latch) != 0u, 1)) {
        direct_fn(c);
        return;
    }
    const uint8_t *m = c->mem;
    uint32_t slot = t36_nvn_resolve_slot(m, got_va, slot_cache);
    uint32_t lo   = m_ld32(m, slot);
    uint32_t hi   = m_ld32(m, slot + 4u);
    if (__builtin_expect(direct_fn != NULL && expected_va != 0u &&
                         lo == expected_va && hi == 0u, 1)) {
        t36_st32_relaxed(direct_latch, 1u);
        direct_fn(c);
        return;
    }
    t36_call(c, ((uint64_t)hi << 32) | (uint64_t)lo, ret_lr);
}

#define T36_NVN_IS_DIRECT(m, got_va, proc_name) \
    t36_nvn_is_direct((m), (got_va), &s_slot_##proc_name, &s_direct_##proc_name, \
                      s_va_##proc_name, s_fn_##proc_name)

#define T36_CALL_NVN(c, got_va, proc_name, ret_lr) \
    t36_call_nvn_direct((c), (got_va), &s_slot_##proc_name, &s_direct_##proc_name, \
                        s_va_##proc_name, s_fn_##proc_name, (ret_lr))

#define T36_TAIL_NVN(c, got_va, proc_name) \
    t36_call_nvn_direct((c), (got_va), &s_slot_##proc_name, &s_direct_##proc_name, \
                        s_va_##proc_name, s_fn_##proc_name, (c)->x[30])

#ifdef __WIIU__
extern void nvn_cmdbuf_begin_dl_fast(Cpu *c, uint64_t cb_guest,
                                     uint64_t callback_va, uint64_t callback_data,
                                     uint64_t pool_guest, uint64_t pool_off, uint32_t cmd_size);
static uint32_t s_t36_begin_dl_fast_ok = 0u;
static uint32_t s_t36_dlmgr_got_slot   = 0u;

ACNH_ALWAYS_INLINE uint32_t t36_check_got_va(const uint8_t *m, uint32_t got_va,
                                             uint32_t *slot_cache, uint32_t expected_va) {
    if (expected_va == 0u) return 0u;
    uint32_t slot = t36_nvn_resolve_slot(m, got_va, slot_cache);
    return (m_ld32(m, slot) == expected_va && m_ld32(m, slot + 4u) == 0u) ? 1u : 0u;
}
#endif

#else

#define T36_CALL_NVN(c, got_va, proc_name, ret_lr) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t36_call((c), m_ld64((c)->mem, _sl), (ret_lr)); \
    } while (0)

#define T36_TAIL_NVN(c, got_va, proc_name) \
    do { \
        uint32_t _sl = m_ldp32((c)->mem, (got_va)); \
        t36_tailcall((c), m_ld64((c)->mem, _sl)); \
    } while (0)

#endif

// ============================================================================
// SECTION 1: 4 nn::gfx::CommandBuffer wrappers (0x028fa270/fb070/faff0/fa490)
// ============================================================================

// 1. 0x028fa270: nn::gfx::CommandBuffer::DrawIndexed (32 insns)
ACNH_HOT void hle_game_028fa270(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t prim_i  = (uint32_t)c->x[1];
    uint32_t idx_i   = (uint32_t)c->x[2];
    uint32_t addr_p  = (uint32_t)c->x[3];
    uint32_t count   = (uint32_t)c->x[4];
    uint32_t base_v  = (uint32_t)c->x[5];

    uint64_t cmdbuf   = m_ld64(m, this_p + 0xb8u);
    uint32_t nvn_prim = m_ld32(m, 0x03a37830u + (prim_i << 2));
    uint32_t nvn_idx  = m_ld32(m, 0x03a37884u + (idx_i  << 2));
    uint64_t idx_addr = m_ld64(m, addr_p); // 0x028fee70 is pure `ret`

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)nvn_prim;
    c->x[2] = (uint64_t)nvn_idx;
    c->x[3] = (uint64_t)count;
    c->x[4] = idx_addr;
    c->x[5] = (uint64_t)base_v;
    T36_TAIL_NVN(c, 0x04317b48u, nvnCommandBufferDrawElementsBaseVertex);
}

// 2. 0x028fb070: nn::gfx::CommandBuffer::SetConstantBuffer (27 insns)
ACNH_HOT void hle_game_028fb070(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t slot    = (uint32_t)c->x[1];
    uint32_t stage_i = (uint32_t)c->x[2];
    uint32_t addr_p  = (uint32_t)c->x[3];
    uint64_t size    = c->x[4];

    uint64_t cmdbuf    = m_ld64(m, this_p + 0xb8u);
    uint32_t nvn_stage = m_ld32(m, 0x03a3786cu + (stage_i << 2));
    uint64_t gpu_addr  = m_ld64(m, addr_p); // 0x028fee70 is pure `ret`

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)nvn_stage;
    c->x[2] = (uint64_t)slot;
    c->x[3] = gpu_addr;
    c->x[4] = size;
    T36_TAIL_NVN(c, 0x04317c90u, nvnCommandBufferBindUniformBuffer);
}

// 3. 0x028faff0: nn::gfx::CommandBuffer::SetTextureAndSampler (30 insns)
ACNH_HOT void hle_game_028faff0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t slot    = (uint32_t)c->x[1];
    uint32_t stage_i = (uint32_t)c->x[2];
    uint32_t tex_id  = m_ld32(m, (uint32_t)c->x[3]);
    uint32_t samp_id = m_ld32(m, (uint32_t)c->x[4]);

    uint64_t handle;
#ifndef GAME_HOT_HLE_STANDALONE
    if (T36_NVN_IS_DIRECT(m, 0x04317c80u, nvnDeviceGetTextureHandle)) {
        // Inlined runtime/nvn/objects.c hle_nvnDeviceGetTextureHandle:
        //   (tex_id & 0xFFFFFu) | ((samp_id & 0xFFFu) << 20)
        handle = (uint64_t)(tex_id & 0xFFFFFu) | (((uint64_t)(samp_id & 0xFFFu)) << 20);
    } else
#endif
    {
        uint64_t dev_ptr = m_ld64(m, m_ldp32(m, this_p + 8u));
        c->x[0] = dev_ptr;
        c->x[1] = (uint64_t)tex_id;
        c->x[2] = (uint64_t)samp_id;
        T36_CALL_NVN(c, 0x04317c80u, nvnDeviceGetTextureHandle, 0x028fb02cull);
        handle = c->x[0];
    }

    uint64_t cmdbuf    = m_ld64(m, this_p + 0xb8u);
    uint32_t nvn_stage = m_ld32(m, 0x03a3786cu + (stage_i << 2));

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)nvn_stage;
    c->x[2] = (uint64_t)slot;
    c->x[3] = handle;
    T36_TAIL_NVN(c, 0x04317c88u, nvnCommandBufferBindTexture);
}

// 4. 0x028fa490: nn::gfx::CommandBuffer::SetBlendState (41 insns)
ACNH_HOT void hle_game_028fa490(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t this_p  = (uint32_t)c->x[0];
    uint32_t state_p = (uint32_t)c->x[1];
    uint32_t count   = (uint32_t)m_ld8(m, state_p + 0x25u);
    uint64_t cmdbuf  = m_ld64(m, this_p + 0xb8u);

    if (count != 0u) {
        uint64_t blend_p = m_ld64(m, state_p);
        for (uint32_t i = 0u; i < count; i++) {
            c->x[0] = cmdbuf;
            c->x[1] = blend_p;
            T36_CALL_NVN(c, 0x04317b78u, nvnCommandBufferBindBlendState, 0x028fa4d0ull);
            cmdbuf = m_ld64(m, this_p + 0xb8u);
            blend_p += 8ull;
        }
    }

    c->x[0] = cmdbuf;
    c->x[1] = (uint64_t)(state_p + 0x0cu);
    T36_CALL_NVN(c, 0x04317b80u, nvnCommandBufferBindChannelMaskState, 0x028fa4f4ull);

    c->x[0] = m_ld64(m, this_p + 0xb8u);
    c->x[1] = (uint64_t)(state_p + 0x08u);
    T36_CALL_NVN(c, 0x04317b88u, nvnCommandBufferBindColorState, 0x028fa50cull);

    c->x[0] = m_ld64(m, this_p + 0xb8u);
    c->x[1] = (uint64_t)(state_p + 0x10u);
    T36_TAIL_NVN(c, 0x04317b90u, nvnCommandBufferSetBlendColor);
}

// ============================================================================
// SECTION 2: tbl1[0..15] Common Inner Helpers (11 PCs)
// ============================================================================

// Helper: 0x02b1e8f0 (9 insns, pure leaf: ModelScenePostFx::isEnablePlanarReflection)
// W3: when Planar Reflection pass is cut by perf hooks, return 0 so tbl1[0..15] skips the
// reflection frustum test for all ~1,000+ models/frame and avoids enqueuing offscreen
// reflection-only models into ModelJobQueue.
ACNH_ALWAYS_INLINE uint32_t t36_inline_02b1e8f0(const uint8_t *m, uint32_t obj) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(acnh_perf_is_refl_cut(), 0)) return 0u;
#endif
    if (m_ld64(m, obj + 0x420u) == 0ull) return 0u;
    return (m_ld8(m, m_ldp32(m, obj + 8u) + 0x550u) != 0u) ? 1u : 0u;
}

ACNH_HOT void hle_game_02b1e8f0(Cpu *c) {
    c->x[0] = (uint64_t)t36_inline_02b1e8f0(c->mem, (uint32_t)c->x[0]);
}

// Helper: 0x02b33af0 (80 insns, pure 0-call frustum-vs-sphere leaf)
ACNH_ALWAYS_INLINE uint32_t t36_inline_02b33af0(const uint8_t *m, uint32_t frustum,
                                                uint32_t pos_va, float radius, float z_view) {
    float far_p = m_ldf32(m, frustum + 0xe0u);
    if (!((far_p - radius) <= (-z_view))) {
        return 0u;
    }

#ifdef __WIIU__
    // 0-ULP Espresso Paired-Singles SIMD (strictly UNFUSED ps_muls0/ps_muls1 + ps_add/ps_sub;
    // NEVER ps_madd -> exact IEEE-754 bit parity with -ffp-contract=off scalar fallback).
    union {
        uint32_t u[20];
        float    f[20];
    } b __attribute__((aligned(8)));
    float out[4] __attribute__((aligned(8)));

    b.u[0]  = m_ld32(m, pos_va + 0x00u);   // px
    b.u[1]  = m_ld32(m, pos_va + 0x04u);   // py
    b.u[2]  = m_ld32(m, pos_va + 0x08u);   // pz
    b.f[3]  = z_view;                      // z_view
    b.u[4]  = m_ld32(m, frustum + 0x00u);  // m00
    b.u[5]  = m_ld32(m, frustum + 0x10u);  // m10
    b.u[6]  = m_ld32(m, frustum + 0x04u);  // m01
    b.u[7]  = m_ld32(m, frustum + 0x14u);  // m11
    b.u[8]  = m_ld32(m, frustum + 0x08u);  // m02
    b.u[9]  = m_ld32(m, frustum + 0x18u);  // m12
    b.u[10] = m_ld32(m, frustum + 0x0cu);  // m03
    b.u[11] = m_ld32(m, frustum + 0x1cu);  // m13
    b.u[12] = m_ld32(m, frustum + 0x104u); // n0x
    b.u[13] = m_ld32(m, frustum + 0x110u); // n1x
    b.u[14] = m_ld32(m, frustum + 0x108u); // n0y
    b.u[15] = m_ld32(m, frustum + 0x114u); // n1y
    b.u[16] = m_ld32(m, frustum + 0x10cu); // n0z
    b.u[17] = m_ld32(m, frustum + 0x118u); // n1z
    b.u[18] = m_ld32(m, frustum + 0x134u); // c0
    b.u[19] = m_ld32(m, frustum + 0x138u); // c1

    double p0, p1, v0, v1, acc;
    __asm__ volatile(
        "psq_l    %[p0],   0(%[in]),  0, 0\n\t"
        "psq_l    %[p1],   8(%[in]),  0, 0\n\t"
        "psq_l    %[v0],  16(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  24(%[in]),  0, 0\n\t"
        "ps_muls0 %[acc], %[v0], %[p0]\n\t"
        "ps_muls1 %[v1],  %[v1], %[p0]\n\t"
        "ps_add   %[acc], %[acc], %[v1]\n\t"
        "psq_l    %[v0],  32(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  40(%[in]),  0, 0\n\t"
        "ps_muls0 %[v0],  %[v0], %[p1]\n\t"
        "ps_add   %[acc], %[acc], %[v0]\n\t"
        "ps_add   %[p0],  %[v1], %[acc]\n\t"
        "psq_st   %[p0],   0(%[out]), 0, 0\n\t"
        "psq_l    %[v0],  48(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  56(%[in]),  0, 0\n\t"
        "ps_muls0 %[acc], %[v0], %[p0]\n\t"
        "ps_muls1 %[v1],  %[v1], %[p0]\n\t"
        "ps_add   %[acc], %[acc], %[v1]\n\t"
        "psq_l    %[v0],  64(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  72(%[in]),  0, 0\n\t"
        "ps_muls1 %[v0],  %[v0], %[p1]\n\t"
        "ps_add   %[acc], %[acc], %[v0]\n\t"
        "ps_sub   %[acc], %[acc], %[v1]\n\t"
        "psq_st   %[acc],  8(%[out]), 0, 0"
        : [p0] "=&f"(p0), [p1] "=&f"(p1), [v0] "=&f"(v0), [v1] "=&f"(v1), [acc] "=&f"(acc),
          "=m"(out)
        : [in] "b"(b.u), [out] "b"(out), "m"(b)
    );
    if (!(out[2] < radius) || !(out[3] < radius)) return 0u;

    b.u[12] = m_ld32(m, frustum + 0x11cu); // n2x
    b.u[13] = m_ld32(m, frustum + 0x128u); // n3x
    b.u[14] = m_ld32(m, frustum + 0x120u); // n2y
    b.u[15] = m_ld32(m, frustum + 0x12cu); // n3y
    b.u[16] = m_ld32(m, frustum + 0x124u); // n2z
    b.u[17] = m_ld32(m, frustum + 0x130u); // n3z
    b.u[18] = m_ld32(m, frustum + 0x13cu); // c2
    b.u[19] = m_ld32(m, frustum + 0x140u); // c3

    __asm__ volatile(
        "psq_l    %[p0],   0(%[out]), 0, 0\n\t"
        "psq_l    %[p1],   8(%[in]),  0, 0\n\t"
        "psq_l    %[v0],  48(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  56(%[in]),  0, 0\n\t"
        "ps_muls0 %[acc], %[v0], %[p0]\n\t"
        "ps_muls1 %[v1],  %[v1], %[p0]\n\t"
        "ps_add   %[acc], %[acc], %[v1]\n\t"
        "psq_l    %[v0],  64(%[in]),  0, 0\n\t"
        "psq_l    %[v1],  72(%[in]),  0, 0\n\t"
        "ps_muls1 %[v0],  %[v0], %[p1]\n\t"
        "ps_add   %[acc], %[acc], %[v0]\n\t"
        "ps_sub   %[acc], %[acc], %[v1]\n\t"
        "psq_st   %[acc],  8(%[out]), 0, 0"
        : [p0] "=&f"(p0), [p1] "=&f"(p1), [v0] "=&f"(v0), [v1] "=&f"(v1), [acc] "=&f"(acc),
          "+m"(out)
        : [in] "b"(b.u), [out] "b"(out), "m"(b)
    );
    return (out[2] < radius && out[3] < radius) ? 1u : 0u;
#else
    float px = m_ldf32(m, pos_va + 0u);
    float py = m_ldf32(m, pos_va + 4u);
    float pz = m_ldf32(m, pos_va + 8u);

    float vx = m_ldf32(m, frustum + 0x0cu)
             + (((m_ldf32(m, frustum + 0x00u) * px) + (m_ldf32(m, frustum + 0x04u) * py))
                + (m_ldf32(m, frustum + 0x08u) * pz));
    float vy = m_ldf32(m, frustum + 0x1cu)
             + (((m_ldf32(m, frustum + 0x10u) * px) + (m_ldf32(m, frustum + 0x14u) * py))
                + (m_ldf32(m, frustum + 0x18u) * pz));

    float d0 = (((vx * m_ldf32(m, frustum + 0x104u)) + (vy * m_ldf32(m, frustum + 0x108u)))
                + (m_ldf32(m, frustum + 0x10cu) * z_view)) - m_ldf32(m, frustum + 0x134u);
    if (!(d0 < radius)) return 0u;

    float d1 = (((vx * m_ldf32(m, frustum + 0x110u)) + (vy * m_ldf32(m, frustum + 0x114u)))
                + (m_ldf32(m, frustum + 0x118u) * z_view)) - m_ldf32(m, frustum + 0x138u);
    if (!(d1 < radius)) return 0u;

    float d2 = (((vx * m_ldf32(m, frustum + 0x11cu)) + (vy * m_ldf32(m, frustum + 0x120u)))
                + (m_ldf32(m, frustum + 0x124u) * z_view)) - m_ldf32(m, frustum + 0x13cu);
    if (!(d2 < radius)) return 0u;

    float d3 = (((vx * m_ldf32(m, frustum + 0x128u)) + (vy * m_ldf32(m, frustum + 0x12cu)))
                + (m_ldf32(m, frustum + 0x130u) * z_view)) - m_ldf32(m, frustum + 0x140u);
    return (d3 < radius) ? 1u : 0u;
#endif
}

ACNH_HOT void hle_game_02b33af0(Cpu *c) {
    float r = t36_v_get_f32(c, 0u);
    float z = t36_v_get_f32(c, 1u);
    c->x[0] = (uint64_t)t36_inline_02b33af0(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], r, z);
}

// Helper: 0x02b3c7b0 (52 insns, pure 0-call LOD level selector)
ACNH_ALWAYS_INLINE void t36_inline_02b3c7b0(uint8_t *m, uint32_t vs_va, uint32_t max_lod,
                                            uint32_t lod_params, float view_f08, int is_main_view) {
    if ((m_ld8(m, vs_va + 0x11u) & 1u) != 0u) return;
    uint32_t p8 = m_ldp32(m, vs_va + 8u);
    uint32_t self_10 = vs_va + 0x10u;
    if (p8 != self_10) {
        uint32_t b   = (uint32_t)m_ld8(m, p8);
        int32_t  lim = (int32_t)max_lod - 1;
        uint32_t out = (lim > (int32_t)b) ? b : (uint32_t)lim;
        m_st8(m, self_10, (uint8_t)out);
        return;
    }
    if (m_ld8(m, 0x04a76b50u) != 0u) {
        int32_t w9 = (int32_t)max_lod - 2;
        if (w9 < 0) {
            m_st8(m, p8, 0u);
            return;
        }
        float s1 = m_ldf32(m, vs_va + 0x18u) + m_ldf32(m, lod_params);
        if (!(s1 < view_f08)) {
            m_st8(m, p8, 0u);
            return;
        }
        float t = (view_f08 - s1) * m_ldf32(m, lod_params + 8u);
        if (!(t <= 1.0f)) {
            m_st8(m, p8, (uint8_t)(max_lod - 1u));
            return;
        }
        int32_t lvl = t36_fcvtzs_f32((t * (float)w9) + 1.0f);
        m_st8(m, p8, (uint8_t)lvl);
        return;
    }
    m_st8(m, p8, 0u);
    float s0 = m_ldf32(m, vs_va + 0x14u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8 Cut B4: For distant main-view models (v0_nz >= 35.0f && max_lod > 1), scale projected
    // angular size lod_s0 (> 0) by 0.78f so s0 < threshold[x10] triggers earlier at higher x10
    // (selecting a COARSER LOD, never a finer one!).
    if (is_main_view && max_lod > 1u && s0 > 0.0f && isfinite(s0)) {
        float v0_nz = -m_ldf32(m, vs_va + 0x18u);
        if (isfinite(v0_nz) && v0_nz >= 35.0f) {
            s0 *= 0.78f;
        }
    }
#else
    (void)is_main_view;
#endif
    int64_t x10 = (int64_t)(int32_t)max_lod;
    uint32_t base9 = lod_params + 8u;
    for (;;) {
        int64_t x11 = x10 - 1;
        if (x11 < 0) return;
        float s1 = m_ldf32(m, base9 + (uint32_t)((uint64_t)x10 << 2));
        x10 = x11;
        if (!(s0 < s1)) continue;
        m_st8(m, p8, (uint8_t)(x11 + 1));
        return;
    }
}

ACNH_HOT void hle_game_02b3c7b0(Cpu *c) {
    float f08 = t36_v_get_f32(c, 0u);
    t36_inline_02b3c7b0(c->mem, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], f08, 0);
}

// Helper: 0x02aa17a0 (DepthShadow::calcCascadeVisibility, 152 insns)
ACNH_HOT void hle_game_02aa17a0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t ds     = (uint32_t)c->x[0];
    uint32_t sphere = (uint32_t)c->x[1];
    uint32_t core   = (uint32_t)c->x[2];
    uint32_t skip_m = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    // Init stack AABB at sp+8..sp+0x1f to [+FLT_MAX,+FLT_MAX,+FLT_MAX, -FLT_MAX,-FLT_MAX,-FLT_MAX]
    m_st32(m, sp32 + 0x08u, 0x7f7fffffu);
    m_st32(m, sp32 + 0x0cu, 0x7f7fffffu);
    m_st32(m, sp32 + 0x10u, 0x7f7fffffu);
    m_st32(m, sp32 + 0x14u, 0xff7fffffu);
    m_st32(m, sp32 + 0x18u, 0xff7fffffu);
    m_st32(m, sp32 + 0x1cu, 0xff7fffffu);

    int32_t n_casc = (int32_t)m_ld32(m, ds + 0x238u);
    uint32_t out_mask = 0u;
    if (n_casc >= 1) {
        int32_t  aabb_ready = 0;
        int64_t  ci = 0;
        do {
            uint32_t bit = 1u << (uint32_t)ci;
            if ((bit & skip_m) == 0u) {
                uint32_t casc_cnt = m_ld32(m, ds + 0x370u);
                uint32_t casc_arr = m_ldp32(m, ds + 0x378u);
                uint32_t casc     = ((uint64_t)ci < (uint64_t)casc_cnt)
                                  ? (casc_arr + (uint32_t)ci * 0x5d0u)
                                  : casc_arr;
                float r = m_ldf32(m, sphere + 0x0cu);
                if (r > 0.0f) {
                    int32_t n_planes = (int32_t)m_ld32(m, casc + 0x438u);
                    int culled = 0;
                    if (n_planes >= 1) {
                        uint32_t p_base = casc + 0x43cu;
                        int64_t  pi     = 0;
#ifdef __WIIU__
                        // 0-ULP Espresso Paired-Singles SIMD (strictly UNFUSED ps_muls0/ps_muls1
                        // + ps_add/ps_sub; NEVER ps_madd -> exact IEEE-754 parity w/ -ffp-contract=off).
                        union {
                            uint32_t u[12];
                            float    f[12];
                        } pbuf __attribute__((aligned(8)));
                        pbuf.u[0] = m_ld32(m, sphere + 0u);
                        pbuf.u[1] = m_ld32(m, sphere + 4u);
                        pbuf.u[2] = m_ld32(m, sphere + 8u);
                        pbuf.u[3] = 0u;
                        int64_t pair_lim = ((int64_t)n_planes < 0x18) ? (int64_t)n_planes : 0x18;
                        for (; pi + 1 < pair_lim; pi += 2) {
                            uint32_t p0 = p_base + (uint32_t)(pi << 4);
                            uint32_t p1 = p0 + 16u;
                            pbuf.u[4]  = m_ld32(m, p0 + 0x00u);
                            pbuf.u[5]  = m_ld32(m, p1 + 0x00u);
                            pbuf.u[6]  = m_ld32(m, p0 + 0x04u);
                            pbuf.u[7]  = m_ld32(m, p1 + 0x04u);
                            pbuf.u[8]  = m_ld32(m, p0 + 0x08u);
                            pbuf.u[9]  = m_ld32(m, p1 + 0x08u);
                            pbuf.u[10] = m_ld32(m, p0 + 0x0cu);
                            pbuf.u[11] = m_ld32(m, p1 + 0x0cu);
                            float d2[2] __attribute__((aligned(8)));
                            double s01, s2z, v0, v1, acc;
                            __asm__ volatile(
                                "psq_l    %[s01],  0(%[b]), 0, 0\n\t"
                                "psq_l    %[s2z],  8(%[b]), 0, 0\n\t"
                                "psq_l    %[v0],  16(%[b]), 0, 0\n\t"
                                "psq_l    %[v1],  24(%[b]), 0, 0\n\t"
                                "ps_muls0 %[acc], %[v0], %[s01]\n\t"
                                "ps_muls1 %[v1],  %[v1], %[s01]\n\t"
                                "ps_add   %[acc], %[acc], %[v1]\n\t"
                                "psq_l    %[v0],  32(%[b]), 0, 0\n\t"
                                "psq_l    %[v1],  40(%[b]), 0, 0\n\t"
                                "ps_muls0 %[v0],  %[v0], %[s2z]\n\t"
                                "ps_add   %[acc], %[acc], %[v0]\n\t"
                                "ps_sub   %[acc], %[acc], %[v1]\n\t"
                                "psq_st   %[acc],  0(%[d2p]), 0, 0"
                                : [s01] "=&f"(s01), [s2z] "=&f"(s2z), [v0] "=&f"(v0),
                                  [v1] "=&f"(v1), [acc] "=&f"(acc), "=m"(d2)
                                : [b] "b"(pbuf.u), [d2p] "b"(d2), "m"(pbuf)
                            );
                            if (r < d2[0] || r < d2[1]) {
                                culled = 1;
                                break;
                            }
                        }
                        if (!culled && pi < (int64_t)n_planes) {
                            float sx = pbuf.f[0];
                            float sy = pbuf.f[1];
                            float sz = pbuf.f[2];
                            for (; pi < (int64_t)n_planes; pi++) {
                                uint32_t p = (pi < 0x18) ? (p_base + (uint32_t)(pi << 4)) : p_base;
                                float d = (((sx * m_ldf32(m, p + 0u)) + (sy * m_ldf32(m, p + 4u)))
                                           + (sz * m_ldf32(m, p + 8u))) - m_ldf32(m, p + 0x0cu);
                                if (r < d) {
                                    culled = 1;
                                    break;
                                }
                            }
                        }
#else
                        float sx = m_ldf32(m, sphere + 0u);
                        float sy = m_ldf32(m, sphere + 4u);
                        float sz = m_ldf32(m, sphere + 8u);
                        for (; pi < (int64_t)n_planes; pi++) {
                            uint32_t p = (pi < 0x18) ? (p_base + (uint32_t)(pi << 4)) : p_base;
                            float d = (((sx * m_ldf32(m, p + 0u)) + (sy * m_ldf32(m, p + 4u)))
                                       + (sz * m_ldf32(m, p + 8u))) - m_ldf32(m, p + 0x0cu);
                            if (r < d) {
                                culled = 1;
                                break;
                            }
                        }
#endif
                    }
                    if (!culled) {
                        if (!aabb_ready) {
                            uint64_t fn  = m_ld64(m, casc + 0x30u);
                            int64_t  adj = (int64_t)m_ld64(m, casc + 0x38u);
                            uint32_t obj = (uint32_t)((int64_t)(uint64_t)casc + (adj >> 1));
                            if ((adj & 1) != 0) {
                                fn = m_ld64(m, m_ldp32(m, obj) + (uint32_t)fn);
                            }
                            c->x[0] = (uint64_t)obj;
                            c->x[1] = (uint64_t)(sp32 + 8u);
                            c->x[2] = (uint64_t)sphere;
                            t36_call(c, fn, 0x02aa1930ull);
                        }
                        uint32_t c_cnt2 = m_ld32(m, ds + 0x370u);
                        uint32_t c_arr2 = m_ldp32(m, ds + 0x378u);
                        uint32_t c2     = ((uint64_t)c_cnt2 > (uint64_t)ci)
                                        ? (c_arr2 + (uint32_t)ci * 0x5d0u)
                                        : c_arr2;
                        uint32_t a_base = c2 + 0x3d8u;
                        uint32_t dst    = (core < 3u)
                                        ? (a_base + (uint32_t)((int32_t)core * 0x18))
                                        : a_base;
                        float s0;
                        s0 = m_ldf32(m, sp32 + 0x08u); if (m_ldf32(m, dst + 0x00u) > s0) m_stf32(m, dst + 0x00u, s0);
                        s0 = m_ldf32(m, sp32 + 0x0cu); if (m_ldf32(m, dst + 0x04u) > s0) m_stf32(m, dst + 0x04u, s0);
                        s0 = m_ldf32(m, sp32 + 0x10u); if (m_ldf32(m, dst + 0x08u) > s0) m_stf32(m, dst + 0x08u, s0);
                        s0 = m_ldf32(m, sp32 + 0x14u); if (m_ldf32(m, dst + 0x0cu) < s0) m_stf32(m, dst + 0x0cu, s0);
                        s0 = m_ldf32(m, sp32 + 0x18u); if (m_ldf32(m, dst + 0x10u) < s0) m_stf32(m, dst + 0x10u, s0);
                        s0 = m_ldf32(m, sp32 + 0x1cu); if (m_ldf32(m, dst + 0x14u) < s0) m_stf32(m, dst + 0x14u, s0);

                        n_casc = (int32_t)m_ld32(m, ds + 0x238u);
                        out_mask |= bit;
                        aabb_ready = 1;
                    }
                }
            }
            ci++;
        } while (ci < (int64_t)n_casc);
    }

    c->x[0] = (uint64_t)out_mask;
    c->sp   = saved_sp;
}

// Helper: 0x02b25110 (45 insns: ModelSceneShadow::calcCascadeVisibility_)
ACNH_ALWAYS_INLINE uint32_t t36_call_02b25110(Cpu *c, uint32_t shad, uint32_t view_idx,
                                              uint32_t sphere, uint32_t core_id,
                                              uint32_t b1_mask, float lod_s0) {
    const uint8_t *m = c->mem;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t36_depth_shadow_view_clean_off(m, shad, view_idx), 0)) {
        return 0u;
    }
#endif
    uint32_t cap  = m_ld32(m, shad + 0x478u);
    uint32_t arr  = m_ldp32(m, shad + 0x480u);
    uint32_t skip = ~b1_mask;

    if ((skip & 1u) == 0u && m_ldf32(m, m_ldp32(m, shad + 8u) + 0x18e0u) > lod_s0) skip |= 1u;
    if ((skip & 2u) == 0u && m_ldf32(m, m_ldp32(m, shad + 8u) + 0x1900u) > lod_s0) skip |= 2u;
    if ((skip & 4u) == 0u && m_ldf32(m, m_ldp32(m, shad + 8u) + 0x1920u) > lod_s0) skip |= 4u;
    if ((skip & 8u) == 0u && m_ldf32(m, m_ldp32(m, shad + 8u) + 0x1940u) > lod_s0) skip |= 8u;

    uint32_t elem = (cap > view_idx)
                  ? (arr + (uint32_t)((int32_t)view_idx * 0x1010))
                  : arr;
    uint64_t fn   = m_ld64(m, elem + 0x1e0u);
    int64_t  adj  = (int64_t)m_ld64(m, elem + 0x1e8u);
    uint32_t obj  = (uint32_t)((int64_t)(uint64_t)elem + (adj >> 1));
    if ((adj & 1) != 0) {
        fn = m_ld64(m, m_ldp32(m, obj) + (uint32_t)fn);
    }

    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)sphere;
    c->x[2] = (uint64_t)core_id;
    c->x[3] = (uint64_t)skip;
    if (fn == 0x02aa17a0ull) {
        uint64_t saved_lr = c->x[30];
        c->x[30] = 0x02b251bcull;
        hle_game_02aa17a0(c);
        c->x[30] = saved_lr;
    } else {
        t36_call(c, fn, 0x02b251bcull);
    }
    return (uint32_t)c->x[0];
}

ACNH_HOT void hle_game_02b25110(Cpu *c) {
    float lod_s0 = t36_v_get_f32(c, 0u);
    uint32_t ret = t36_call_02b25110(c, (uint32_t)c->x[0], (uint32_t)c->x[1],
                                     (uint32_t)c->x[2], (uint32_t)c->x[3],
                                     (uint32_t)c->x[4], lod_s0);
    c->x[0] = (uint64_t)ret;
}

// Helper: 0x02b35100 (14 insns)
ACNH_HOT void hle_game_02b35100(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    m_st32(m, x0, 0u);
    uint32_t mgr_slot = m_ldp32(m, 0x0431a7b0u);
    c->x[0] = m_ld64(m, mgr_slot);
    c->x[1] = (uint64_t)w1;
    t36_call(c, 0x02ac4330ull, 0x02b35124ull);
    m_st64(m, x0 + 8u, m_ld64(m, (uint32_t)c->x[0]));
}

// Helper: 0x02b35140 (31 insns)
ACNH_HOT void hle_game_02b35140(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t p8 = m_ldp32(m, x0 + 8u);
    if (p8 == 0u) return;

    uint32_t sub = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    uint8_t  b3  = (uint8_t)c->x[3];

    int32_t  idx = (int32_t)m_ld32(m, x0);
    m_st32(m, x0, (uint32_t)(idx + 1));
    uint32_t dst = p8 + (uint32_t)(idx * 0x28);

    m_st32(m, dst + 0x18u, w2);
    m_st16(m, dst + 0x1cu, m_ld16(m, sub + 0x11cu));
    m_st8(m,  dst + 0x20u, b3);

    c->x[0] = (uint64_t)sub;
    t36_call(c, 0x02aca370ull, 0x02b35184ull);
    m_st64(m, dst + 0x00u, c->x[0]);
    m_st64(m, dst + 0x08u, m_ld64(m, sub + 0x10u));

    uint32_t b123 = (uint32_t)m_ld8(m, sub + 0x123u);
    uint32_t h120 = (uint32_t)m_ld16(m, sub + 0x120u);
    uint32_t w10  = (b123 >> 2) & 3u;
    uint32_t w9   = b123 & 3u;
    m_st16(m, dst + 0x1eu, (uint16_t)(h120 * w10 + w9));
    m_st64(m, dst + 0x10u, (uint64_t)(sub + 0x20u));
}

// Helper: 0x02b351c0 (25 insns)
ACNH_HOT void hle_game_02b351c0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if (m_ld64(m, x0 + 8u) == 0ull) return;
    uint32_t w1       = (uint32_t)c->x[1];
    uint32_t mgr_slot = m_ldp32(m, 0x0431a7b0u);

    c->x[0] = m_ld64(m, mgr_slot);
    t36_call(c, 0x02ac4330ull, 0x02b351f0ull);
    uint32_t p_cur = (uint32_t)c->x[0];
    int64_t  cnt   = (int64_t)(int32_t)m_ld32(m, x0);
    m_st64(m, p_cur, m_ld64(m, p_cur) + (uint64_t)(cnt * 0x28LL));

    c->x[0] = m_ld64(m, mgr_slot);
    c->x[1] = (uint64_t)w1;
    c->x[2] = 0x20ull;
    t36_tailcall(c, 0x02ac42a0ull);
}

// Helper: 0x02b35ab0 (2 insns)
ACNH_HOT void hle_game_02b35ab0(Cpu *c) {
    c->x[0] = (uint64_t)m_ld32(c->mem, (uint32_t)c->x[0] + 0x1cu);
}

// Helper: 0x02b35ac0 (9 insns)
ACNH_HOT void hle_game_02b35ac0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t p30 = m_ldp32(m, x0 + 0x30u);
    uint32_t cap = m_ld32(m, x0 + 0x28u);
    uint32_t dst = (cap > w1) ? (p30 + (uint32_t)((int32_t)w1 * 0x90)) : p30;
    m_st64(m, dst, m_ld64(m, x0 + 0x10u));
}

// Helper: 0x02aca390 (313 insns: SubMesh::updateBoundingSphere_ & UBO flush)
ACNH_HOT void hle_game_02aca390(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t sub     = (uint32_t)c->x[0];
    uint32_t flags   = (uint32_t)c->x[1];
    uint32_t sph_in  = (uint32_t)c->x[2];
    uint32_t parent_m = (uint32_t)c->x[3];
    uint32_t aabb_p  = (uint32_t)c->x[4];
    uint32_t scene_p = (uint32_t)c->x[5];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    uint8_t b122 = m_ld8(m, sub + 0x122u);
    int do_ubo_flush = 0;

    if ((flags & 1u) != 0u || (b122 & 2u) != 0u) {
        float sx = m_ldf32(m, sub + 0x110u);
        float sy = m_ldf32(m, sub + 0x114u);
        float sz = m_ldf32(m, sub + 0x118u);

        float s23   = (sx > sz) ? sx : sz;
        float s6m   = (sy > sz) ? sy : sz;
        float max_s = (sx > sy) ? s23 : s6m;

#ifdef __WIIU__
        // Wave W (W-D #4a): 0-ULP Espresso Paired-Singles scale + sphere transform (11 FPRs, strictly
        // unfused) + 3x4 FMA matmul (12 FPRs, fused ps_madds1/ps_madds0 matching ARM64 NEON fmul+fmla+fmla+fadd).
        // Guard against hypothetical pointer aliasing onto [sub+0xe0..0x10f] via scalar fallback.
        uint32_t dst_lo = sub + 0xe0u;
        if (__builtin_expect((uint32_t)(sph_in - dst_lo) >= 0x30u &&
                             (uint32_t)(dst_lo - sph_in) >= 0x10u &&
                             (uint32_t)(parent_m - dst_lo) >= 0x30u &&
                             (uint32_t)(dst_lo - parent_m) >= 0x30u, 1)) {
            float scl[4]  __attribute__((aligned(16))) = { sx, sy, sz, max_s };
            float src[12] __attribute__((aligned(16)));
            float sph[4]  __attribute__((aligned(16)));
            float efg[12] __attribute__((aligned(16)));
            float wout[4] __attribute__((aligned(16)));
            for (uint32_t k = 0u; k < 12u; k++) {
                src[k] = m_ldf32(m, sub + 0xb0u + (k << 2));
            }
            sph[0] = m_ldf32(m, sph_in + 0u);
            sph[1] = m_ldf32(m, sph_in + 4u);
            sph[2] = m_ldf32(m, sph_in + 8u);
            sph[3] = m_ldf32(m, sph_in + 0x0cu);
            {
                double sc01, sc2m, c01, c2r, r01, r23, f01, f23, t0, t1, w0;
                __asm__ volatile(
                    "psq_l      %[sc01],  0(%[scp]), 0, 0\n\t"
                    "psq_l      %[sc2m],  8(%[scp]), 0, 0\n\t"
                    "psq_l      %[c01],   0(%[spp]), 0, 0\n\t"
                    "psq_l      %[c2r],   8(%[spp]), 0, 0\n\t"
                    // Row 0 (e)
                    "psq_l      %[r01],   0(%[srp]), 0, 0\n\t"
                    "psq_l      %[r23],   8(%[srp]), 0, 0\n\t"
                    "ps_mul     %[r01],  %[r01], %[sc01]\n\t"
                    "ps_muls0   %[t0],   %[r23], %[sc2m]\n\t"
                    "ps_merge01 %[r23],  %[t0],  %[r23]\n\t"
                    "psq_st     %[r01],   0(%[ep]),  0, 0\n\t"
                    "psq_st     %[r23],   8(%[ep]),  0, 0\n\t"
                    // Row 1 (f)
                    "psq_l      %[f01],  16(%[srp]), 0, 0\n\t"
                    "psq_l      %[f23],  24(%[srp]), 0, 0\n\t"
                    "ps_mul     %[f01],  %[f01], %[sc01]\n\t"
                    "ps_muls0   %[t0],   %[f23], %[sc2m]\n\t"
                    "ps_merge01 %[f23],  %[t0],  %[f23]\n\t"
                    "psq_st     %[f01],  16(%[ep]),  0, 0\n\t"
                    "psq_st     %[f23],  24(%[ep]),  0, 0\n\t"
                    // (wx, wy) = ((((e0*c0)+(e1*c1))+(e2*c2))+e3, (((f0*c0)+(f1*c1))+(f2*c2))+f3) (UNFUSED!)
                    "ps_merge00 %[t0],   %[r01], %[f01]\n\t"
                    "ps_muls0   %[w0],   %[t0],  %[c01]\n\t"
                    "ps_merge11 %[t0],   %[r01], %[f01]\n\t"
                    "ps_muls1   %[t1],   %[t0],  %[c01]\n\t"
                    "ps_add     %[w0],   %[w0],  %[t1]\n\t"
                    "ps_merge00 %[t0],   %[r23], %[f23]\n\t"
                    "ps_muls0   %[t1],   %[t0],  %[c2r]\n\t"
                    "ps_add     %[w0],   %[w0],  %[t1]\n\t"
                    "ps_merge11 %[t0],   %[r23], %[f23]\n\t"
                    "ps_add     %[w0],   %[w0],  %[t0]\n\t"
                    "psq_st     %[w0],    0(%[wp]),  0, 0\n\t"
                    // Row 2 (g) + (wz, wr)
                    "psq_l      %[r01],  32(%[srp]), 0, 0\n\t"
                    "psq_l      %[r23],  40(%[srp]), 0, 0\n\t"
                    "ps_mul     %[r01],  %[r01], %[sc01]\n\t"
                    "ps_muls0   %[t0],   %[r23], %[sc2m]\n\t"
                    "ps_merge01 %[r23],  %[t0],  %[r23]\n\t"
                    "psq_st     %[r01],  32(%[ep]),  0, 0\n\t"
                    "psq_st     %[r23],  40(%[ep]),  0, 0\n\t"
                    "ps_mul     %[t0],   %[r01], %[c01]\n\t"
                    "ps_sum0    %[w0],   %[t0],  %[t0],  %[t0]\n\t"
                    "ps_muls0   %[t1],   %[r23], %[c2r]\n\t"
                    "ps_add     %[w0],   %[w0],  %[t1]\n\t"
                    "ps_sum0    %[w0],   %[w0],  %[w0],  %[r23]\n\t"
                    "ps_mul     %[t1],   %[c2r], %[sc2m]\n\t"
                    "ps_merge01 %[w0],   %[w0],  %[t1]\n\t"
                    "psq_st     %[w0],    8(%[wp]),  0, 0"
                    : [sc01] "=&f"(sc01), [sc2m] "=&f"(sc2m), [c01] "=&f"(c01), [c2r] "=&f"(c2r),
                      [r01]  "=&f"(r01),  [r23]  "=&f"(r23),  [f01] "=&f"(f01), [f23] "=&f"(f23),
                      [t0]   "=&f"(t0),   [t1]   "=&f"(t1),   [w0]  "=&f"(w0),
                      "=m"(efg), "=m"(wout)
                    : [scp] "b"(scl), [spp] "b"(sph), [srp] "b"(src), [ep] "b"(efg), [wp] "b"(wout),
                      "m"(scl), "m"(sph), "m"(src)
                );
            }
            m_stf32(m, sub + 0x98u, wout[0]);
            m_stf32(m, sub + 0x9cu, wout[1]);
            m_stf32(m, sub + 0xa0u, wout[2]);
            m_stf32(m, sub + 0xa4u, wout[3]);

            float pm[12]  __attribute__((aligned(16)));
            float dst[12] __attribute__((aligned(16)));
            for (uint32_t k = 0u; k < 12u; k++) {
                pm[k] = m_ldf32(m, parent_m + (k << 2));
            }
            {
                static const float k_zero4[4] __attribute__((aligned(16))) = { 0.0f, 0.0f, 0.0f, 0.0f };
                double p00, p01, p10, p11, p20, p21, z, s01, s23, t0, t1, w;
                __asm__ volatile(
                    "psq_l      %[p00],  0(%[pmp]), 0, 0\n\t"
                    "psq_l      %[p01],  8(%[pmp]), 0, 0\n\t"
                    "psq_l      %[p10], 16(%[pmp]), 0, 0\n\t"
                    "psq_l      %[p11], 24(%[pmp]), 0, 0\n\t"
                    "psq_l      %[p20], 32(%[pmp]), 0, 0\n\t"
                    "psq_l      %[p21], 40(%[pmp]), 0, 0\n\t"
                    "psq_l      %[z],    0(%[zp]),  0, 0\n\t"
                    // Row 0
                    "psq_l      %[s01],  0(%[ep]),  0, 0\n\t"
                    "psq_l      %[s23],  8(%[ep]),  0, 0\n\t"
                    "ps_muls0   %[t0],  %[p00], %[s01]\n\t"
                    "ps_muls0   %[t1],  %[p01], %[s01]\n\t"
                    "ps_madds1  %[t0],  %[p10], %[s01], %[t0]\n\t"
                    "ps_madds1  %[t1],  %[p11], %[s01], %[t1]\n\t"
                    "ps_madds0  %[t0],  %[p20], %[s23], %[t0]\n\t"
                    "ps_madds0  %[t1],  %[p21], %[s23], %[t1]\n\t"
                    "ps_merge11 %[w],   %[z],   %[s23]\n\t"
                    "ps_add     %[t0],  %[t0],  %[z]\n\t"
                    "ps_add     %[t1],  %[t1],  %[w]\n\t"
                    "psq_st     %[t0],   0(%[dp]),  0, 0\n\t"
                    "psq_st     %[t1],   8(%[dp]),  0, 0\n\t"
                    // Row 1
                    "psq_l      %[s01], 16(%[ep]),  0, 0\n\t"
                    "psq_l      %[s23], 24(%[ep]),  0, 0\n\t"
                    "ps_muls0   %[t0],  %[p00], %[s01]\n\t"
                    "ps_muls0   %[t1],  %[p01], %[s01]\n\t"
                    "ps_madds1  %[t0],  %[p10], %[s01], %[t0]\n\t"
                    "ps_madds1  %[t1],  %[p11], %[s01], %[t1]\n\t"
                    "ps_madds0  %[t0],  %[p20], %[s23], %[t0]\n\t"
                    "ps_madds0  %[t1],  %[p21], %[s23], %[t1]\n\t"
                    "ps_merge11 %[w],   %[z],   %[s23]\n\t"
                    "ps_add     %[t0],  %[t0],  %[z]\n\t"
                    "ps_add     %[t1],  %[t1],  %[w]\n\t"
                    "psq_st     %[t0],  16(%[dp]),  0, 0\n\t"
                    "psq_st     %[t1],  24(%[dp]),  0, 0\n\t"
                    // Row 2
                    "psq_l      %[s01], 32(%[ep]),  0, 0\n\t"
                    "psq_l      %[s23], 40(%[ep]),  0, 0\n\t"
                    "ps_muls0   %[t0],  %[p00], %[s01]\n\t"
                    "ps_muls0   %[t1],  %[p01], %[s01]\n\t"
                    "ps_madds1  %[t0],  %[p10], %[s01], %[t0]\n\t"
                    "ps_madds1  %[t1],  %[p11], %[s01], %[t1]\n\t"
                    "ps_madds0  %[t0],  %[p20], %[s23], %[t0]\n\t"
                    "ps_madds0  %[t1],  %[p21], %[s23], %[t1]\n\t"
                    "ps_merge11 %[w],   %[z],   %[s23]\n\t"
                    "ps_add     %[t0],  %[t0],  %[z]\n\t"
                    "ps_add     %[t1],  %[t1],  %[w]\n\t"
                    "psq_st     %[t0],  32(%[dp]),  0, 0\n\t"
                    "psq_st     %[t1],  40(%[dp]),  0, 0"
                    : [p00] "=&f"(p00), [p01] "=&f"(p01), [p10] "=&f"(p10), [p11] "=&f"(p11),
                      [p20] "=&f"(p20), [p21] "=&f"(p21), [z]   "=&f"(z),   [s01] "=&f"(s01),
                      [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),  [w]   "=&f"(w),
                      "=m"(dst)
                    : [pmp] "b"(pm), [zp] "b"(k_zero4), [ep] "b"(efg), [dp] "b"(dst),
                      "m"(pm), "m"(k_zero4), "m"(efg)
                );
            }
            for (uint32_t k = 0u; k < 12u; k++) {
                m_stf32(m, sub + 0xe0u + (k << 2), dst[k]);
            }
        } else
#endif
        {
            float e0 = m_ldf32(m, sub + 0xb0u) * sx;
            float e1 = m_ldf32(m, sub + 0xb4u) * sy;
            float e2 = m_ldf32(m, sub + 0xb8u) * sz;
            uint32_t e3_u = m_ld32(m, sub + 0xbcu);

            float f0 = sx * m_ldf32(m, sub + 0xc0u);
            float f1 = sy * m_ldf32(m, sub + 0xc4u);
            float f2 = sz * m_ldf32(m, sub + 0xc8u);
            uint32_t f3_u = m_ld32(m, sub + 0xccu);

            float g0 = sx * m_ldf32(m, sub + 0xd0u);
            float g1 = sy * m_ldf32(m, sub + 0xd4u);
            float g2 = sz * m_ldf32(m, sub + 0xd8u);
            uint32_t g3_u = m_ld32(m, sub + 0xdcu);

            m_stf32(m, sub + 0xe0u, e0); m_stf32(m, sub + 0xe4u, e1);
            m_stf32(m, sub + 0xe8u, e2); m_st32(m,  sub + 0xecu, e3_u);
            m_stf32(m, sub + 0xf0u, f0); m_stf32(m, sub + 0xf4u, f1);
            m_stf32(m, sub + 0xf8u, f2); m_st32(m,  sub + 0xfcu, f3_u);
            m_stf32(m, sub + 0x100u, g0); m_stf32(m, sub + 0x104u, g1);
            m_stf32(m, sub + 0x108u, g2); m_st32(m,  sub + 0x10cu, g3_u);

            float c0 = m_ldf32(m, sph_in + 0u);
            float c1 = m_ldf32(m, sph_in + 4u);
            float c2 = m_ldf32(m, sph_in + 8u);
            float r0 = m_ldf32(m, sph_in + 0x0cu);

            float wx = (((e0 * c0) + (e1 * c1)) + (e2 * c2)) + t36_u32_to_f32(e3_u);
            float wy = (((f0 * c0) + (f1 * c1)) + (f2 * c2)) + t36_u32_to_f32(f3_u);
            float wz = (((g0 * c0) + (g1 * c1)) + (g2 * c2)) + t36_u32_to_f32(g3_u);
            float wr = r0 * max_s;

            m_stf32(m, sub + 0x98u, wx);
            m_stf32(m, sub + 0x9cu, wy);
            m_stf32(m, sub + 0xa0u, wz);
            m_stf32(m, sub + 0xa4u, wr);

            // 3x4 FMA matrix multiply matching ARM64 NEON fmul + fmla + fmla + fadd
            float p0[4], p1[4], p2[4];
            for (int k = 0; k < 4; k++) {
                p0[k] = m_ldf32(m, parent_m + (uint32_t)(k << 2));
                p1[k] = m_ldf32(m, parent_m + 0x10u + (uint32_t)(k << 2));
                p2[k] = m_ldf32(m, parent_m + 0x20u + (uint32_t)(k << 2));
            }
            float e3 = t36_u32_to_f32(e3_u);
            float f3 = t36_u32_to_f32(f3_u);
            float g3 = t36_u32_to_f32(g3_u);
            for (int k = 0; k < 4; k++) {
                float r0k = fmaf(p2[k], e2, fmaf(p1[k], e1, p0[k] * e0)) + (k == 3 ? e3 : 0.0f);
                float r1k = fmaf(p2[k], f2, fmaf(p1[k], f1, p0[k] * f0)) + (k == 3 ? f3 : 0.0f);
                float r2k = fmaf(p2[k], g2, fmaf(p1[k], g1, p0[k] * g0)) + (k == 3 ? g3 : 0.0f);
                m_stf32(m, sub + 0xe0u  + (uint32_t)(k << 2), r0k);
                m_stf32(m, sub + 0xf0u  + (uint32_t)(k << 2), r1k);
                m_stf32(m, sub + 0x100u + (uint32_t)(k << 2), r2k);
            }
        }

        b122 = (uint8_t)((b122 & 0xfdu) | 0x10u);
        m_st8(m, sub + 0x122u, b122);
        do_ubo_flush = 1;
    } else if ((b122 & 0x10u) != 0u) {
        do_ubo_flush = 1;
    }

    if (do_ubo_flush) {
        uint32_t b123 = (uint32_t)m_ld8(m, sub + 0x123u);
        uint32_t h120 = (uint32_t)m_ld16(m, sub + 0x120u);
        uint32_t cur_slot = b123 & 3u;
        uint32_t ring_n   = (b123 >> 2) & 3u;
        uint64_t base_idx = (uint64_t)ring_n * (uint64_t)h120;
        uint32_t w24 = (uint32_t)base_idx + cur_slot;
        uint32_t next_slot = (ring_n != 0u) ? ((cur_slot + 1u) % ring_n) : (cur_slot + 1u);
        m_st8(m, sub + 0x123u, (uint8_t)((b123 & 0xfcu) | next_slot));
        uint64_t x23 = base_idx + (uint64_t)next_slot;

        uint32_t ubo = m_ldp32(m, sub + 0x10u);
        uint32_t ubo_p10 = m_ldp32(m, ubo + 0x10u);
        uint32_t ubo_sz  = m_ld32(m, ubo + 0x30u);
        uint32_t a1 = ubo_sz + t36_call_ubo_vfn20(c, ubo, 0x02aca644ull) - 1u;
        uint32_t stride = a1 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, ubo, 0x02aca65cull));

        c->x[0] = (uint64_t)ubo;
        c->x[1] = (uint64_t)ubo_p10 + (uint64_t)stride * x23;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)(sub + 0xe0u);
        c->x[4] = 0ull;
        c->x[5] = 3ull;
        t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02aca680ull);

        uint32_t new_slot = (uint32_t)m_ld8(m, sub + 0x123u) & 3u;
        c->x[0] = (uint64_t)(sub + 0x128u);
        c->x[1] = m_ld64(m, sub + 0x10u);
        c->x[2] = (uint64_t)(uint32_t)x23;
        c->x[3] = (uint64_t)w24;
        c->x[4] = (uint64_t)new_slot;
        t36_call(c, 0x02b29fc0ull, 0x02aca69cull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t ubo2 = m_ldp32(m, sub + 0x10u);
            uint32_t idx2 = w24 + (uint32_t)m_ld16(m, ubo2 + 0x3au) * (uint32_t)m_ld8(m, ubo2 + 0x39u);
            uint32_t sz2  = m_ld32(m, ubo2 + 0x30u);
            uint32_t t1 = sz2 + t36_call_ubo_vfn20(c, ubo2, 0x02aca6c4ull) - 1u;
            uint32_t st2 = t1 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, ubo2, 0x02aca6dcull));
            uint32_t w9_o  = m_ld32(m, ubo2 + 0x18u) + st2 * idx2;
            uint32_t w10_o = m_ld32(m, ubo2 + 0x1cu);
            m_st32(m, sp32 + 0x08u, w9_o);
            m_st32(m, sp32 + 0x0cu, w10_o);
            m_st64(m, sp32 + 0x10u, m_ld64(m, ubo2 + 0x20u));
            m_st64(m, sp32 + 0x18u, m_ld64(m, ubo2 + 0x28u));
            c->x[0] = (uint64_t)(sp32 + 8u);
            c->x[1] = (uint64_t)m_ld32(m, ubo2 + 0x30u);
            t36_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x02aca704ull);
        }

        uint32_t ubo3 = m_ldp32(m, sub + 0x10u);
        uint32_t idx3 = (uint32_t)x23 + (uint32_t)m_ld16(m, ubo3 + 0x3au) * (uint32_t)m_ld8(m, ubo3 + 0x39u);
        uint32_t sz3  = m_ld32(m, ubo3 + 0x30u);
        uint32_t t2 = sz3 + t36_call_ubo_vfn20(c, ubo3, 0x02aca728ull) - 1u;
        uint32_t st3 = t2 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, ubo3, 0x02aca740ull));
        uint32_t w9_3  = m_ld32(m, ubo3 + 0x18u) + st3 * idx3;
        uint32_t w10_3 = m_ld32(m, ubo3 + 0x1cu);
        m_st32(m, sp32 + 0x08u, w9_3);
        m_st32(m, sp32 + 0x0cu, w10_3);
        m_st64(m, sp32 + 0x10u, m_ld64(m, ubo3 + 0x20u));
        m_st64(m, sp32 + 0x18u, m_ld64(m, ubo3 + 0x28u));
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[1] = (uint64_t)m_ld32(m, ubo3 + 0x30u);
        t36_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x02aca768ull);

        b122 = (uint8_t)(m_ld8(m, sub + 0x122u) & 0xefu);
        m_st8(m, sub + 0x122u, b122);
    }

    uint32_t pa8 = m_ldp32(m, sub + 0xa8u);
    m_st16(m, sub + 0x2au, 0u);
    if (pa8 != 0u && (b122 & 1u) != 0u && m_ld16(m, sub + 0x11eu) != 0u) {
        uint32_t b123 = (uint32_t)m_ld8(m, sub + 0x123u);
        uint32_t h120 = (uint32_t)m_ld16(m, sub + 0x120u);
        uint64_t x27  = (uint64_t)((b123 >> 2) & 3u) * (uint64_t)h120 + (uint64_t)(b123 & 3u);

        uint32_t ubo  = m_ldp32(m, sub + 0x10u);
        uint32_t p10  = m_ldp32(m, ubo + 0x10u);
        uint32_t sz   = m_ld32(m, ubo + 0x30u);
        uint32_t t1 = sz + t36_call_ubo_vfn20(c, ubo, 0x02aca42cull) - 1u;
        uint32_t st = t1 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, ubo, 0x02aca444ull));

        c->x[0] = (uint64_t)pa8;
        c->x[1] = (uint64_t)scene_p;
        c->x[2] = (uint64_t)(sub + 0x98u);
        c->x[3] = (uint64_t)((flags >> 1) & 1u);
        c->x[4] = (uint64_t)((flags >> 2) & 1u);
        c->x[5] = 0ull;
        c->x[6] = (uint64_t)p10 + x27 * (uint64_t)st;
        t36_call(c, 0x02aca9a0ull, 0x02aca46cull);
    }

    // Expand parent AABB at [aabb_p + 0..0x14]
    float sx = m_ldf32(m, sub + 0x98u);
    float sy = m_ldf32(m, sub + 0x9cu);
    float sz = m_ldf32(m, sub + 0xa0u);
    float sr = m_ldf32(m, sub + 0xa4u);
    float minx = sx - sr, miny = sy - sr, minz = sz - sr;
    float maxx = sx + sr, maxy = sr + sy, maxz = sr + sz;

    if (m_ldf32(m, aabb_p + 0x00u) > minx) m_stf32(m, aabb_p + 0x00u, minx);
    if (m_ldf32(m, aabb_p + 0x04u) > miny) m_stf32(m, aabb_p + 0x04u, miny);
    if (m_ldf32(m, aabb_p + 0x08u) > minz) m_stf32(m, aabb_p + 0x08u, minz);
    if (m_ldf32(m, aabb_p + 0x0cu) < maxx) m_stf32(m, aabb_p + 0x0cu, maxx);
    if (m_ldf32(m, aabb_p + 0x10u) < maxy) m_stf32(m, aabb_p + 0x10u, maxy);
    if (m_ldf32(m, aabb_p + 0x14u) < maxz) m_stf32(m, aabb_p + 0x14u, maxz);

    c->sp = saved_sp;
}

// ============================================================================
// SECTION 3: Unified 0-ULP tbl1[0..15] + inner instanced path
// ============================================================================
// Parameterized by flags4 = f13 | (f12 << 1) | (f11 << 2) | (f10 << 3):
//   f13 = bit 0: near-plane clamp (0x80000000 -> entry+0x14, sub+0x2a, p18+0xa if f11)
//   f12 = bit 1: shadow cascade test (outer if f12 && !f10; inner always if f12)
//   f11 = bit 2: frustum culling (0x02b33af0) + 0xffbfffff mask + inner conditional ret
//   f10 = bit 3: suppresses outer 0x02b25110 (still passed via flags4)

ACNH_HOT static uint32_t hle_tbl1_inner_unified(Cpu *c, uint32_t this_p, uint32_t entry_p,
                                                uint32_t scene_p, uint32_t w24_flags,
                                                uint32_t core_id,
                                                uint32_t f11, uint32_t f12, uint32_t f13,
                                                int is_first_view) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x110ull);
    c->sp = (uint64_t)sp32;

    uint32_t sph_model = m_ldp32(m, this_p + 0x38u);
    uint32_t inst_mgr  = m_ldp32(m, this_p + 0x10u);
    uint32_t view_va   = m_ldp32(m, entry_p + 0x20u);
    uint32_t b_af      = (uint32_t)m_ld8(m, this_p + 0xafu);
    uint32_t sub_arr   = m_ldp32(m, inst_mgr + 0x10u);
    uint32_t view_idx  = (uint32_t)m_ld16(m, view_va);
    uint32_t frustum   = m_ldp32(m, view_va + (b_af << 3) + 0x18u);
    uint32_t orig_0c   = m_ld32(m, entry_p + 0x0cu);
    m_st32(m, entry_p + 0x0cu, 0u);

    uint32_t p30     = m_ldp32(m, inst_mgr + 0x30u);
    uint32_t cap28   = m_ld32(m, inst_mgr + 0x28u);
    uint32_t slot90  = (cap28 > view_idx) ? (p30 + view_idx * 0x90u) : p30;
    uint32_t rec_va  = slot90 + 0x80u;

    c->x[0] = (uint64_t)rec_va;
    c->x[1] = (uint64_t)core_id;
    hle_game_02b35100(c);

    uint32_t max_lod = ((w24_flags & 4u) != 0u) ? (uint32_t)m_ld8(m, this_p + 0xb0u) : 1u;

    uint32_t cb_obj = this_p + 0x80u;
    c->x[0] = (uint64_t)cb_obj;
    t36_call(c, m_ld64(m, m_ldp32(m, cb_obj) + 0x10u), 0x02b34994ull);
    uint32_t has_cb = (uint32_t)c->x[0];

    if (is_first_view) {
        m_st32(m, sp32 + 0x70u, 1u);
        m_st64(m, sp32 + 0x78u, (uint64_t)this_p);
        m_st64(m, sp32 + 0x80u, 0ull);
        m_st64(m, sp32 + 0x88u, 0ull);
        m_st32(m, sp32 + 0x90u, 0xffffffffu);
    }

    uint32_t p48       = m_ldp32(m, this_p + 0x48u);
    uint8_t  b68       = m_ld8(m, inst_mgr + 0x68u);
    uint16_t hba       = m_ld16(m, this_p + 0xbau);
    int32_t  n_sub     = (int32_t)m_ld32(m, inst_mgr + 0x1cu); // 0x02b35ab0
    uint32_t lod_param = p48 + view_idx * 0x58u + 8u;
    uint32_t shad_va   = scene_p + 0x15f8u;
    uint32_t view_bit  = 1u << view_idx;
    const float k_fmax = t36_u32_to_f32(0x7f7fffffu);

    uint32_t aca_flags = (uint32_t)(b68 & 1u) | (((uint32_t)hba >> 1) & 6u);
    uint32_t mat_p38   = inst_mgr + 0x38u;
    uint32_t aabb_p6c  = inst_mgr + 0x6cu;
#ifndef GAME_HOT_HLE_STANDALONE
    const bool outdoor_dlg_ev = (view_idx == 0u) ? ((t36_perf_flags() & ACNH_PF_OUTDOOR_DLG_EV) != 0u) : false;
    const int  inner_is_nw    = (view_idx == 0u && f12) ? t36_is_model_unit_nw(m, this_p) : 0;
    const int  inner_is_actor = (inner_is_nw) ? t36_nw_is_actor(m, this_p) : 0;
    const int  inner_skinned  = (inner_is_nw && !inner_is_actor) ? t36_nw_is_skinned(m, this_p) : 0;
#endif

    for (int32_t i = 0; i < n_sub; i++) {
        uint32_t sub = m_ldp32(m, sub_arr + ((uint32_t)i << 3));

        if (is_first_view) {
            if ((has_cb & 1u) != 0u && (m_ld8(m, sub + 0x122u) & 4u) != 0u) {
                m_st64(m, sp32 + 0x80u, (uint64_t)sub);
                c->x[0] = (uint64_t)cb_obj;
                c->x[1] = (uint64_t)(sp32 + 0x70u);
                t36_call(c, m_ld64(m, m_ldp32(m, cb_obj)), 0x02b34a60ull);
            }
            c->x[0] = (uint64_t)sub;
            c->x[1] = (uint64_t)aca_flags;
            c->x[2] = (uint64_t)sph_model;
            c->x[3] = (uint64_t)mat_p38;
            c->x[4] = (uint64_t)aabb_p6c;
            c->x[5] = (uint64_t)scene_p;
            hle_game_02aca390(c);
        }

        uint32_t sub_vs = m_ldp32(m, sub + 8u) + (view_idx << 5);
        m_st32(m, sub_vs, 0u);

        if ((m_ld8(m, sub + 0x122u) & 1u) == 0u) continue;
        if ((m_ld16(m, sub + 0x11eu) & view_bit) == 0u) continue;

        float sx = m_ldf32(m, sub + 0x98u);
        float sy = m_ldf32(m, sub + 0x9cu);
        float sz = m_ldf32(m, sub + 0xa0u);
        float sr = m_ldf32(m, sub + 0xa4u);
        float z_view = m_ldf32(m, frustum + 0x2cu)
                     + (((m_ldf32(m, frustum + 0x20u) * sx) + (m_ldf32(m, frustum + 0x24u) * sy))
                        + (m_ldf32(m, frustum + 0x28u) * sz));
        m_stf32(m, sub_vs + 0x18u, z_view);

        float lod_s0 = k_fmax;
        if (z_view < 0.0f) {
            float nr = -(sr * m_ldf32(m, frustum + 0xf8u));
            lod_s0 = nr / z_view;
        }
        m_stf32(m, sub_vs + 0x14u, lod_s0);

#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t orig_vis = 1u;
#endif
        uint32_t mask;
        if (f11) {
            uint32_t vis = t36_inline_02b33af0(m, frustum, sub + 0x98u, sr, z_view);
#ifndef GAME_HOT_HLE_STANDALONE
            orig_vis = vis;
            // Wave Q8.1 visual fix: NEVER cull foreground (<24u) instanced/attached meshes
            // (Player hair/tops/hats/tools can have sr <= 1.8f which gov=3 culls at nz>=0!).
            if (vis != 0u && view_idx == 0u && (-z_view) >= 24.0f && sr <= 5.5f &&
                acnh_perf_should_cull_small_prop(m, frustum, sx, sy, sz, sr)) {
                vis = 0u;
            }
#endif
            if (vis != 0u) {
                if (f13 && z_view < m_ldf32(m, view_va + 4u)) {
                    m_st16(m, sub + 0x2au, (uint16_t)(m_ld16(m, sub + 0x2au) | m_ld16(m, view_va + 2u)));
                    m_st32(m, entry_p + 0x14u, 0x80000000u);
                }
                float zr = z_view + sr;
                float e0 = m_ldf32(m, entry_p + 0u);
                float e4 = m_ldf32(m, entry_p + 4u);
                m_stf32(m, entry_p + 0u, (e0 > zr) ? e0 : zr);
                m_stf32(m, entry_p + 4u, (e4 > lod_s0) ? e4 : lod_s0);
                mask = orig_0c;
            } else {
                mask = orig_0c & ~m_ld32(m, entry_p + 0x10u);
            }
        } else {
            if (f13 && z_view < m_ldf32(m, view_va + 4u)) {
                m_st16(m, sub + 0x2au, (uint16_t)(m_ld16(m, sub + 0x2au) | m_ld16(m, view_va + 2u)));
                m_st32(m, entry_p + 0x14u, 0x80000000u);
            }
            float zr = z_view + sr;
            float e0 = m_ldf32(m, entry_p + 0u);
            float e4 = m_ldf32(m, entry_p + 4u);
            m_stf32(m, entry_p + 0u, (e0 > zr) ? e0 : zr);
            m_stf32(m, entry_p + 4u, (e4 > lod_s0) ? e4 : lod_s0);
            mask = orig_0c;
        }

        if (f12 && (m_ld8(m, entry_p + 8u) & 0x20u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8 Cut B3 + Wave W.6 Rank #3: Hook offscreen_shadow, small_shadow (<=7.5f),
            // and free-roam far_horizon_shadow (<=16.5f / 24.0f in ev_dlg, matching t12_mdl.c:910!)
            // into instanced ModelUnitNW shadow pass (shielding actors & skinned models); when culled,
            // clear cascade bits 0x1e0 and skip t36_call_02b25110!
            int shd_culled = 0;
            if (view_idx == 0u && !inner_is_actor) {
                const float off_shd_cap = outdoor_dlg_ev ? 32.0f : 24.0f;
                const float far_shd_cap = outdoor_dlg_ev ? 24.0f : 16.5f;
                if (orig_vis == 0u && sr <= off_shd_cap &&
                    acnh_perf_should_cull_offscreen_shadow(m, frustum, sx, sy, sz, sr)) {
                    shd_culled = 1;
                } else if (sr <= 7.5f &&
                           acnh_perf_should_cull_small_shadow(m, frustum, sx, sy, sz, sr)) {
                    shd_culled = 1;
                } else if (!inner_skinned && sr <= far_shd_cap &&
                           acnh_perf_should_cull_far_horizon_shadow(m, frustum, sx, sy, sz, sr)) {
                    shd_culled = 1;
                }
            }
            if (shd_culled) {
                mask &= 0xfffffe1fu;
            } else
#endif
            {
                uint32_t cmask = t36_call_02b25110(c, shad_va, view_idx, sub + 0x98u, core_id,
                                                   (uint32_t)m_ld8(m, this_p + 0xb1u), lod_s0);
                mask = (mask & 0xfffffe1fu) | (cmask << 5);
            }
        }

        if (mask != 0u) {
            t36_inline_02b3c7b0(m, sub_vs, max_lod, lod_param, m_ldf32(m, view_va + 8u), (view_idx == 0u));
            m_st32(m, sub_vs, mask);
            m_st32(m, entry_p + 0x0cu, m_ld32(m, entry_p + 0x0cu) | mask);

            c->x[0] = (uint64_t)rec_va;
            c->x[1] = (uint64_t)sub;
            c->x[2] = (uint64_t)mask;
            c->x[3] = (uint64_t)m_ld8(m, sub_vs + 0x10u);
            hle_game_02b35140(c);

            if ((m_ld8(m, sub + 0x122u) & 8u) != 0u) {
                m_st8(m, entry_p + 0x28u, 1u);
            }
        }
    }

    c->x[0] = (uint64_t)rec_va;
    c->x[1] = (uint64_t)core_id;
    hle_game_02b351c0(c);

    uint8_t  b8    = m_ld8(m, entry_p + 8u);
    uint32_t res0c = m_ld32(m, entry_p + 0x0cu);
    if ((b8 & 0x20u) != 0u) {
        m_st8(m, entry_p + 8u, (uint8_t)(b8 | ((res0c >> 5) & 0x0fu)));
    }

    uint32_t ret;
    if (!f11) {
        c->x[0] = (uint64_t)inst_mgr;
        c->x[1] = (uint64_t)view_idx;
        hle_game_02b35ac0(c);
        ret = 1u;
    } else {
        if (res0c != 0u) {
            c->x[0] = (uint64_t)inst_mgr;
            c->x[1] = (uint64_t)view_idx;
            hle_game_02b35ac0(c);
        }
        ret = (res0c != 0u) ? 1u : 0u;
    }

    c->sp = saved_sp;
    return ret;
}

// Unified 0-ULP tbl1[0..15] dispatcher (exported for direct call from t12_mdl hle_game_02b31460)
ACNH_HOT void hle_tbl1_unified(Cpu *c, uint32_t flags4) {
    uint8_t *m        = c->mem;
    uint32_t this_p   = (uint32_t)c->x[0];
    uint32_t view_va  = (uint32_t)c->x[1];
    int32_t  n_views  = (int32_t)c->x[2];
    uint32_t out_arr  = (uint32_t)c->x[3];
    uint32_t scene_p  = (uint32_t)c->x[4];
    uint32_t vis_mask = (uint32_t)c->x[5];
    uint32_t w24_fl   = (uint32_t)c->x[6];
    uint32_t core_id  = (uint32_t)c->x[7];

    uint32_t f13 = flags4 & 1u;
    uint32_t f12 = (flags4 >> 1) & 1u;
    uint32_t f11 = (flags4 >> 2) & 1u;
    uint32_t f10 = (flags4 >> 3) & 1u;
    uint32_t outer_f12 = f12 & (f10 ^ 1u);

    uint32_t sph_va = m_ldp32(m, this_p + 0x38u);
    uint32_t flag_46f8 = 0u;
    if ((m_ld8(m, this_p + 0xbau) & 1u) != 0u) {
        flag_46f8 = t36_inline_02b1e8f0(m, scene_p + 0x46f8u);
    }
    uint32_t bit3_mask = ((flag_46f8 & 1u) != 0u) ? 8u : 0u;
    uint32_t max_lod   = ((w24_fl & 4u) != 0u) ? (uint32_t)m_ld8(m, this_p + 0xb0u) : 1u;

    int32_t out_cnt = 0;
    if (n_views >= 1) {
        uint32_t shad_va = scene_p + 0x15f8u;
        const float k_fmax = t36_u32_to_f32(0x7f7fffffu);
        int is_first_view = 1;
#ifndef GAME_HOT_HLE_STANDALONE
        const uint32_t pf_u           = t36_perf_flags();
        const bool     clean_shd_off  = (pf_u & ACNH_PF_CLEAN_SHD_OFF) != 0u;
        const bool     outdoor_dlg_ev = (pf_u & ACNH_PF_OUTDOOR_DLG_EV) != 0u;
#endif

        for (int32_t vi = 0; vi < n_views; vi++, view_va += 0x3d8u) {
            uint16_t v_mask2 = m_ld16(m, view_va + 2u);
            if ((vis_mask & (uint32_t)v_mask2) == 0u) continue;

            uint32_t entry_p = out_arr + (uint32_t)(out_cnt * 0x30);
            uint32_t b_af    = (uint32_t)m_ld8(m, this_p + 0xafu);
            uint32_t b_b2    = (uint32_t)m_ld8(m, this_p + 0xb2u);
            uint32_t v_f14   = m_ld32(m, view_va + 0x14u);
            uint32_t frustum = m_ldp32(m, view_va + (b_af << 3) + 0x18u);
            uint32_t v_idx   = (uint32_t)m_ld16(m, view_va);
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave R2 Eng 7: Defense-in-depth alongside 0x02af9a90 — strip directional
            // DepthShadow bit 0x20 on clean-off view 0 so e0c never retains 0x1e0u for
            // off-screen shadow casters (cleanly writes vs_38=0 & clears vis_mask!).
            if (__builtin_expect(clean_shd_off && (v_f14 & 0x20u) != 0u &&
                                 t36_depth_shadow_view_clean_off(m, shad_va, v_idx), 0)) {
                v_f14 &= ~0x20u;
            }
#endif
            uint32_t b8_init = v_f14 & b_b2;
            uint32_t p48     = m_ldp32(m, this_p + 0x48u);

            m_st64(m, entry_p + 0x20u, (uint64_t)view_va);
            m_st8(m,  entry_p + 0x08u, (uint8_t)b8_init);
            m_stf32(m, entry_p + 0x00u, -m_ldf32(m, frustum + 0xe4u));
            m_st32(m, entry_p + 0x04u, 0u);
            m_st64(m, entry_p + 0x14u, 0ull);
            m_st8(m,  entry_p + 0x28u, 0u);
            m_st32(m, entry_p + 0x1cu, 0xffffffffu);

            uint32_t w10_bit = 1u << b_af;
            uint32_t e10     = (b_af == 0u) ? (w10_bit | 6u) : w10_bit;
            m_st32(m, entry_p + 0x10u, e10);

            uint32_t e0c = e10 | bit3_mask
                         | ((b8_init << 5) & 0x200u)
                         | (((b8_init & 0x20u) != 0u) ? 0x1e0u : 0u);
            m_st32(m, entry_p + 0x0cu, e0c);

            uint32_t vslot_base = p48 + v_idx * 0x58u;
            uint32_t vs_38      = vslot_base + 0x38u;

            int keep = 0;
            if (m_ld64(m, this_p + 0x10u) != 0ull) {
                uint32_t inner_ret = hle_tbl1_inner_unified(
                    c, this_p, entry_p, scene_p, w24_fl, core_id,
                    f11, f12, f13, is_first_view);
                is_first_view = 0;
                keep = (inner_ret & 1u) != 0u;
            } else {
                float sx = m_ldf32(m, sph_va + 0u);
                float sy = m_ldf32(m, sph_va + 4u);
                float sz = m_ldf32(m, sph_va + 8u);
                float sr = m_ldf32(m, sph_va + 0x0cu);
                float z_view = m_ldf32(m, frustum + 0x2cu)
                             + (((m_ldf32(m, frustum + 0x20u) * sx) + (m_ldf32(m, frustum + 0x24u) * sy))
                                + (m_ldf32(m, frustum + 0x28u) * sz));
                m_stf32(m, vslot_base + 0x50u, z_view);

                float lod_s0 = k_fmax;
                if (z_view < 0.0f) {
                    float nr = -(sr * m_ldf32(m, frustum + 0xf8u));
                    lod_s0 = nr / z_view;
                }
                m_stf32(m, vslot_base + 0x4cu, lod_s0);

                if (f11) {
                    if (t36_inline_02b33af0(m, frustum, sph_va, sr, z_view) == 0u) {
                        e0c &= ~e10;
                        m_st32(m, entry_p + 0x0cu, e0c);
                    }
                    if ((flag_46f8 & 1u) != 0u) {
                        uint32_t fr30 = m_ldp32(m, view_va + 0x30u);
                        float z30 = m_ldf32(m, fr30 + 0x2cu)
                                  + (((m_ldf32(m, fr30 + 0x20u) * sx) + (m_ldf32(m, fr30 + 0x24u) * sy))
                                     + (m_ldf32(m, fr30 + 0x28u) * sz));
                        if (t36_inline_02b33af0(m, fr30, sph_va, sr, z30) == 0u) {
                            e0c &= ~8u;
                            m_st32(m, entry_p + 0x0cu, e0c);
                        }
                    }
                }

                uint8_t cur_b8 = m_ld8(m, entry_p + 8u);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave W.6 Rank #3: Mirror t12_mdl.c:901-914 upstream BEFORE t36_call_02b25110 so
                // culled off-screen/small/far-horizon non-instanced ModelUnitNW shadows skip 4-cascade
                // projection (and off-screen shadow-only models return keep = 0, skipping LOD & tbl2!).
                // Strictly shields Player*, Npc*, Insect*, Fish*, UnitIcon*, Tool*, and skinned far-horizon!
                int early_shd_culled = 0;
                if ((cur_b8 & 0x20u) != 0u && v_idx == 0u && sr > 0.01f) {
                    const float off_shd_cap = outdoor_dlg_ev ? 32.0f : 24.0f;
                    const float far_shd_cap = outdoor_dlg_ev ? 24.0f : 16.5f;
                    if (sr <= off_shd_cap &&
                        t36_is_model_unit_nw(m, this_p) &&
                        !t36_nw_is_actor(m, this_p)) {
                        if ((e0c & e10) == 0u &&
                            acnh_perf_should_cull_offscreen_shadow(m, frustum, sx, sy, sz, sr)) {
                            early_shd_culled = 1;
                        } else if (sr <= 7.5f &&
                                   acnh_perf_should_cull_small_shadow(m, frustum, sx, sy, sz, sr)) {
                            early_shd_culled = 1;
                        } else if (sr <= far_shd_cap && !t36_nw_is_skinned(m, this_p) &&
                                   acnh_perf_should_cull_far_horizon_shadow(m, frustum, sx, sy, sz, sr)) {
                            early_shd_culled = 1;
                        }
                    }
                }
                if (early_shd_culled) {
                    e0c &= 0xfffffe1fu;
                    m_st32(m, entry_p + 0x0cu, e0c);
                } else
#endif
                if (outer_f12) {
                    if ((cur_b8 & 0x20u) != 0u) {
                        uint32_t cmask = t36_call_02b25110(
                            c, shad_va, v_idx, sph_va, core_id,
                            (uint32_t)m_ld8(m, this_p + 0xb1u), lod_s0);
                        e0c = (e0c & 0xfffffe1fu) | (cmask << 5);
                        m_st32(m, entry_p + 0x0cu, e0c);
                        cur_b8 = (uint8_t)(cur_b8 | (cmask & 0x0fu));
                        m_st8(m, entry_p + 8u, cur_b8);
                    }
                } else {
                    if ((cur_b8 & 0x20u) != 0u) {
                        cur_b8 = (uint8_t)(cur_b8 | ((e0c >> 5) & 0x0fu));
                        m_st8(m, entry_p + 8u, cur_b8);
                    }
                }

                if (e0c != 0u || (m_ld8(m, this_p + 0xbau) & 2u) != 0u) {
                    t36_inline_02b3c7b0(m, vs_38, max_lod, vslot_base + 8u, m_ldf32(m, view_va + 8u), (v_idx == 0u));
                    float dist_val = m_ldf32(m, vslot_base + 0x50u) + m_ldf32(m, sph_va + 0x0cu);
                    m_stf32(m, entry_p + 0x00u, dist_val);
                    m_st32(m,  entry_p + 0x04u, m_ld32(m, vslot_base + 0x4cu));
                    if (f13 && dist_val < m_ldf32(m, view_va + 4u)) {
                        m_st32(m, entry_p + 0x14u, 0x80000000u);
                    }
                    keep = 1;
                } else {
                    m_st32(m, entry_p + 0x0cu, 0u);
                    keep = 0;
                }
            }

            if (keep) {
                if (f11 && f13) {
                    uint32_t p18 = m_ldp32(m, this_p + 0x18u);
                    if (p18 != 0u && m_ld32(m, entry_p + 0x14u) == 0x80000000u) {
                        m_st16(m, p18 + 0x0au, (uint16_t)(m_ld16(m, p18 + 0x0au) | v_mask2));
                    }
                }
                uint32_t e1c = m_ld32(m, entry_p + 0x1cu);
                if (f11) {
                    if (m_ldf32(m, entry_p + 0x00u) < m_ldf32(m, view_va + 0x0cu) ||
                        m_ldf32(m, entry_p + 0x04u) < m_ldf32(m, view_va + 0x10u)) {
                        e1c &= 0xffbfffffu;
                        m_st32(m, entry_p + 0x1cu, e1c);
                    }
                }
                m_st32(m, entry_p + 0x18u, (uint32_t)m_ld8(m, vslot_base + 0x48u));

                uint32_t af_bit  = 1u << (uint32_t)m_ld8(m, this_p + 0xafu);
                uint32_t final0c = m_ld32(m, entry_p + 0x0cu);
                uint32_t m_af    = ((af_bit & final0c) == 0u) ? 0x08000000u : 0xffffffffu;
                uint32_t m_b3    = ((final0c & 8u) == 0u) ? 0xf7ffffffu : 0xffffffffu;
                e1c = (e1c & m_b3) & m_af;
                m_st32(m, entry_p + 0x1cu, e1c);
                m_st32(m, vs_38, final0c);
                out_cnt++;
            } else {
                vis_mask &= ~(uint32_t)v_mask2;
                m_st32(m, vs_38, m_ld32(m, entry_p + 0x0cu));
            }
        }
    }

    m_st64(m, out_arr + (uint32_t)(out_cnt * 0x30) + 0x20u, 0ull);
    c->x[0] = (uint64_t)vis_mask;
}

// All 16 tbl1[0..15] table entries + inner instanced 0x02b31b90 / 0x02b31f90
#define T36_DEF_TBL1(pc_hex, idx) \
    ACNH_HOT void hle_game_##pc_hex(Cpu *c) { hle_tbl1_unified(c, (idx)); }

T36_DEF_TBL1(02b2c2b0,  0u)
T36_DEF_TBL1(02b2c630,  1u)
T36_DEF_TBL1(02b2c9c0,  2u)
T36_DEF_TBL1(02b2cd70,  3u)
T36_DEF_TBL1(02b2d160,  4u)
T36_DEF_TBL1(02b2d5a0,  5u)
T36_DEF_TBL1(02b2da20,  6u)
T36_DEF_TBL1(02b2deb0,  7u)
T36_DEF_TBL1(02b2e370,  8u)
T36_DEF_TBL1(02b2e6f0,  9u)
T36_DEF_TBL1(02b2ea80, 10u)
T36_DEF_TBL1(02b2ee00, 11u)
T36_DEF_TBL1(02b2f190, 12u)
T36_DEF_TBL1(02b2f5d0, 13u)
T36_DEF_TBL1(02b2fa50, 14u)
T36_DEF_TBL1(02b2fe90, 15u)
#undef T36_DEF_TBL1

ACNH_HOT void hle_game_02b31b90(Cpu *c) {
    c->x[0] = (uint64_t)hle_tbl1_inner_unified(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2],
        (uint32_t)c->x[3], (uint32_t)c->x[4], 0u, 0u, 0u, 1);
}

ACNH_HOT void hle_game_02b31f90(Cpu *c) {
    c->x[0] = (uint64_t)hle_tbl1_inner_unified(
        c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2],
        (uint32_t)c->x[3], (uint32_t)c->x[4], 0u, 0u, 0u, 0);
}

// ============================================================================
// SECTION 4: Job #1 (0x02afa720 thunk + 11 hot callees)
// ============================================================================

// Job #1 thunk: 0x02afa720 -> direct tail-call to hle_game_02af9640
ACNH_HOT ACNH_HOT_O3 void hle_game_02afa720(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t job = (uint32_t)c->x[0];
    c->x[0] = m_ld64(m, job + 0x18u);
    c->x[1] = (uint64_t)m_ld32(m, job + 0x20u);
    c->x[2] = (uint64_t)m_ld32(m, job + 0x24u);
    c->x[3] = (uint64_t)m_ld32(m, job + 0x28u);
    c->x[4] = (uint64_t)m_ld32(m, job + 0x2cu);
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02af9640(c);
#else
    t36_tailcall(c, 0x02af9640ull);
#endif
}

// 0x0295fb70 (33 insns): g3d::ModelObj::setDirtyBit8
ACNH_HOT void hle_game_0295fb70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t n   = (uint32_t)m_ld16(m, obj + 0x30u);
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t arr = m_ldp32(m, obj + 0x40u);
        uint32_t el  = arr + i * 0x70u;
        m_st32(m, el + 8u, m_ld32(m, el + 8u) | 8u);
    }
}

// 0x02955540 (74 insns): nn::g3d::ShapeAnimObj::Calculate
ACNH_HOT void hle_game_02955540(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t f_p = m_ldp32(m, obj + 8u);
    float s0     = m_ldf32(m, obj + 0x40u);
    float s8     = m_ldf32(m, f_p);
    if (s0 == s8) return;

    int32_t  w9  = (int32_t)m_ld32(m, obj + 0x3cu);
    uint32_t n   = (uint32_t)m_ld16(m, obj + 0x64u);
    uint32_t p48 = m_ldp32(m, obj + 0x48u);

    if (w9 >= 1 && w9 <= (int32_t)m_ld32(m, obj + 0x38u)) {
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t p58 = m_ldp32(m, obj + 0x58u);
            if ((m_ld8(m, p58 + (i << 2) + 3u) & 0x40u) == 0u) {
                uint32_t ent  = m_ldp32(m, obj + 0x70u) + i * 0x30u;
                int32_t  i9   = (int32_t)m_ld32(m, ent + 0x24u);
                int32_t  i8   = (int32_t)m_ld32(m, ent + 0x28u);
                uint32_t p80  = m_ldp32(m, obj + 0x80u);
                uint32_t p30  = m_ldp32(m, obj + 0x30u);
                c->x[0] = (uint64_t)ent;
                c->x[1] = (uint64_t)(p48 + (uint32_t)(i8 << 2));
                c->x[2] = (uint64_t)(p80 + (uint32_t)i8);
                c->x[3] = (uint64_t)(p30 + (uint32_t)(i9 * 0x0c));
                t36_v_set_f32_zero_hi(c, 0u, s8);
                t36_call(c, 0x02953530ull, 0x02955634ull);
            }
        }
    } else {
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t p58 = m_ldp32(m, obj + 0x58u);
            if ((m_ld8(m, p58 + (i << 2) + 3u) & 0x40u) == 0u) {
                uint32_t ent = m_ldp32(m, obj + 0x70u) + i * 0x30u;
                int32_t  i8  = (int32_t)m_ld32(m, ent + 0x28u);
                uint32_t p80 = m_ldp32(m, obj + 0x80u);
                c->x[0] = (uint64_t)ent;
                c->x[1] = (uint64_t)(p48 + (uint32_t)(i8 << 2));
                c->x[2] = (uint64_t)(p80 + (uint32_t)i8);
                t36_v_set_f32_zero_hi(c, 0u, s8);
                t36_call(c, 0x02953480ull, 0x029555d0ull);
            }
        }
    }
    m_st32(m, obj + 0x40u, m_ld32(m, m_ldp32(m, obj + 8u)));
}

// 0x02955670 (70 insns): nn::g3d::ShapeAnimObj::ApplyTo
ACNH_HOT void hle_game_02955670(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t mdl = (uint32_t)c->x[1];
    uint32_t n   = (uint32_t)m_ld16(m, obj + 0x64u);
    if (n == 0u) return;

    for (uint32_t i = 0u; i < n; i++) {
        uint32_t bind = m_ld32(m, m_ldp32(m, obj + 0x58u) + (i << 2));
        if ((bind & 0x80000000u) != 0u) continue;

        uint32_t ent     = m_ldp32(m, obj + 0x70u) + i * 0x30u;
        uint32_t n_key   = (uint32_t)m_ld16(m, ent + 0x22u);
        uint32_t shp_arr = m_ldp32(m, mdl + 0x40u);
        int32_t  off0    = (int32_t)m_ld32(m, ent + 0x28u);
        uint32_t p80     = m_ldp32(m, obj + 0x80u);
        uint32_t shp_idx = bind & 0x7fffu;
        uint32_t shp     = shp_arr + shp_idx * 0x70u;

        float w_rem = 1.0f;
        if (n_key >= 2u) {
            uint32_t p48 = m_ldp32(m, obj + 0x48u);
            for (uint32_t k = 1u; k < n_key; k++) {
                int32_t ki = off0 + (int32_t)k;
                int8_t  b6 = (int8_t)m_ld8(m, p80 + (uint32_t)ki);
                if (b6 == -1) continue;
                int32_t idx = (int32_t)b6;
                float val = m_ldf32(m, p48 + (uint32_t)(ki << 2));
                w_rem -= val;
                m_stf32(m, m_ldp32(m, shp + 0x28u) + (uint32_t)(idx << 2), val);
                m_st32(m, shp + 8u, m_ld32(m, shp + 8u) | 2u);
                uint32_t bm_arr = m_ldp32(m, shp + 0x30u);
                uint32_t bm_off = (uint32_t)((idx >> 5) << 2);
                m_st32(m, bm_arr + bm_off, m_ld32(m, bm_arr + bm_off) | (1u << (idx & 31)));
                p80 = m_ldp32(m, obj + 0x80u);
            }
        }
        int32_t idx0 = (int32_t)(int8_t)m_ld8(m, p80 + (uint32_t)off0);
        m_stf32(m, m_ldp32(m, shp + 0x28u) + (uint32_t)(idx0 << 2), w_rem);
        m_st32(m, shp + 8u, m_ld32(m, shp + 8u) | 2u);
        uint32_t bm_arr = m_ldp32(m, shp + 0x30u);
        uint32_t bm_off = (uint32_t)((idx0 >> 5) << 2);
        m_st32(m, bm_arr + bm_off, m_ld32(m, bm_arr + bm_off) | (1u << (idx0 & 31)));
    }
}

// 0x02abca30 (251 insns): gsys::ModelAnimation::resetMaterialAnim_
ACNH_HOT void hle_game_02abca30(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t am = (uint32_t)c->x[0];
    uint32_t mdl = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    if ((w2 & 0xffffu) == 0xffffu || w2 > 0xfffeffffu) return;

    int32_t idx = (int32_t)w2 >> 16;
    uint32_t lo16 = w2 << 16;
    if (lo16 != 0u) {
        int32_t kind = (int32_t)lo16 >> 16;
        idx += (int32_t)m_ld16(m, am + 0x9eu + (uint32_t)(kind << 1));
    }

    uint32_t cap90 = m_ld32(m, am + 0x90u);
    uint32_t arr98 = m_ldp32(m, am + 0x98u);
    uint32_t ent   = (cap90 > (uint32_t)idx) ? (arr98 + (uint32_t)(idx * 0x18)) : arr98;
    uint32_t cnt   = m_ld32(m, ent + 8u);
    if (cnt == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x190ull);
    c->sp = (uint64_t)sp32;

    uint32_t guard_va  = m_ldp32(m, 0x042e8440u);
    uint32_t rtti_va   = m_ldp32(m, 0x042e8448u);
    uint64_t rtti_vt   = m_ld64(m, 0x042e8450u) + 0x10ull;
    uint64_t vt_tex    = m_ld64(m, 0x0431a758u) + 0x10ull;
    uint64_t vt_mat    = m_ld64(m, 0x0431a760u) + 0x10ull;
    uint64_t fn_f60    = m_ld64(m, 0x04318f60u);
    uint32_t unit_arr  = m_ldp32(m, ent + 0x10u);

    for (uint32_t i = 0u; i < cnt; i++) {
        int32_t  u_idx = (int32_t)(int16_t)m_ld16(m, unit_arr + (i << 1));
        uint32_t unit  = m_ldp32(m, m_ldp32(m, mdl + 0x38u) + (uint32_t)(u_idx << 3));
        uint32_t x25   = m_ldp32(m, unit);

        if ((m_ld8(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t36_call(c, 0x0320e3e0ull, 0x02abcb20ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, rtti_va, rtti_vt);
                c->x[0] = (uint64_t)guard_va;
                t36_call(c, 0x0320e3f0ull, 0x02abcb40ull);
            }
        }
        if (x25 != 0u) {
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)rtti_va;
            t36_call(c, m_ld64(m, m_ldp32(m, x25)), 0x02abcb88ull);
            if ((c->x[0] & 1ull) == 0ull) x25 = 0u;
        }

        uint32_t x26 = m_ldp32(m, am + 0x68u) + m_ld32(m, am + 0xe0u);
        uint32_t res = m_ldp32(m, m_ldp32(m, ent));

        if ((w2 & 0xffffu) == 4u) {
            m_st64(m, x26 + 0x00u, vt_tex);
            m_st64(m, x26 + 0x08u, (uint64_t)(x26 + 0x10u));
            m_st64(m, x26 + 0x10u, 0ull);
            m_st64(m, x26 + 0x18u, 0x3f80000000000000ull);
            m_st64(m, x26 + 0x20u, fn_f60);
            m_st64(m, x26 + 0x28u, 0ull);
            for (uint32_t o = 0x30u; o < 0x80u; o += 8u) m_st64(m, x26 + o, 0ull);

            m_st32(m, sp32 + 0x40u, (uint32_t)m_ld16(m, am + 0xe4u));
            m_st32(m, sp32 + 0x44u, (uint32_t)m_ld16(m, res + 0x58u));
            m_st32(m, sp32 + 0x48u, (uint32_t)m_ld16(m, res + 0x5au));
            m_st16(m, sp32 + 0x4cu, 1u);
            m_st8(m,  sp32 + 0x4du, (uint8_t)((~m_ld8(m, res + 4u)) & 1u));
            m_st64(m, sp32 + 0x50u, 0ull);
            m_st64(m, sp32 + 0x58u, 0ull);
            m_st64(m, sp32 + 0x60u, 0ull);
            m_st64(m, sp32 + 0x68u, 8ull);   m_st64(m, sp32 + 0x70u, 0ull);
            m_st64(m, sp32 + 0x78u, ~0ull);  m_st64(m, sp32 + 0x80u, 0ull);
            m_st64(m, sp32 + 0x88u, 8ull);   m_st64(m, sp32 + 0x90u, 0ull);
            m_st64(m, sp32 + 0x98u, ~0ull);  m_st64(m, sp32 + 0xa0u, 0ull);
            m_st64(m, sp32 + 0xa8u, 8ull);   m_st64(m, sp32 + 0xb0u, 0ull);
            m_st64(m, sp32 + 0xb8u, ~0ull);

            c->x[0] = (uint64_t)(sp32 + 0x40u);
            t36_call(c, 0x0295df10ull, 0x02abcc54ull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)(sp32 + 0x40u);
            c->x[2] = m_ld64(m, am + 0x68u);
            c->x[3] = (uint64_t)m_ld32(m, am + 0xe0u);
            t36_call(c, 0x0295e000ull, 0x02abcc68ull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)res;
            t36_call(c, 0x0295e160ull, 0x02abcc74ull);

            uint32_t x27 = x25 + 0xd8u;
            c->x[0] = (uint64_t)x26;
            c->x[1] = m_ld64(m, x27);
            t36_call(c, m_ld64(m, m_ldp32(m, x26) + 0x20u), 0x02abcc8cull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)x27;
            t36_call(c, 0x0295e7f0ull, 0x02abcc98ull);

            uint32_t cb = m_ldp32(m, am + 0xc0u);
            if (cb != 0u) {
                c->x[0] = (uint64_t)cb;
                c->x[1] = (uint64_t)am;
                c->x[2] = (uint64_t)w2;
                c->x[3] = 0ull;
                c->x[4] = (uint64_t)x26;
                c->x[5] = (uint64_t)x25;
                t36_call(c, m_ld64(m, m_ldp32(m, cb) + 0x30u), 0x02abcdf0ull);
            }
        } else {
            m_st64(m, x26 + 0x00u, vt_mat);
            m_st64(m, x26 + 0x08u, (uint64_t)(x26 + 0x10u));
            m_st64(m, x26 + 0x10u, 0ull);
            m_st64(m, x26 + 0x18u, 0x3f80000000000000ull);
            m_st64(m, x26 + 0x20u, fn_f60);
            m_st64(m, x26 + 0x28u, 0ull);
            for (uint32_t o = 0x30u; o < 0xa0u; o += 8u) m_st64(m, x26 + o, 0ull);

            m_st32(m, sp32 + 0x40u, (uint32_t)m_ld16(m, am + 0xe6u));
            m_st32(m, sp32 + 0x44u, (uint32_t)m_ld16(m, res + 0x62u));
            m_st32(m, sp32 + 0x48u, (uint32_t)m_ld16(m, res + 0x66u) + (uint32_t)m_ld16(m, res + 0x68u));
            m_st32(m, sp32 + 0x4cu, (uint32_t)m_ld16(m, res + 0x6cu));
            m_st32(m, sp32 + 0x50u, (uint32_t)m_ld16(m, res + 0x64u));
            m_st16(m, sp32 + 0x54u, 1u);
            m_st8(m,  sp32 + 0x55u, (uint8_t)((~m_ld8(m, res + 4u)) & 1u));
            m_st64(m, sp32 + 0x58u, 0ull);
            m_st64(m, sp32 + 0x60u, 0ull);
            m_st64(m, sp32 + 0x68u, 0ull);
            for (uint32_t o = 0x70u; o < 0x120u; o += 0x20u) {
                m_st64(m, sp32 + o + 0x00u, 8ull);  m_st64(m, sp32 + o + 0x08u, 0ull);
                m_st64(m, sp32 + o + 0x10u, ~0ull); m_st64(m, sp32 + o + 0x18u, 0ull);
            }
            m_st64(m, sp32 + 0x110u, 8ull);  m_st64(m, sp32 + 0x118u, 0ull);
            m_st64(m, sp32 + 0x120u, ~0ull);

            c->x[0] = (uint64_t)(sp32 + 0x40u);
            t36_call(c, 0x02955a40ull, 0x02abcd84ull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)(sp32 + 0x40u);
            c->x[2] = m_ld64(m, am + 0x68u);
            c->x[3] = (uint64_t)m_ld32(m, am + 0xe0u);
            t36_call(c, 0x02955b80ull, 0x02abcd98ull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)res;
            t36_call(c, 0x02955d70ull, 0x02abcda4ull);

            uint32_t x27 = x25 + 0xd8u;
            c->x[0] = (uint64_t)x26;
            c->x[1] = m_ld64(m, x27);
            t36_call(c, m_ld64(m, m_ldp32(m, x26) + 0x20u), 0x02abcdbcull);

            c->x[0] = (uint64_t)x26;
            c->x[1] = (uint64_t)x27;
            t36_call(c, 0x02956e40ull, 0x02abcdc8ull);

            uint32_t cb = m_ldp32(m, am + 0xc0u);
            if (cb != 0u) {
                c->x[0] = (uint64_t)cb;
                c->x[1] = (uint64_t)am;
                c->x[2] = (uint64_t)w2;
                c->x[3] = 0ull;
                c->x[4] = (uint64_t)x26;
                c->x[5] = (uint64_t)x25;
                t36_call(c, m_ld64(m, m_ldp32(m, cb) + 0x28u), 0x02abcdf0ull);
            }
        }
    }

    c->sp = saved_sp;
}

// 0x02abdb20 (131 insns): gsys::ModelAnimation::calcMaterialAnim
ACNH_HOT void hle_game_02abdb20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t am  = (uint32_t)c->x[0];
    uint32_t mdl = (uint32_t)c->x[1];

    uint32_t b_ed = (uint32_t)m_ld8(m, am + 0xedu);
    uint32_t cap  = m_ld32(m, am + 0x70u);
    uint32_t n_rs = (cap < b_ed) ? cap : b_ed;
    if (n_rs != 0u) {
        uint32_t rs_arr = m_ldp32(m, am + 0x78u);
        for (uint32_t i = 0u; i < n_rs; i++) {
            uint32_t slot = rs_arr + (i << 2);
            c->x[0] = (uint64_t)am;
            c->x[1] = (uint64_t)mdl;
            c->x[2] = (uint64_t)m_ld32(m, slot);
            t36_call_self(c, hle_game_02abca30, 0x02abca30ull, 0x02abdb64ull);
            m_st32(m, slot, 0xffffffffu);
        }
    }
    m_st8(m, am + 0xedu, 0u);

    uint32_t n_mat = m_ld32(m, am + 0x48u);
    if (n_mat == 0u) return;

    uint32_t guard_va = m_ldp32(m, 0x042e8440u);
    uint32_t rtti_va  = m_ldp32(m, 0x042e8448u);
    uint64_t rtti_vt  = m_ld64(m, 0x042e8450u) + 0x10ull;
    uint32_t ent      = m_ldp32(m, am + 0x50u);

    for (uint32_t i = 0u; i < n_mat; i++, ent += 0x30u) {
        int32_t h0 = (int32_t)(int16_t)m_ld16(m, ent + 0u);
        if (h0 == -1) continue;
        if ((int16_t)m_ld16(m, ent + 2u) == -1) continue;
        int32_t h18 = (int32_t)(int16_t)m_ld16(m, ent + 0x18u);
        if (h18 == -1) continue;

        uint32_t unit = m_ldp32(m, m_ldp32(m, mdl + 0x38u) + (uint32_t)(h18 << 3));
        uint32_t anim = m_ldp32(m, ent + 0x10u);
        uint32_t x25  = m_ldp32(m, unit);

        if ((m_ld8(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t36_call(c, 0x0320e3e0ull, 0x02abdbd8ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, rtti_va, rtti_vt);
                c->x[0] = (uint64_t)guard_va;
                t36_call(c, 0x0320e3f0ull, 0x02abdbecull);
            }
        }
        if (x25 != 0u) {
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)rtti_va;
            t36_call(c, m_ld64(m, m_ldp32(m, x25)), 0x02abdc48ull);
            if ((c->x[0] & 1ull) == 0ull) x25 = 0u;
        }

        if ((m_ld8(m, ent + 0x1au) & 1u) != 0u) {
            c->x[0] = (uint64_t)anim;
            c->x[1] = m_ld64(m, x25 + 0xd8u);
            t36_call(c, m_ld64(m, m_ldp32(m, anim) + 0x20u), 0x02abdc6cull);
            m_st16(m, ent + 0x1au, (uint16_t)(m_ld16(m, ent + 0x1au) & 0xfffeu));

            uint32_t cb = m_ldp32(m, am + 0xc0u);
            if (cb != 0u) {
                int32_t kind = (int32_t)(int16_t)m_ld16(m, ent + 0u);
                if ((uint32_t)kind <= 5u) {
                    uint32_t voff = (kind == 4) ? 0x20u : 0x18u;
                    c->x[0] = (uint64_t)cb;
                    c->x[1] = (uint64_t)am;
                    c->x[2] = (uint64_t)m_ld32(m, ent);
                    c->x[3] = (uint64_t)i;
                    c->x[4] = (uint64_t)anim;
                    t36_call(c, m_ld64(m, m_ldp32(m, cb) + voff), 0x02abdcc0ull);
                }
            }
        }

        c->x[0] = (uint64_t)anim;
        t36_call(c, m_ld64(m, m_ldp32(m, anim) + 0x18u), 0x02abdcd0ull);

        c->x[0] = (uint64_t)anim;
        c->x[1] = (uint64_t)(x25 + 0xd8u);
        t36_call(c, m_ld64(m, m_ldp32(m, anim) + 0x38u), 0x02abdce4ull);

        uint32_t b2e2 = (uint32_t)m_ld8(m, x25 + 0x2e2u);
        uint32_t b2e1 = (uint32_t)m_ld8(m, x25 + 0x2e1u);
        uint32_t sh   = (uint32_t)(0xffffffffu << (b2e2 & 31u));
        uint32_t n2e1 = ((b2e1 & 0x0fu) | (sh << 4)) ^ 0xf0u;
        m_st8(m, x25 + 0x2e1u, (uint8_t)n2e1);
    }
}

// 0x02abd760 (118 insns): gsys::ModelAnimation::calcShapeAnim
ACNH_HOT void hle_game_02abd760(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t am  = (uint32_t)c->x[0];
    uint32_t mdl = (uint32_t)c->x[1];

    if ((int32_t)m_ld32(m, am + 0xb0u) < 1) return;
    uint32_t n_shp = m_ld32(m, am + 0x58u);
    if (n_shp == 0u) return;

    uint32_t guard_va = m_ldp32(m, 0x042e8440u);
    uint32_t rtti_va  = m_ldp32(m, 0x042e8448u);
    uint64_t rtti_vt  = m_ld64(m, 0x042e8450u) + 0x10ull;
    uint32_t base60   = m_ldp32(m, am + 0x60u);

    for (uint32_t i = 0u; i < n_shp; i++) {
        uint32_t ent = base60 + i * 0x98u;
        if ((int16_t)m_ld16(m, ent + 0u) == -1) continue;
        int32_t idx2 = (int32_t)(int16_t)m_ld16(m, ent + 2u);
        if (idx2 == -1) continue;

        uint32_t cap_b0 = m_ld32(m, am + 0xb0u);
        uint32_t arr_b8 = m_ldp32(m, am + 0xb8u);
        uint32_t slot   = (cap_b0 > (uint32_t)idx2) ? (arr_b8 + (uint32_t)(idx2 << 5)) : arr_b8;
        if ((int32_t)m_ld32(m, slot + 8u) < 1) continue;

        int32_t  u_idx = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, slot + 0x10u));
        uint32_t unit  = m_ldp32(m, m_ldp32(m, mdl + 0x38u) + (uint32_t)(u_idx << 3));
        uint32_t x23   = m_ldp32(m, unit);

        if ((m_ld8(m, guard_va) & 1u) == 0u) {
            c->x[0] = (uint64_t)guard_va;
            t36_call(c, 0x0320e3e0ull, 0x02abd7ccull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, rtti_va, rtti_vt);
                c->x[0] = (uint64_t)guard_va;
                t36_call(c, 0x0320e3f0ull, 0x02abd7e8ull);
            }
        }
        if (x23 != 0u) {
            c->x[0] = (uint64_t)x23;
            c->x[1] = (uint64_t)rtti_va;
            t36_call(c, m_ld64(m, m_ldp32(m, x23)), 0x02abd868ull);
            if ((c->x[0] & 1ull) == 0ull) x23 = 0u;
        }

        if ((m_ld8(m, ent + 0x94u) & 1u) != 0u) {
            uint32_t x24 = x23 + 0xd8u;
            c->x[0] = (uint64_t)(ent + 8u);
            c->x[1] = (uint64_t)x24;
            t36_call(c, 0x02955310ull, 0x02abd890ull);
            m_st16(m, ent + 0x94u, (uint16_t)(m_ld16(m, ent + 0x94u) & 0xfffeu));

            c->x[0] = (uint64_t)x24;
            t36_call_self(c, hle_game_0295fb70, 0x0295fb70ull, 0x02abd8a0ull);

            c->x[0] = (uint64_t)x23;
            t36_call(c, m_ld64(m, m_ldp32(m, x23) + 0x1e0u), 0x02abd8b4ull);
            int32_t n_sub = (int32_t)c->x[0];
            for (int32_t si = 0; si < n_sub; ) {
                uint32_t p = m_ldp32(m, m_ldp32(m, x23 + 0x168u) + ((uint32_t)si << 3));
                m_st8(m, p + 0x25au, (uint8_t)(m_ld8(m, p + 0x25au) | 0x10u));
                si++;
                c->x[0] = (uint64_t)x23;
                t36_call(c, m_ld64(m, m_ldp32(m, x23) + 0x1e0u), 0x02abd8e8ull);
                n_sub = (int32_t)c->x[0];
            }
        }

        c->x[0] = (uint64_t)(ent + 8u);
        t36_call_self(c, hle_game_02955540, 0x02955540ull, 0x02abd8fcull);

        c->x[0] = (uint64_t)(ent + 8u);
        c->x[1] = (uint64_t)(x23 + 0xd8u);
        t36_call_self(c, hle_game_02955670, 0x02955670ull, 0x02abd90cull);
    }
}

// 0x02ab77a0 (36 insns): gsys::Model::calcAnimOnly
ACNH_HOT void hle_game_02ab77a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

    if (m_ld64(m, x20 + 0x50u) == 0ull) return;
    uint32_t cb = m_ldp32(m, x19 + 0x58u);
    if (cb != 0u) {
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)x19;
        t36_call(c, m_ld64(m, m_ldp32(m, cb)), 0x02ab77dcull);
    }
    if ((w21 & 1u) != 0u) {
        c->x[0] = m_ld64(m, x20 + 0x50u);
        c->x[1] = (uint64_t)x19;
        t36_call_weak(c, hle_game_02abd050, 0x02abd050ull, 0x02ab7804ull);
    }
    if ((w21 & 2u) != 0u) {
        c->x[0] = m_ld64(m, x20 + 0x50u);
        c->x[1] = (uint64_t)x19;
        t36_call_self(c, hle_game_02abdb20, 0x02abdb20ull, 0x02ab7818ull);
    }
    if ((w21 & 4u) != 0u) {
        c->x[0] = m_ld64(m, x20 + 0x50u);
        c->x[1] = (uint64_t)x19;
        t36_call_self(c, hle_game_02abd760, 0x02abd760ull, 0x02ab782cull);
    }
}

// 0x02ab84e0 (87 insns): gsys::Model::calcPostAnim
ACNH_HOT void hle_game_02ab84e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t mdl = (uint32_t)c->x[0];
    uint8_t  b83 = m_ld8(m, mdl + 0x283u);

    if ((b83 & 1u) != 0u) {
        if ((b83 & 2u) != 0u) {
            c->x[0] = (uint64_t)mdl;
            c->x[1] = 7ull;
            t36_call_weak(c, hle_game_02ab7c60, 0x02ab7c60ull, 0x02ab8568ull);
        } else {
            uint32_t am = m_ldp32(m, mdl + 0x50u);
            if (am != 0u) {
                uint32_t cb = m_ldp32(m, mdl + 0x58u);
                if (cb != 0u) {
                    c->x[0] = (uint64_t)cb;
                    c->x[1] = (uint64_t)mdl;
                    t36_call(c, m_ld64(m, m_ldp32(m, cb)), 0x02ab8598ull);
                    am = m_ldp32(m, mdl + 0x50u);
                }
                c->x[0] = (uint64_t)am;
                c->x[1] = (uint64_t)mdl;
                t36_call_weak(c, hle_game_02abd050, 0x02abd050ull, 0x02ab85a4ull);

                c->x[0] = m_ld64(m, mdl + 0x50u);
                c->x[1] = (uint64_t)mdl;
                t36_call_self(c, hle_game_02abdb20, 0x02abdb20ull, 0x02ab85b4ull);

                c->x[0] = m_ld64(m, mdl + 0x50u);
                c->x[1] = (uint64_t)mdl;
                t36_call_self(c, hle_game_02abd760, 0x02abd760ull, 0x02ab85c4ull);
            }
        }
    } else if ((b83 & 2u) != 0u) {
        uint32_t cb = m_ldp32(m, mdl + 0x58u);
        if (cb != 0u) {
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)mdl;
            t36_call(c, m_ld64(m, m_ldp32(m, cb) + 8u), 0x02ab851cull);
        }
        uint32_t cnt = m_ld32(m, mdl + 0x40u);
        if (cnt != 0u) {
            uint32_t arr = m_ldp32(m, mdl + 0x48u);
            for (uint32_t i = 0u; i < cnt; i++) {
                c->x[0] = (uint64_t)mdl;
                c->x[1] = m_ld64(m, arr + (i << 3));
                t36_call_weak(c, hle_game_02ab7990, 0x02ab7990ull, 0x02ab8538ull);
            }
        }
        if (cb != 0u) {
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)mdl;
            t36_call(c, m_ld64(m, m_ldp32(m, cb) + 0x10u), 0x02ab8554ull);
        }
        m_st8(m, mdl + 0x280u, (uint8_t)(m_ld8(m, mdl + 0x280u) & 0xfeu));
    }

    if ((m_ld8(m, mdl + 0x283u) & 4u) != 0u) {
        uint32_t cnt = m_ld32(m, mdl + 0x40u);
        if (cnt != 0u) {
            uint32_t arr = m_ldp32(m, mdl + 0x48u);
            for (uint32_t i = 0u; i < cnt; i++) {
                uint32_t unit = m_ldp32(m, arr + (i << 3));
                uint32_t obj  = m_ldp32(m, unit);
                c->x[0] = (uint64_t)obj;
                t36_call(c, m_ld64(m, m_ldp32(m, obj) + 0x260u), 0x02ab85e8ull);
            }
        }
    }
}

// Fast inline helper for vtable[+0x218] (0x02adaa40 == ldrb w0, [x0, #0xf0]; ret)
ACNH_ALWAYS_INLINE uint32_t t36_call_vt218(Cpu *c, uint32_t obj, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, obj) + 0x218u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(fn == 0x02adaa40ull, 1)) {
        return (uint32_t)m_ld8(m, obj + 0xf0u);
    }
#endif
    c->x[0] = (uint64_t)obj;
    t36_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// 0x02b2b6f0 (387 insns): gsys::ModelUnit::updateMaterialFlags_
ACNH_HOT void hle_game_02b2b6f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t mu = (uint32_t)c->x[0];
    int32_t  mi = (int32_t)c->x[1];

    uint32_t mat_ent = m_ldp32(m, mu + 0x50u) + (uint32_t)(mi * 0x0c);
    uint32_t w8      = m_ld32(m, mat_ent);
    uint32_t w9_t    = ((w8 & 8u) == 0u) ? 0x30000000u : 0x10000000u;
    uint32_t w10     = ((w8 & 0x0cu) == 0u) ? 0x20000000u : w9_t;

    uint16_t h6  = m_ld16(m, mat_ent + 6u);
    uint32_t w24 = (w10 & ~0x07800000u)
                 | (((uint32_t)h6 & 0x20u) << 18)
                 | (((uint32_t)h6 & 0x40u) << 18)
                 | (((uint32_t)h6 & 0x80u) << 18)
                 | (((uint32_t)h6 & 0x100u) << 18);

    uint32_t w9_mode = (uint32_t)m_ld8(m, mat_ent + 0x0au) & 7u;
    int32_t  w25;

    if ((w8 & 0x40u) != 0u) {
        w25 = (w9_mode >= 2u) ? 4 : 3;
    } else if ((uint32_t)(w9_mode - 2u) < 4u) {
        if ((w10 & 0x20000000u) != 0u) {
            if ((w8 & 0x10000u) != 0u) w24 |= 0x100000u; else w24 &= ~0x100000u;
            if ((w8 & 0x10u)    != 0u) w24 |= 0x8000000u; else w24 &= ~0x8000000u;
            if ((w8 & 0x40000u) != 0u) {
                uint32_t addb = ((w8 & 0x80000u) == 0u) ? 0x1000u : 0x800u;
                w24 = (w24 & 0xdfffffffu) | addb;
            }
            uint32_t w11_a = w8 & 0xa0000u;
            if (w9_mode == 4u) {
                w25 = 1;
                if ((w8 & 0x80u) != 0u && w11_a != 0xa0000u) {
                    w24 = (w24 & (0xdffffff7u - 0x3f8u)) | 0x400u;
                }
            } else if (w9_mode == 3u) {
                uint32_t base = w24 & 0xdfffffffu;
                w24 = (w11_a != 0xa0000u) ? (base | 0x100u) : (base | 0x200u);
                w25 = 1;
            } else {
                if (w11_a == 0xa0000u) {
                    uint32_t b_hi = ((w8 & 0x100000u) == 0u) ? 0x20u : 0x60u;
                    w24 |= b_hi | ((w8 >> 1) & 0x80u);
                } else {
                    const uint32_t k_m = 0xdffffff7u;
                    if ((w8 & 0x800000u) != 0u) w24 = (w24 & 0xdfffdfffu) | 0x2000u;
                    if ((w8 & 0x100u)    != 0u) w24 = (w24 & (k_m + 7u)) | 1u;
                    if ((w8 & 0x200u)    != 0u) w24 = (w24 & (k_m + 6u)) | 2u;
                    if ((w8 & 0x400u)    != 0u) w24 = (w24 & (k_m + 4u)) | 4u;
                    if ((w8 & 0x800u)    != 0u) w24 = (w24 & 0xdfffffffu) | 8u;
                    if ((w8 & 0x1000u)   != 0u) w24 = (w24 & (k_m - 8u)) | 0x10u;
                }
                w25 = 1;
            }
        } else {
            w25 = 1;
        }
    } else if (w9_mode <= 1u) {
        if ((w10 & 0x20000000u) != 0u) {
            if ((w8 & 0x4000u)  != 0u) w24 |= 0x40u;      else w24 &= ~0x40u;
            if ((w8 & 0x2000u)  != 0u) w24 |= 0x80u;      else w24 &= ~0x80u;
            if ((w8 & 0x10000u) != 0u) w24 |= 0x100000u;  else w24 &= ~0x100000u;
            if ((w8 & 0x8000u)  != 0u) w24 |= 0x400000u;  else w24 &= ~0x400000u;
            if ((w8 & 0x10u)    != 0u) w24 |= 0x8000000u; else w24 &= ~0x8000000u;
            w25 = 0;
            if ((w8 & 0x80u) != 0u) {
                w24 = (w24 & (0xdffffff7u - 0xf8u)) | 0x100u;
            } else if ((w8 & 0x100u) != 0u) {
                w24 = (w24 & 0xdfffffffu) | 8u;
            } else if ((w8 & 0x20u) != 0u) {
                w24 |= 2u;
            } else {
                w24 |= (w8 >> 8) & 0x200u;
            }
        } else {
            w25 = 0;
        }
    } else {
        w25 = -1;
    }

    int32_t n_views = (int32_t)t36_call_vt218(c, mu, 0x02b2b7c4ull);
    if (n_views < 1) return;

    uint32_t w24_no29 = w24 & 0xdfffffffu;
    uint32_t w24_no2  = w24 & 0xfffffffbu;
    uint32_t w24_or2  = w24 | 4u;

    for (int32_t vi = 0; vi < n_views; vi++) {
        uint32_t p40_1 = m_ldp32(m, mu + 0x40u);
        int32_t  nv1   = (int32_t)t36_call_vt218(c, mu, 0x02b2b940ull);
        uint32_t x26   = p40_1 + (uint32_t)((mi * nv1 + vi) * 0x0c) + 2u;

        uint32_t p40_2 = m_ldp32(m, mu + 0x40u);
        int32_t  nv2   = (int32_t)t36_call_vt218(c, mu, 0x02b2b960ull);
        int32_t  w23   = mi * nv2 + vi;

        c->x[0] = (uint64_t)mu;
        c->x[1] = (uint64_t)(uint32_t)mi;
        c->x[2] = (uint64_t)(uint32_t)vi;
        t36_call(c, m_ld64(m, m_ldp32(m, mu) + 0x190u), 0x02b2b97cull);
        float s0 = t36_v_get_f32(c, 0u);

        uint32_t fe    = p40_2 + (uint32_t)(w23 * 0x0c);
        uint32_t fe_8  = fe + 8u;
        uint32_t fe_4  = fe + 4u;
        m_st32(m, fe_8, w24);
        m_st16(m, fe + 0u, 0u);
        m_st8(m,  fe_4, 0u);

        uint32_t w11 = w24;
        uint16_t w12 = 0u;
        int do_tail_a = 0; // reaches 0x2b2ba74
        int do_tail_b = 0; // reaches 0x2b2ba38

        if (w25 == -1) {
            w12 = 0u;
        } else if ((uint32_t)w25 <= 1u) {
            m_st16(m, fe + 0u, 1u);
            if (!(s0 < 1.0f)) {
                if ((w24 & 0x20000000u) != 0u) {
                    if (w25 != 0) {
                        if ((w24 & 0x20u) != 0u) {
                            w11 = w24_no29;
                            m_st32(m, fe_8, w11);
                        }
                        if ((m_ld8(m, x26) & 0x10u) == 0u) {
                            w11 &= 0xdfffffffu;
                            m_st32(m, fe_8, w11);
                        }
                        w12 = 1u;
                        if ((m_ld8(m, mat_ent + 1u) & 0x10u) != 0u) do_tail_a = 1;
                    } else {
                        w11 = ((m_ld16(m, x26) & 8u) == 0u) ? w24_no2 : w24_or2;
                        m_st32(m, fe_8, w11);
                        if ((m_ld8(m, x26) & 0x10u) == 0u) {
                            w11 &= 0xdfffffffu;
                            m_st32(m, fe_8, w11);
                        } else {
                            if ((w11 & 0x108u) == 0u) {
                                w11 = ((m_ld32(m, mat_ent) & 0x200000u) == 0u)
                                    ? (w11 | 0x10u) : (w11 | 0x20u);
                                m_st32(m, fe_8, w11);
                            }
                            uint32_t b2 = ((uint32_t)m_ld8(m, x26) >> 2) & 1u;
                            uint32_t c12 = w11 | b2;
                            w11 = ((c12 & 0x203u) == 0u) ? c12 : (c12 & 0xdfffffffu);
                            if (b2 != 0u || (c12 & 0x203u) != 0u) {
                                m_st32(m, fe_8, w11);
                            }
                        }
                        w12 = 9u;
                        m_st16(m, fe + 0u, w12);
                        if ((m_ld8(m, mat_ent) & 3u) != 0u) do_tail_b = 1;
                        else do_tail_a = 1;
                    }
                } else {
                    w12 = 1u;
                    if (w25 == 0) {
                        w12 |= 8u;
                        m_st16(m, fe + 0u, w12);
                        if ((m_ld8(m, mat_ent) & 3u) != 0u) do_tail_b = 1;
                        else do_tail_a = 1;
                    } else {
                        if ((m_ld8(m, mat_ent + 1u) & 0x10u) != 0u) do_tail_a = 1;
                    }
                }
            } else {
                m_st16(m, fe + 0u, 0u);
                uint32_t m_ent2 = m_ldp32(m, mu + 0x50u) + (uint32_t)(mi * 0x0c);
                w12 = (((m_ld8(m, m_ent2 + 6u) & 8u) == 0u) || (s0 > 0.0f)) ? 4u : 0u;
                m_st16(m, fe + 0u, w12);
                if (w25 == 0) {
                    w12 |= 8u;
                    m_st16(m, fe + 0u, w12);
                    if ((m_ld8(m, mat_ent) & 3u) != 0u) do_tail_b = 1;
                    else do_tail_a = 1;
                } else {
                    if ((m_ld8(m, mat_ent + 1u) & 0x10u) != 0u) do_tail_a = 1;
                }
            }
        } else {
            w12 = 2u;
            m_st16(m, fe + 0u, w12);
            if (w25 == 3) {
                w12 |= 8u;
                m_st16(m, fe + 0u, w12);
            }
        }

        if (do_tail_b) {
            m_st8(m, fe_4, 0x10u);
            if ((m_ld8(m, x26) & 3u) != 0u) {
                uint8_t b1 = m_ld8(m, mu + 0xb1u);
                m_st8(m, fe_4, (uint8_t)(0x20u | (b1 & 0x0fu)));
            }
        } else if (do_tail_a) {
            if ((m_ld8(m, x26) & 3u) != 0u) {
                uint8_t b1 = m_ld8(m, mu + 0xb1u);
                m_st8(m, fe_4, (uint8_t)(0x20u | (b1 & 0x0fu)));
            }
        }

        if ((m_ld8(m, mat_ent) & 0x0au) != 0u || (m_ld16(m, x26) & 2u) != 0u) {
            m_st16(m, fe + 0u, (uint16_t)(w12 & 0xaaaau));
        }
        uint16_t hx = m_ld16(m, x26);
        if ((hx & 0x20u)  != 0u) { w11 |= 0x800000u;  m_st32(m, fe_8, w11); }
        hx = m_ld16(m, x26);
        if ((hx & 0x40u)  != 0u) { w11 |= 0x1000000u; m_st32(m, fe_8, w11); }
        hx = m_ld16(m, x26);
        if ((hx & 0x80u)  != 0u) { w11 |= 0x2000000u; m_st32(m, fe_8, w11); }
        hx = m_ld16(m, x26);
        if ((hx & 0x100u) != 0u) { w11 |= 0x4000000u; m_st32(m, fe_8, w11); }
    }
}

// 0x02b2bd00 (225 insns): gsys::ModelUnit::refreshDirtyFlags_
ACNH_HOT void hle_game_02b2bd00(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t mu = (uint32_t)c->x[0];

    m_st32(m, mu + 0xb8u, 0u);
    m_st8(m,  mu + 0xb2u, 0u);

    c->x[0] = (uint64_t)mu;
    t36_call(c, m_ld64(m, m_ldp32(m, mu) + 0xb8u), 0x02b2bd34ull);
    int32_t n_mat = (int32_t)c->x[0];
    if (n_mat < 1) return;

    for (uint32_t i = 0u; i < (uint32_t)n_mat; i++) {
        uint32_t p50 = m_ldp32(m, mu + 0x50u);
        uint32_t ent = p50 + i * 0x0cu;
        if ((m_ld8(m, ent + 6u) & 2u) != 0u) {
            c->x[0] = (uint64_t)mu;
            c->x[1] = (uint64_t)i;
            t36_call_self(c, hle_game_02b2b6f0, 0x02b2b6f0ull, 0x02b2bd58ull);
            m_st16(m, ent + 6u, (uint16_t)(m_ld16(m, ent + 6u) & 0xfffdu));
            p50 = m_ldp32(m, mu + 0x50u);
            ent = p50 + i * 0x0cu;
        }

        if ((m_ld8(m, ent) & 0x40u) == 0u) {
            uint16_t h6 = m_ld16(m, ent + 6u);
            uint32_t w0 = m_ld32(m, ent);
            uint16_t ba = m_ld16(m, mu + 0xbau);
            if ((h6 & 1u)    != 0u) ba |= 0x0004u;
            if ((h6 & 0x10u) != 0u) ba |= 0x0008u;
            if ((w0 & 0x0cu) != 0u) ba |= 0x0010u;
            if ((w0 & 0x10u) != 0u) ba |= 0x0001u;
            if ((h6 & 0x20u) != 0u) ba |= 0x0020u;
            if ((h6 & 0x40u) != 0u) ba |= 0x0040u;
            if ((h6 & 0x80u) != 0u) ba |= 0x0080u;
            if ((h6 & 0x100u)!= 0u) ba |= 0x0100u;
            m_st16(m, mu + 0xbau, ba);
        }

        int32_t n_views = (int32_t)t36_call_vt218(c, mu, 0x02b2bfb4ull);
        for (int32_t vi = 0; vi < n_views; vi++) {
            uint32_t p40 = m_ldp32(m, mu + 0x40u);
            int32_t  nv2 = (int32_t)t36_call_vt218(c, mu, 0x02b2bfd8ull);
            uint32_t fe  = p40 + (uint32_t)(((int32_t)i * nv2 + vi) * 0x0c);
            m_st8(m, mu + 0xb2u, (uint8_t)(m_ld8(m, mu + 0xb2u) | m_ld8(m, fe + 4u)));
            if ((m_ld8(m, fe) & 2u) != 0u) {
                m_st16(m, mu + 0xbau, (uint16_t)(m_ld16(m, mu + 0xbau) | 2u));
            }
        }

        uint32_t ent2 = m_ldp32(m, mu + 0x50u) + i * 0x0cu;
        uint16_t h8   = m_ld16(m, ent2 + 8u);
        if (h8 != 0u) {
            m_st16(m, mu + 0xb8u, (uint16_t)(m_ld16(m, mu + 0xb8u) | h8));
        }
    }
}

// 0x02b20340 (139 insns): gsys::ModelSceneEnv::submitReflectionModel
ACNH_HOT void hle_game_02b20340(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t env = (uint32_t)c->x[0];
    uint32_t mu  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    int8_t n_planes = (int8_t)m_ld8(m, env + 0x0cu);
    if (n_planes == 0) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    uint32_t mask23 = 0u;
    if ((w2 & 1u) != 0u) {
        uint32_t p10 = m_ldp32(m, mu + 0x10u);
        if (p10 != 0u) {
            if (n_planes >= 1) {
                int64_t i = 0;
                uint32_t off = 0x60u;
                do {
                    c->x[0] = (uint64_t)(m_ldp32(m, env + 0xe0u) + off);
                    c->x[1] = (uint64_t)(p10 + 0x6cu);
                    c->x[2] = (uint64_t)(p10 + 0x78u);
                    t36_call(c, 0x01741bb0ull, 0x02b203b0ull);
                    if ((c->x[0] & 1ull) != 0ull) mask23 |= (1u << (uint32_t)i);
                    n_planes = (int8_t)m_ld8(m, env + 0x0cu);
                    i++;
                    off += 0x410u;
                } while (i < (int64_t)n_planes);
            }
        } else {
            m_st32(m, sp32 + 0x0cu, 0u);
            if (n_planes >= 1) {
                int64_t i = 0;
                uint32_t off = 0x60u;
                do {
                    uint32_t sph = m_ldp32(m, mu + 0x38u);
                    c->x[0] = (uint64_t)(m_ldp32(m, env + 0xe0u) + off);
                    c->x[1] = (uint64_t)sph;
                    c->x[2] = (uint64_t)(sp32 + 0x0cu);
                    t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, sph + 0x0cu));
                    t36_call(c, 0x02b209b0ull, 0x02b20518ull);
                    if ((c->x[0] & 1ull) != 0ull) mask23 |= (1u << (uint32_t)i);
                    n_planes = (int8_t)m_ld8(m, env + 0x0cu);
                    i++;
                    off += 0x410u;
                } while (i < (int64_t)n_planes);
            }
        }
    } else {
        mask23 = ~(0xffffffffu << ((uint32_t)(int32_t)n_planes & 31u));
    }

    if (mask23 == 0u) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    uint32_t n_shapes = (uint32_t)m_ld16(m, mu + 0xb6u);
    if (n_shapes != 0u) {
        uint32_t b0 = (uint32_t)m_ld8(m, mu + 0xb0u) - 1u;
        uint32_t ba = (uint32_t)m_ld8(m, env + 0x0au);
        uint32_t lod_hi = ((b0 > ba) ? ba : b0) << 4;

        for (uint32_t si = 0u; si < n_shapes; si++) {
            uint32_t shp   = m_ldp32(m, m_ldp32(m, mu + 8u) + (si << 3));
            uint32_t m_idx = (uint32_t)m_ld16(m, shp + 0x16u);
            uint8_t  mf0   = m_ld8(m, m_ldp32(m, mu + 0x50u) + m_idx * 0x0cu);
            if ((mf0 & 0x0cu) == 0u) continue;

            int32_t slot = (int32_t)t36_atomic_fetch_add32(c, env + 0x18u, 1u);
            int32_t cap  = (int32_t)m_ld32(m, env + 0x38u);
            if (cap <= slot) continue;

            uint32_t q_idx   = ((m_ld8(m, shp + 0x18u) & 6u) != 0u) ? 1u : 0u;
            uint32_t pool    = m_ldp32(m, env + 0x40u);
            uint32_t item    = ((uint32_t)cap > (uint32_t)slot) ? (pool + (uint32_t)(slot * 0x18)) : pool;
            uint32_t shp_10  = m_ld32(m, shp + 0x10u);

            m_st64(m, item + 0x00u, (uint64_t)shp);
            m_st32(m, item + 0x08u, mask23);
            m_st16(m, item + 0x16u, 0xffffu);
            m_st8(m,  item + 0x14u, m_ld8(m, shp + 0x18u));

            c->x[0] = (uint64_t)shp;
            t36_call(c, m_ld64(m, m_ldp32(m, shp) + 0x18u), 0x02b2049cull);
            m_st32(m, item + 0x0cu, shp_10);
            m_st32(m, item + 0x10u, 0u);
            m_st8(m,  item + 0x15u, (uint8_t)(lod_hi | ((uint32_t)c->x[0] << 2)));

            uint32_t q_hdr  = env + (q_idx << 6);
            uint32_t q_arr  = m_ldp32(m, q_hdr + 0x78u);
            int32_t  q_slot = (int32_t)t36_atomic_fetch_add32(c, q_hdr + 0x84u, 1u);
            m_st64(m, q_arr + (uint32_t)((int64_t)q_slot << 3), (uint64_t)item);
        }
    }

    c->x[0] = 1ull;
    c->sp   = saved_sp;
}


// ============================================================================
// Common Section 5 helpers (RTTI cast, vec3 normalize, 4x4*3x4 FMA)
// ============================================================================

// Helper: lazy-init RTTI typeid guard + dynamic-cast via vtable[+0x48]
ACNH_ALWAYS_INLINE uint32_t t36_rtti_cast48(Cpu *c, uint32_t obj,
                                            uint32_t guard_got, uint32_t typeid_got,
                                            uint32_t vtbl_got,
                                            uint64_t lr_acq, uint64_t lr_rel,
                                            uint64_t lr_cast) {
    uint8_t *m = c->mem;
    uint32_t guard_va  = m_ldp32(m, guard_got);
    uint32_t typeid_va = m_ldp32(m, typeid_got);
    if ((m_ld8(m, guard_va) & 1u) == 0u) {
        c->x[0] = (uint64_t)guard_va;
        t36_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, typeid_va, m_ld64(m, vtbl_got) + 0x10ull);
            c->x[0] = (uint64_t)guard_va;
            t36_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
    if (obj == 0u) return 0u;
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)typeid_va;
    t36_call(c, m_ld64(m, m_ldp32(m, obj) + 0x48u), lr_cast);
    return ((c->x[0] & 1ull) != 0ull) ? obj : 0u;
}

// Helper: 3-vector normalize matching ARM64 fmul/fadd/fsqrt + NaN slow-path 0x0320e570
ACNH_ALWAYS_INLINE int t36_normalize_vec3(Cpu *c, float x, float y, float z,
                                          uint64_t lr_sqrt,
                                          float *ox, float *oy, float *oz) {
    float s1 = ((x * x) + (y * y)) + (z * z);
    float s0 = sqrtf(s1);
    if (s0 != s0) {
        t36_v_set_f32_zero_hi(c, 0u, s1);
        t36_call(c, 0x0320e570ull, lr_sqrt);
        s0 = t36_v_get_f32(c, 0u);
    }
    if (s0 > 0.0f) {
        float inv = 1.0f / s0;
        *ox = inv * x;
        *oy = inv * y;
        *oz = inv * z;
        return 1;
    }
    return 0;
}

// Helper: 4x4 * 3x4 FMA matrix multiply matching ARM64 NEON fmul + fmla + fmla + fadd
ACNH_ALWAYS_INLINE void t36_mul_mat44_mat34_fma(const uint8_t *m,
                                                uint32_t m44_va, uint32_t m34_va,
                                                uint8_t *out_m, uint32_t out_va) {
    float a0[4], a1[4], a2[4];
    for (int k = 0; k < 4; k++) {
        a0[k] = m_ldf32(m, m34_va + 0x00u + (uint32_t)(k << 2));
        a1[k] = m_ldf32(m, m34_va + 0x10u + (uint32_t)(k << 2));
        a2[k] = m_ldf32(m, m34_va + 0x20u + (uint32_t)(k << 2));
    }
    for (int r = 0; r < 4; r++) {
        uint32_t ro = (uint32_t)(r << 4);
        float q0 = m_ldf32(m, m44_va + ro + 0x00u);
        float q1 = m_ldf32(m, m44_va + ro + 0x04u);
        float q2 = m_ldf32(m, m44_va + ro + 0x08u);
        float q3 = m_ldf32(m, m44_va + ro + 0x0cu);
        for (int k = 0; k < 4; k++) {
            float acc = fmaf(a2[k], q2, fmaf(a1[k], q1, a0[k] * q0));
            float res = ((k == 3) ? q3 : 0.0f) + acc;
            m_stf32(out_m, out_va + ro + (uint32_t)(k << 2), res);
        }
    }
}

// ============================================================================
// SECTION 5: Job #2 (0x02af3540 — 19 functions + 5 pure-ret stubs)
// ============================================================================

// 5 pure-ret COLD stubs stripped from Job #2
ACNH_HOT void hle_game_02a69780(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02a93a20(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02a8f6c0(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02a88870(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02acd1c0(Cpu *c) { (void)c; }

// 0x02b3f3d0 (137 insns): DynamicLightMgr::applyLights
ACNH_HOT void hle_game_02b3f3d0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x23  = (uint32_t)c->x[0];
    uint32_t x22  = (uint32_t)c->x[1];
    uint32_t x21  = (uint32_t)c->x[2];
    uint32_t x20  = (uint32_t)c->x[3];
    uint32_t x19  = (uint32_t)c->x[4];

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t36_call(c, 0x029e6f40ull, 0x02b3f410ull);

    for (uint32_t x26 = 0u; x26 < 3u; x26++) {
        int32_t w27 = (int32_t)m_ld32(m, x23 + (x26 << 2) + 0x18u);
        if (w27 < 1) continue;
        for (int32_t w28 = 0; w28 < w27; w28++) {
            uint32_t w8_dim = m_ld32(m, x23 + 8u);
            uint32_t p10    = m_ldp32(m, x23 + 0x10u);
            uint32_t x24;
            if (x26 < w8_dim && m_ld32(m, x23 + 0x0cu) > (uint32_t)w28) {
                int32_t lin = (int32_t)(w8_dim * (uint32_t)w28 + x26);
                x24 = p10 + (uint32_t)(lin * 0x58);
            } else {
                x24 = p10;
            }
            float    s2 = m_ldf32(m, x24 + 0x34u);
            uint32_t fl = m_ld32(m, x24 + 0x3cu);
            if ((fl & 2u) == 0u) {
                uint32_t w25 = m_ld32(m, x22);
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)w25;
                c->x[2] = (uint64_t)(x24 + 0x20u);
                c->x[3] = (uint64_t)x24;
                c->x[4] = (s2 >= 0.0f) ? 1ull : 0ull;
                c->x[5] = (uint64_t)(x24 + 0x10u);
                t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x24 + 0x2cu));
                t36_v_set_f32_zero_hi(c, 1u, m_ldf32(m, x24 + 0x30u));
                t36_call(c, 0x02a2fd50ull, 0x02b3f50cull);

                uint32_t o28 = m_ldp32(m, x20 + 0x28u);
                c->x[0] = (uint64_t)o28;
                c->x[1] = (uint64_t)w25;
                c->x[2] = (uint64_t)m_ld32(m, x24 + 0x40u);
                t36_call(c, m_ld64(m, m_ldp32(m, o28) + 0xa0u), 0x02b3f524ull);

                m_st32(m, x22, m_ld32(m, x22) + 1u);
            } else if ((fl & 4u) == 0u) {
                uint32_t w25 = m_ld32(m, x21);
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)w25;
                c->x[2] = (uint64_t)(x24 + 0x20u);
                c->x[3] = (uint64_t)(x24 + 0x44u);
                c->x[4] = (uint64_t)x24;
                c->x[5] = (s2 >= 0.0f) ? 1ull : 0ull;
                c->x[6] = (uint64_t)(x24 + 0x10u);
                t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x24 + 0x50u));
                t36_v_set_f32_zero_hi(c, 1u, m_ldf32(m, x24 + 0x2cu));
                t36_v_set_f32_zero_hi(c, 2u, m_ldf32(m, x24 + 0x30u));
                t36_v_set_f32_zero_hi(c, 3u, m_ldf32(m, x24 + 0x54u));
                t36_call(c, 0x02a2fe90ull, 0x02b3f4a0ull);

                uint32_t o30 = m_ldp32(m, x20 + 0x30u);
                c->x[0] = (uint64_t)o30;
                c->x[1] = (uint64_t)w25;
                c->x[2] = (uint64_t)m_ld32(m, x24 + 0x40u);
                t36_call(c, m_ld64(m, m_ldp32(m, o30) + 0xa0u), 0x02b3f4b8ull);

                m_st32(m, x21, m_ld32(m, x21) + 1u);
            } else {
                uint8_t ge_flag = (s2 >= 0.0f) ? 1u : 0u;
                c->x[0] = (uint64_t)x19;
                c->x[1] = 1ull;
                t36_call(c, 0x029e6f40ull, 0x02b3f550ull);

                m_st32(m, x19 + 0x2e0u, m_ld32(m, x24 + 0x20u));
                m_st32(m, x19 + 0x2e4u, m_ld32(m, x24 + 0x24u));
                m_st32(m, x19 + 0x2e8u, m_ld32(m, x24 + 0x28u));
                m_st32(m, x19 + 0x308u, m_ld32(m, x24 + 0x44u));
                m_st32(m, x19 + 0x30cu, m_ld32(m, x24 + 0x48u));
                m_st32(m, x19 + 0x310u, m_ld32(m, x24 + 0x4cu));
                m_st32(m, x19 + 0x330u, m_ld32(m, x24 + 0x50u));
                m_st32(m, x19 + 0x350u, m_ld32(m, x24 + 0x2cu));
                m_st64(m, x19 + 0x370u, m_ld64(m, x24 + 0x00u));
                m_st64(m, x19 + 0x378u, m_ld64(m, x24 + 0x08u));
                m_st32(m, x19 + 0x3e0u, m_ld32(m, x24 + 0x30u));
                m_st32(m, x19 + 0x400u, m_ld32(m, x24 + 0x54u));
                m_st8(m,  x19 + 0x420u, ge_flag);
                m_st64(m, x19 + 0x398u, m_ld64(m, x24 + 0x10u));
                m_st64(m, x19 + 0x3a0u, m_ld64(m, x24 + 0x18u));
            }
        }
    }
}

// 0x02b1ce20 (417 insns): ModelSceneLight::calcLightPrePass
ACNH_HOT void hle_game_02b1ce20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

    if (m_ld64(m, x19 + 0x440u) == 0ull) return;
    if (m_ld8(m, m_ldp32(m, x19 + 8u) + 0x5d0u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    m_st64(m, sp32 + 0x28u, 0ull); // clears [sp+0x28] and [sp+0x2c]
    m_st32(m, sp32 + 0x24u, 0u);

    float s8 = m_ldf32(m, x19 + 0x628u);
    float s9 = m_ldf32(m, x19 + 0x648u);

    // Loop 1: point lights under CS [x19+0x468]+0x28
    uint32_t cs1 = m_ldp32(m, x19 + 0x468u) + 0x28u;
    t36_cs_lock(c, cs1, 0x02b1ce80ull);
    {
        uint32_t l9 = m_ldp32(m, x19 + 0x468u);
        int32_t  n  = (int32_t)m_ld32(m, l9 + 0x18u);
        if (n != 0) {
            uint32_t arr = m_ldp32(m, l9 + 0x20u);
            uint32_t w22 = 0u;
            for (int32_t i = 0; i < n; i++) {
                uint32_t x23 = m_ldp32(m, arr + ((uint32_t)i << 3));
                uint16_t h8  = m_ld16(m, x23 + 0x33cu);
                uint64_t p9  = m_ld64(m, x23 + 0x328u);
                m_st16(m, x23 + 0x33eu, h8);
                if (p9 != 0ull) m_st16(m, x23 + 0x33cu, 0u);
                if (h8 != 0u && m_ld8(m, x23 + 0x58u) != 0u) {
                    c->x[0] = (uint64_t)x23;
                    c->x[1] = m_ld64(m, x19 + 0x440u);
                    c->x[2] = (uint64_t)w22;
                    t36_v_set_f32_zero_hi(c, 0u, s8);
                    t36_v_set_f32_zero_hi(c, 1u, s9);
                    t36_call(c, m_ld64(m, m_ldp32(m, x23) + 0xb8u), 0x02b1cee0ull);

                    uint32_t o28 = m_ldp32(m, m_ldp32(m, x19 + 0x440u) + 0x28u);
                    c->x[0] = (uint64_t)o28;
                    c->x[1] = (uint64_t)w22;
                    c->x[2] = (uint64_t)m_ld16(m, x23 + 0x33eu);
                    t36_call(c, m_ld64(m, m_ldp32(m, o28) + 0xa0u), 0x02b1cefcull);

                    w22++;
                    m_st32(m, sp32 + 0x28u, w22);
                }
            }
        }
    }
    t36_cs_unlock(c, cs1, 0x02b1cf18ull);

    // Loop 2: spot lights under CS [x19+0x470]+0x28
    uint32_t cs2 = m_ldp32(m, x19 + 0x470u) + 0x28u;
    t36_cs_lock(c, cs2, 0x02b1cf28ull);
    uint32_t w21 = 0u;
    {
        uint32_t l9 = m_ldp32(m, x19 + 0x470u);
        int32_t  n  = (int32_t)m_ld32(m, l9 + 0x18u);
        if (n != 0) {
            uint32_t arr = m_ldp32(m, l9 + 0x20u);
            for (int32_t i = 0; i < n; i++) {
                uint32_t x23 = m_ldp32(m, arr + ((uint32_t)i << 3));
                uint16_t h8  = m_ld16(m, x23 + 0x36cu);
                uint64_t p9  = m_ld64(m, x23 + 0x358u);
                m_st16(m, x23 + 0x36eu, h8);
                if (p9 != 0ull) m_st16(m, x23 + 0x36cu, 0u);
                if (h8 != 0u && m_ld8(m, x23 + 0x58u) != 0u) {
                    c->x[0] = (uint64_t)x23;
                    c->x[1] = m_ld64(m, x19 + 0x440u);
                    c->x[2] = (uint64_t)w21;
                    t36_v_set_f32_zero_hi(c, 0u, s8);
                    t36_v_set_f32_zero_hi(c, 1u, s9);
                    t36_call(c, m_ld64(m, m_ldp32(m, x23) + 0xb8u), 0x02b1cf88ull);

                    uint32_t o30 = m_ldp32(m, m_ldp32(m, x19 + 0x440u) + 0x30u);
                    c->x[0] = (uint64_t)o30;
                    c->x[1] = (uint64_t)w21;
                    c->x[2] = (uint64_t)m_ld16(m, x23 + 0x36eu);
                    t36_call(c, m_ld64(m, m_ldp32(m, o30) + 0xa0u), 0x02b1cfa4ull);

                    w21++;
                    m_st32(m, sp32 + 0x24u, w21);
                }
            }
        }
    }
    t36_cs_unlock(c, cs2, 0x02b1cfc8ull);

    // Loop 3: extra spot lights under CS [x19+0x478]+0x28 (continues w21!)
    uint32_t cs3 = m_ldp32(m, x19 + 0x478u) + 0x28u;
    t36_cs_lock(c, cs3, 0x02b1cfd8ull);
    {
        uint32_t l9 = m_ldp32(m, x19 + 0x478u);
        int32_t  n  = (int32_t)m_ld32(m, l9 + 0x18u);
        if (n != 0) {
            uint32_t arr = m_ldp32(m, l9 + 0x20u);
            for (int32_t i = 0; i < n; i++) {
                uint32_t x23 = m_ldp32(m, arr + ((uint32_t)i << 3));
                uint16_t h8  = m_ld16(m, x23 + 0x484u);
                uint64_t p9  = m_ld64(m, x23 + 0x470u);
                m_st16(m, x23 + 0x486u, h8);
                if (p9 != 0ull) m_st16(m, x23 + 0x484u, 0u);
                if (m_ld8(m, x23 + 0x58u) != 0u && h8 != 0u) {
                    c->x[0] = (uint64_t)x23;
                    c->x[1] = (uint64_t)w21;
                    t36_v_set_f32_zero_hi(c, 0u, s8);
                    t36_v_set_f32_zero_hi(c, 1u, s9);
                    t36_call(c, 0x02af57b0ull, 0x02b1d024ull);

                    uint32_t o30 = m_ldp32(m, m_ldp32(m, x19 + 0x440u) + 0x30u);
                    c->x[0] = (uint64_t)o30;
                    c->x[1] = (uint64_t)w21;
                    c->x[2] = (uint64_t)m_ld16(m, x23 + 0x486u);
                    t36_call(c, m_ld64(m, m_ldp32(m, o30) + 0xa0u), 0x02b1d040ull);

                    w21++;
                    m_st32(m, sp32 + 0x24u, w21);

                    c->x[0] = (uint64_t)x23;
                    c->x[1] = 1ull;
                    t36_call(c, 0x02af5b10ull, 0x02b1d060ull);
                } else {
                    c->x[0] = (uint64_t)x23;
                    c->x[1] = 0ull;
                    t36_call(c, 0x02af5b10ull, 0x02b1d060ull);
                }
            }
        }
    }
    t36_cs_unlock(c, cs3, 0x02b1d074ull);

    // Loop 4: env lights type A ([0x0431aab0])
    {
        uint32_t x25 = m_ldp32(m, 0x0431aab0u);
        uint32_t env = m_ldp32(m, x19 + 0x458u);
        int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x25));
        uint32_t p20 = m_ldp32(m, env + 0x20u);
        uint32_t cap = m_ld32(m, env + 0x18u);
        uint32_t rng = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
        uint32_t cnt = (uint32_t)m_ld16(m, rng + 2u);
        for (uint32_t w26 = 0u; w26 < cnt; w26++) {
            env  = m_ldp32(m, x19 + 0x458u);
            t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x25));
            p20  = m_ldp32(m, env + 0x20u);
            cap  = m_ld32(m, env + 0x18u);
            rng  = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
            uint32_t x23 = 0u;
            if (w26 < (uint32_t)m_ld16(m, rng + 2u)) {
                uint32_t idx = w26 + (uint32_t)m_ld16(m, rng);
                x23 = m_ldp32(m, m_ldp32(m, env + 0x30u) + (idx << 3));
            }
            x23 = t36_rtti_cast48(c, x23, 0x0431aaf0u, 0x0431ab00u, 0x0431aaf8u,
                                  0x02b1d1a8ull, 0x02b1d1b8ull, 0x02b1d138ull);
            if (x23 != 0u && m_ld8(m, x23 + 0x58u) != 0u) {
                uint32_t w24 = m_ld32(m, sp32 + 0x24u);
                c->x[0] = (uint64_t)x23;
                c->x[1] = (uint64_t)w24;
                t36_v_set_f32_zero_hi(c, 0u, s8);
                t36_v_set_f32_zero_hi(c, 1u, s9);
                t36_call(c, 0x02af57b0ull, 0x02b1d160ull);
                m_st32(m, sp32 + 0x24u, w24 + 1u);
                c->x[0] = (uint64_t)x23;
                c->x[1] = 1ull;
                t36_call(c, 0x02af5b10ull, 0x02b1d174ull);
            } else if (x23 != 0u) {
                c->x[0] = (uint64_t)x23;
                c->x[1] = 0ull;
                t36_call(c, 0x02af5b10ull, 0x02b1d190ull);
            }
        }
    }

    // Loop 5: env lights type B ([0x0431aab8])
    {
        uint32_t x26 = m_ldp32(m, 0x0431aab8u);
        uint32_t env = m_ldp32(m, x19 + 0x458u);
        int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x26));
        uint32_t p20 = m_ldp32(m, env + 0x20u);
        uint32_t cap = m_ld32(m, env + 0x18u);
        uint32_t rng = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
        uint32_t cnt = (uint32_t)m_ld16(m, rng + 2u);
        for (uint32_t w27 = 0u; w27 < cnt; w27++) {
            env  = m_ldp32(m, x19 + 0x458u);
            t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x26));
            p20  = m_ldp32(m, env + 0x20u);
            cap  = m_ld32(m, env + 0x18u);
            rng  = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
            uint32_t x23 = 0u;
            if (w27 < (uint32_t)m_ld16(m, rng + 2u)) {
                uint32_t idx = w27 + (uint32_t)m_ld16(m, rng);
                x23 = m_ldp32(m, m_ldp32(m, env + 0x30u) + (idx << 3));
            }
            x23 = t36_rtti_cast48(c, x23, 0x0431ab18u, 0x0431ab20u, 0x0431aaf8u,
                                  0x02b1d2d4ull, 0x02b1d2e8ull, 0x02b1d280ull);
            if (x23 != 0u) {
                if (m_ld8(m, x23 + 0x58u) != 0u) {
                    uint32_t w24 = m_ld32(m, sp32 + 0x2cu);
                    c->x[0] = (uint64_t)x23;
                    c->x[1] = (uint64_t)w24;
                    t36_v_set_f32_zero_hi(c, 0u, s8);
                    t36_v_set_f32_zero_hi(c, 1u, s9);
                    t36_call(c, 0x02af57b0ull, 0x02b1d2a8ull);
                    m_st32(m, sp32 + 0x2cu, w24 + 1u);
                }
                c->x[0] = (uint64_t)x23;
                c->x[1] = 1ull;
                t36_call(c, 0x02af5b10ull, 0x02b1d2bcull);
            }
        }
    }

    // Final dynamic light list apply
    uint32_t env  = m_ldp32(m, x19 + 0x458u);
    uint32_t x25  = m_ldp32(m, 0x0431aab0u);
    int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x25));
    uint32_t p20  = m_ldp32(m, env + 0x20u);
    uint32_t cap  = m_ld32(m, env + 0x18u);
    uint32_t rng  = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
    uint32_t dyn  = m_ldp32(m, x20 + 0x340u);
    uint32_t x21p = m_ldp32(m, x19 + 0x440u);
    uint32_t rcnt = (uint32_t)m_ld16(m, rng + 2u);
    uint32_t x22l = 0u;
    if (rcnt != 0u) {
        uint32_t last_idx = rcnt + (uint32_t)m_ld16(m, rng) - 1u;
        x22l = m_ldp32(m, m_ldp32(m, env + 0x30u) + (last_idx << 3));
    }
    uint32_t x4_l = t36_rtti_cast48(c, x22l, 0x0431aaf0u, 0x0431ab00u, 0x0431aaf8u,
                                    0x02b1d388ull, 0x02b1d3b0ull, 0x02b1d370ull);

    c->x[0] = (uint64_t)dyn;
    c->x[1] = (uint64_t)(sp32 + 0x28u);
    c->x[2] = (uint64_t)(sp32 + 0x24u);
    c->x[3] = (uint64_t)x21p;
    c->x[4] = (uint64_t)x4_l;
    t36_call_self(c, hle_game_02b3f3d0, 0x02b3f3d0ull, 0x02b1d3d4ull);

    uint32_t cb_o = x19 + 0x680u;
    c->x[0] = (uint64_t)cb_o;
    t36_call(c, m_ld64(m, m_ldp32(m, cb_o) + 0x10u), 0x02b1d3e8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st64(m, sp32 + 0x08u, (uint64_t)(sp32 + 0x28u));
        m_st64(m, sp32 + 0x10u, (uint64_t)(sp32 + 0x24u));
        m_st64(m, sp32 + 0x18u, (uint64_t)(sp32 + 0x2cu));
        c->x[0] = (uint64_t)cb_o;
        c->x[1] = (uint64_t)(sp32 + 0x08u);
        t36_call(c, m_ld64(m, m_ldp32(m, cb_o)), 0x02b1d40cull);
    }

    uint32_t o440 = m_ldp32(m, x19 + 0x440u);
    uint32_t c0 = m_ldp32(m, o440 + 0x28u);
    c->x[0] = (uint64_t)c0;
    c->x[1] = (uint64_t)m_ld32(m, sp32 + 0x28u);
    t36_call(c, m_ld64(m, m_ldp32(m, c0) + 0x68u), 0x02b1d424ull);

    o440 = m_ldp32(m, x19 + 0x440u);
    uint32_t c1 = m_ldp32(m, o440 + 0x30u);
    c->x[0] = (uint64_t)c1;
    c->x[1] = (uint64_t)m_ld32(m, sp32 + 0x24u);
    t36_call(c, m_ld64(m, m_ldp32(m, c1) + 0x68u), 0x02b1d43cull);

    o440 = m_ldp32(m, x19 + 0x440u);
    uint32_t c2 = m_ldp32(m, o440 + 0x38u);
    c->x[0] = (uint64_t)c2;
    c->x[1] = (uint64_t)m_ld32(m, sp32 + 0x2cu);
    t36_call(c, m_ld64(m, m_ldp32(m, c2) + 0x68u), 0x02b1d454ull);

    o440 = m_ldp32(m, x19 + 0x440u);
    uint8_t  b950 = m_ld8(m, m_ldp32(m, x19 + 8u) + 0x950u);
    uint32_t fl8  = m_ld32(m, o440 + 8u);
    m_st32(m, o440 + 8u, (b950 != 0u) ? (fl8 | 0x100u) : (fl8 & 0xfffffeffu));

    c->x[0] = (uint64_t)o440;
    t36_call(c, 0x02a2e9c0ull, 0x02b1d480ull);
    c->sp = saved_sp;
}

// 0x02a2eda0 (201 insns): agl::lght::LightPrePass::updateViewUBO
ACNH_HOT void hle_game_02a2eda0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    int32_t  w19 = (int32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    uint32_t cap = m_ld32(m, x21 + 0x18u);
    uint32_t arr = m_ldp32(m, x21 + 0x20u);
    uint32_t x20 = (cap > (uint32_t)w19) ? (arr + (uint32_t)(w19 * 0x9b8)) : arr;
    uint32_t x22 = x20 + 0x238u;

    // 6 UBO writes: each calls vtable[+0x20](x22) twice then 0x029daa30
    static const struct { uint32_t mem; uint32_t elem; uint32_t cnt; uint32_t src_off; } k_w[3] = {
        { 0u, 0u, 4u, 0x958u },
        { 1u, 0u, 3u, 0x000u },
        { 2u, 0u, 3u, 0x030u },
    };
    for (int i = 0; i < 3; i++) {
        uint64_t dst = m_ld64(m, x20 + 0x248u);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2edf4ull);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2ee04ull);
        c->x[0] = (uint64_t)x22;
        c->x[1] = dst;
        c->x[2] = (uint64_t)k_w[i].mem;
        c->x[3] = (uint64_t)(x20 + k_w[i].src_off);
        c->x[4] = (uint64_t)k_w[i].elem;
        c->x[5] = (uint64_t)k_w[i].cnt;
        t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02a2ee20ull);
    }

    // Write 4: member 3, elem 0, cnt 1
    m_st32(m, sp32 + 0x08u, m_ld32(m, x20 + 0x0e0u));
    m_st32(m, sp32 + 0x0cu, m_ld32(m, x20 + 0x9a4u));
    m_st32(m, sp32 + 0x10u, m_ld32(m, x20 + 0x9a8u));
    m_st32(m, sp32 + 0x14u, m_ld32(m, x20 + 0x9a0u));
    {
        uint64_t dst = m_ld64(m, x20 + 0x248u);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2eed0ull);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2eee0ull);
        c->x[0] = (uint64_t)x22;
        c->x[1] = dst;
        c->x[2] = 3ull;
        c->x[3] = (uint64_t)(sp32 + 8u);
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02a2eefcull);
    }

    // Write 5: member 3, elem 1, cnt 1
    {
        float prod = m_ldf32(m, x20 + 0x9b0u) * m_ldf32(m, x20 + 0x0f4u);
        m_st32(m,  sp32 + 0x08u, m_ld32(m, x20 + 0x9acu));
        m_stf32(m, sp32 + 0x0cu, prod);
        m_st32(m,  sp32 + 0x10u, m_ld32(m, x20 + 0x998u));
        m_st32(m,  sp32 + 0x14u, m_ld32(m, x20 + 0x99cu));
        uint64_t dst = m_ld64(m, x20 + 0x248u);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2ef34ull);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2ef44ull);
        c->x[0] = (uint64_t)x22;
        c->x[1] = dst;
        c->x[2] = 3ull;
        c->x[3] = (uint64_t)(sp32 + 8u);
        c->x[4] = 1ull;
        c->x[5] = 1ull;
        t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02a2ef60ull);
    }

    // Write 6: member 3, elem 2, cnt 1
    {
        float s0 = m_ldf32(m, x21 + 0x50u);
        float inv = (s0 > 0.0f) ? (1.0f / s0) : 0.0f;
        m_stf32(m, sp32 + 0x08u, inv);
        m_st64(m,  sp32 + 0x0cu, 0ull);
        m_st32(m,  sp32 + 0x14u, 0u);
        uint64_t dst = m_ld64(m, x20 + 0x248u);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2ef9cull);
        (void)t36_call_ubo_vfn20(c, x22, 0x02a2efacull);
        c->x[0] = (uint64_t)x22;
        c->x[1] = dst;
        c->x[2] = 3ull;
        c->x[3] = (uint64_t)(sp32 + 8u);
        c->x[4] = 2ull;
        c->x[5] = 1ull;
        t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02a2efc8ull);
    }

    // Flush UBO range via 0x029c3a70
    {
        uint32_t w23 = (uint32_t)m_ld16(m, x20 + 0x272u) * (uint32_t)m_ld8(m, x20 + 0x271u);
        uint32_t w24 = m_ld32(m, x20 + 0x268u);
        w24 = w24 + t36_call_ubo_vfn20(c, x22, 0x02a2efe8ull) - 1u;
        uint32_t aligned = w24 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, x22, 0x02a2f000ull));
        uint32_t off = m_ld32(m, x20 + 0x250u) + w23 * aligned;
        m_st32(m, sp32 + 0x08u, off);
        m_st32(m, sp32 + 0x0cu, m_ld32(m, x20 + 0x254u));
        m_st64(m, sp32 + 0x10u, m_ld64(m, x20 + 0x258u));
        m_st64(m, sp32 + 0x18u, m_ld64(m, x20 + 0x260u));
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[1] = (uint64_t)m_ld32(m, x20 + 0x268u);
        t36_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x02a2f030ull);
    }

    // 3 fixed sub-objects + dynamic array at [x21+0x48]
    static const uint32_t k_sub[3] = { 0x28u, 0x30u, 0x38u };
    for (int i = 0; i < 3; i++) {
        uint32_t obj = m_ldp32(m, x21 + k_sub[i]);
        c->x[0] = (uint64_t)obj;
        c->x[1] = (uint64_t)(uint32_t)w19;
        c->x[2] = (uint64_t)x20;
        t36_call(c, m_ld64(m, m_ldp32(m, obj) + 0x38u), 0x02a2f048ull);
    }
    uint32_t n_ext = m_ld32(m, x21 + 0x40u);
    if (n_ext != 0u) {
        uint32_t ext_arr = m_ldp32(m, x21 + 0x48u);
        for (uint32_t i = 0u; i < n_ext; i++) {
            uint32_t obj = m_ldp32(m, ext_arr + (i << 3));
            if (obj != 0u) {
                c->x[0] = (uint64_t)obj;
                c->x[1] = (uint64_t)(uint32_t)w19;
                c->x[2] = (uint64_t)x20;
                t36_call(c, m_ld64(m, m_ldp32(m, obj) + 0x38u), 0x02a2f0a0ull);
            }
        }
    }
    c->sp = saved_sp;
}

// 0x02b1d5f0 (251 insns): ModelSceneLight::calcViewLight
ACNH_HOT void hle_game_02b1d5f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    float s9 = m_ldf32(m, 0x039d5d64u); // 1024.0f
    float s8 = 4.0f;
    uint32_t p418 = m_ldp32(m, x20 + 0x418u);
    if (p418 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x530u) != 0u) {
        s9 = m_ldf32(m, p418 + 0x8b8u);
        s8 = m_ldf32(m, p418 + 0x8bcu);
    }

    uint32_t p448 = m_ldp32(m, x20 + 0x448u);
    if (p448 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x470u) != 0u) {
        c->x[0] = (uint64_t)p448;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        c->x[2] = (uint64_t)((m_ld8(m, x19 + 0x3c8u) >> 2) & 1u);
        c->x[3] = m_ld64(m, x19 + 0x18u);
        t36_call(c, 0x02a536c0ull, 0x02b1d668ull);
    }

    uint32_t p440 = m_ldp32(m, x20 + 0x440u);
    if (p440 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x5d0u) != 0u) {
        c->x[0] = (uint64_t)p440;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        t36_call_self(c, hle_game_02a2eda0, 0x02a2eda0ull, 0x02b1d684ull);
    }

    float    s10 = 1.0f;
    float    s11 = 1.0f;
    uint32_t w24 = 0u, w21 = 0xbf800000u, w23 = 0u;
    uint32_t w9  = 0u, w22 = 0xbf800000u, w8_z = 0u;

    int32_t idx0 = (int32_t)m_ld32(m, x20 + 0x560u);
    if (idx0 >= 0) {
        uint32_t env  = m_ldp32(m, x20 + 0x458u);
        int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, m_ldp32(m, 0x042e8520u)));
        uint32_t p20  = m_ldp32(m, env + 0x20u);
        uint32_t cap  = m_ld32(m, env + 0x18u);
        uint32_t rng  = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
        uint32_t obj  = 0u;
        if (idx0 < (int32_t)m_ld16(m, rng + 2u)) {
            int32_t ii = idx0 + (int32_t)m_ld16(m, rng);
            obj = m_ldp32(m, m_ldp32(m, env + 0x30u) + (uint32_t)((int64_t)ii << 3));
        }
        uint32_t x25 = t36_rtti_cast48(c, obj, 0x042e8528u, 0x042e8530u, 0x042e7dd8u,
                                       0x02b1d758ull, 0x02b1d780ull, 0x02b1d740ull);
        if (x25 != 0u) {
            uint32_t v_i  = (uint32_t)m_ld8(m, x19 + 8u);
            uint32_t dcap = m_ld32(m, x25 + 0x200u);
            uint32_t darr = m_ldp32(m, x25 + 0x208u);
            uint32_t dv   = (dcap > v_i) ? (darr + v_i * 0x0cu) : darr;
            float nx, ny, nz;
            if (t36_normalize_vec3(c, m_ldf32(m, dv), m_ldf32(m, dv + 4u), m_ldf32(m, dv + 8u),
                                   0x02b1d86cull, &nx, &ny, &nz)) {
                w24 = t36_f32_to_u32(nx);
                w21 = t36_f32_to_u32(ny);
                w23 = t36_f32_to_u32(nz);
            }
            s11 = m_ldf32(m, x25 + 0x1a0u);
        }
    }

    int32_t idx1 = (int32_t)m_ld32(m, x20 + 0x5e0u);
    if (idx1 >= 0) {
        uint32_t env = m_ldp32(m, x20 + 0x460u);
        if (env != 0u) {
            int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, m_ldp32(m, 0x042e8520u)));
            uint32_t p20  = m_ldp32(m, env + 0x20u);
            uint32_t cap  = m_ld32(m, env + 0x18u);
            uint32_t rng  = (cap > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
            uint32_t obj  = 0u;
            if (idx1 < (int32_t)m_ld16(m, rng + 2u)) {
                int32_t ii = idx1 + (int32_t)m_ld16(m, rng);
                obj = m_ldp32(m, m_ldp32(m, env + 0x30u) + (uint32_t)((int64_t)ii << 3));
            }
            uint32_t x20l = t36_rtti_cast48(c, obj, 0x042e8528u, 0x042e8530u, 0x042e7dd8u,
                                            0x02b1d9a8ull, 0x02b1d9d0ull, 0x02b1d8bcull);
            if (x20l != 0u) {
                uint32_t v_i  = (uint32_t)m_ld8(m, x19 + 8u);
                uint32_t dcap = m_ld32(m, x20l + 0x200u);
                uint32_t darr = m_ldp32(m, x20l + 0x208u);
                uint32_t dv   = (dcap > v_i) ? (darr + v_i * 0x0cu) : darr;
                float nx, ny, nz;
                if (t36_normalize_vec3(c, m_ldf32(m, dv), m_ldf32(m, dv + 4u), m_ldf32(m, dv + 8u),
                                       0x02b1d944ull, &nx, &ny, &nz)) {
                    w9   = t36_f32_to_u32(nx);
                    w22  = t36_f32_to_u32(ny);
                    w8_z = t36_f32_to_u32(nz);
                }
                s10 = m_ldf32(m, x20l + 0x1a0u);
            }
        }
    }

    m_stf32(m, x19 + 0x398u, s9);
    m_stf32(m, x19 + 0x39cu, s8);
    m_st32(m,  x19 + 0x3a0u, w24);
    m_st32(m,  x19 + 0x3a4u, w21);
    m_st32(m,  x19 + 0x3a8u, w23);
    m_stf32(m, x19 + 0x3acu, s11);
    m_st32(m,  x19 + 0x3b0u, w9);
    m_st32(m,  x19 + 0x3b4u, w22);
    m_st32(m,  x19 + 0x3b8u, w8_z);
    m_stf32(m, x19 + 0x3bcu, s10);

    c->x[0] = (uint64_t)x19;
    t36_tailcall(c, 0x02ae0d10ull);
}

// 0x02b25290 (435 insns): ModelSceneShadow::setupClipPlanes_
ACNH_HOT void hle_game_02b25290(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t x5  = c->x[5];
    uint64_t x6  = c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)x19;
    c->x[1] = x5;
    c->x[2] = x6;
    t36_call(c, 0x02aa1380ull, 0x02b252c0ull);

    static const uint32_t k_off[4] = { 0x1700u, 0x1728u, 0x1750u, 0x1778u };
    static const uint64_t k_lrs[4] = { 0x02b25578ull, 0x02b2558cull, 0x02b255a0ull, 0x02b255b4ull };
    static const uint64_t k_lrc[4] = { 0x02b2535cull, 0x02b253dcull, 0x02b2545cull, 0x02b254dcull };
    for (int k = 0; k < 4; k++) {
        uint32_t p8 = m_ldp32(m, x20 + 8u);
        if ((m_ld32(m, p8 + 0x16c0u) & (1u << k)) != 0u) {
            uint32_t o   = k_off[k];
            float    px  = m_ldf32(m, p8 + o + 0u);
            float    py  = m_ldf32(m, p8 + o + 4u);
            float    pz  = m_ldf32(m, p8 + o + 8u);
            uint32_t w21 = m_ld32(m, p8 + o + 0x0cu);
            m_stf32(m, sp32 + 0u, px);
            m_stf32(m, sp32 + 4u, py);
            m_stf32(m, sp32 + 8u, pz);
            float nx, ny, nz;
            if (t36_normalize_vec3(c, px, py, pz, k_lrs[k], &nx, &ny, &nz)) {
                m_stf32(m, sp32 + 0u, nx);
                m_stf32(m, sp32 + 4u, ny);
                m_stf32(m, sp32 + 8u, nz);
            }
            m_st32(m, sp32 + 0x0cu, w21);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)sp32;
            t36_call(c, 0x02aa23d0ull, k_lrc[k]);
        }
    }

    int32_t n_ext = (int32_t)m_ld32(m, x20 + 0x1638u);
    if (n_ext > 0) {
        uint32_t off = 0u;
        for (uint32_t i = 0u; i < (uint32_t)n_ext; i++, off += 0x14u) {
            uint32_t cur_n = m_ld32(m, x20 + 0x1638u);
            uint32_t arr   = m_ldp32(m, x20 + 0x1640u);
            uint32_t elem  = (i < cur_n) ? (arr + off) : arr;
            if (m_ld8(m, elem + 0x10u) != 0u) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)elem;
                t36_call(c, 0x02aa23d0ull, 0x02b25524ull);
            }
        }
    }

    c->x[0] = (uint64_t)x19;
    t36_call(c, 0x02aa1310ull, 0x02b25534ull);

    uint8_t b1820 = m_ld8(m, m_ldp32(m, x20 + 8u) + 0x1820u);
    m_st32(m, x19 + 0x298u, (b1820 != 0u) ? 2u : 1u);

    c->x[0] = (uint64_t)x19;
    t36_call(c, 0x02aa2440ull, 0x02b25558ull);
    c->sp = saved_sp;
}

// 0x02b255c0 (231 insns): ModelSceneShadow::calcExtraShadowViews_
ACNH_HOT void hle_game_02b255c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t x26 = m_ldp32(m, x20 + 8u) + 0x1968u;
    int32_t  cnt = (int32_t)m_ld32(m, x20 + 0x1628u);
    if (cnt < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1e0ull);
    c->sp = (uint64_t)sp32;

    uint32_t v_idx   = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t v_bit   = 1u << v_idx;
    uint32_t mat34_p = sp32 + 0x110u; // x29 - 0xc0
    uint32_t mat44_p = sp32 + 0x0d0u; // sp + 0xd0
    uint32_t tmp_p   = sp32 + 0x010u; // sp + 0x10

    uint32_t off27 = 0u;
    for (uint32_t x28 = 0u; x28 < (uint32_t)cnt; x28++, off27 += 0x68u) {
        uint32_t cur_n = m_ld32(m, x20 + 0x1628u);
        uint32_t arr   = m_ldp32(m, x20 + 0x1630u);
        uint32_t x25   = (x28 < cur_n) ? (arr + off27) : arr;
        uint32_t x22   = m_ldp32(m, x25 + 0x30u);
        if (x22 == 0u) continue;
        if ((int32_t)(m_ld32(m, x22 + 0x1a0u) & v_bit) < 1) continue;

        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)mat34_p;
        t36_call(c, 0x02af57e0ull, 0x02b2568cull);

        if (m_ld8(m, x25 + 0x38u) != 0u) {
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x48u));
            t36_call(c, 0x0320e580ull, 0x02b2569cull);
            float s8 = t36_v_get_f32(c, 0u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x4cu));
            t36_call(c, 0x0320e580ull, 0x02b256a8ull);
            float s9 = t36_v_get_f32(c, 0u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x50u));
            t36_call(c, 0x0320e580ull, 0x02b256b4ull);
            float s10 = t36_v_get_f32(c, 0u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x48u));
            t36_call(c, 0x0320e590ull, 0x02b256c0ull);
            float s11 = t36_v_get_f32(c, 0u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x4cu));
            t36_call(c, 0x0320e590ull, 0x02b256ccull);
            float s12 = t36_v_get_f32(c, 0u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x50u));
            t36_call(c, 0x0320e590ull, 0x02b256d8ull);
            float s0c = t36_v_get_f32(c, 0u);

            float q7[4], q20[4], q19[4];
            for (int k = 0; k < 4; k++) {
                q7[k]  = m_ldf32(m, mat34_p + 0x00u + (uint32_t)(k << 2));
                q20[k] = m_ldf32(m, mat34_p + 0x10u + (uint32_t)(k << 2));
                q19[k] = m_ldf32(m, mat34_p + 0x20u + (uint32_t)(k << 2));
            }
            float s1  = s8 * s9;
            float s2  = s10 * s11;
            float s3  = s10 * s12;
            float s16 = s11 * s0c;
            float s17 = s12 * s0c;
            float s18 = s8 * s0c;
            float s0  = s1 * s0c;
            float s4  = -s9;
            float s5  = s8 * s12;
            float s1b = s1 * s10;
            float s21 = s9 * s16;
            float s17b = s8 * s10;
            s0  = s0 - s2;
            float s2b = (s9 * s2) - s18;
            s1b = s1b + s16;
            float s5b = s17b + s21;
            float s6  = s11 * s12;

            float tx = m_ldf32(m, x25 + 0x3cu);
            float ty = m_ldf32(m, x25 + 0x40u);
            float tz = m_ldf32(m, x25 + 0x44u);
            for (int k = 0; k < 4; k++) {
                float v7 = fmaf(q19[k], s5b, fmaf(q20[k], s0,  q7[k] * s17));
                float v3 = fmaf(q19[k], s2b, fmaf(q20[k], s1b, q7[k] * s3));
                float v4 = fmaf(q19[k], s6,  fmaf(q20[k], s5,  q7[k] * s4));
                m_stf32(m, mat34_p + 0x00u + (uint32_t)(k << 2), ((k == 3) ? tx : 0.0f) + v7);
                m_stf32(m, mat34_p + 0x10u + (uint32_t)(k << 2), ((k == 3) ? ty : 0.0f) + v3);
                m_stf32(m, mat34_p + 0x20u + (uint32_t)(k << 2), ((k == 3) ? tz : 0.0f) + v4);
            }
        }

        if (m_ld8(m, x25 + 0x54u) != 0u) {
            c->x[0] = (uint64_t)tmp_p;
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x58u));
            t36_v_set_f32_zero_hi(c, 1u, m_ldf32(m, x25 + 0x5cu));
            t36_v_set_f32_zero_hi(c, 3u, m_ldf32(m, x25 + 0x60u));
            t36_v_set_f32_zero_hi(c, 2u, m_ldf32(m, x25 + 0x64u));
            t36_call(c, 0x029a7220ull, 0x02b2579cull);
            c->x[0] = (uint64_t)tmp_p;
            t36_call_weak(c, hle_game_029a6c70, 0x029a6c70ull, 0x02b257a4ull);
            uint32_t mp = (uint32_t)c->x[0];
            for (uint32_t o = 0u; o < 0x40u; o += 8u) {
                m_st64(m, mat44_p + o, m_ld64(m, mp + o));
            }
            c->x[0] = (uint64_t)tmp_p;
            t36_call(c, 0x029a6c50ull, 0x02b257ccull);
        } else {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)mat44_p;
            t36_call(c, 0x02af59b0ull, 0x02b257dcull);
        }

        uint32_t ds_cap = m_ld32(m, x25);
        uint32_t ds_arr = m_ldp32(m, x25 + 8u);
        uint32_t x23    = (ds_cap > v_idx) ? (ds_arr + v_idx * 0x1010u) : ds_arr;

        m_st8(m, x23 + 0xf68u, 0u);
        c->x[0] = (uint64_t)(x23 + 0xf6cu);
        c->x[1] = (uint64_t)mat34_p;
        c->x[2] = (uint64_t)mat44_p;
        t36_call(c, 0x02aa2830ull, 0x02b25808ull);

        m_st8(m, x23 + 0x278u, m_ld8(m, x22 + 0x180u));
        m_st32(m, m_ldp32(m, x23 + 0x378u) + 0x68u, (uint32_t)m_ld8(m, x26 + 0x18u) << 1);
        m_st32(m, m_ldp32(m, x23 + 0x318u), m_ld32(m, x26 + 0x58u));
        int32_t c_idx = (int32_t)m_ld32(m, x23 + 0x238u);
        m_st32(m, m_ldp32(m, x23 + 0x318u) + (uint32_t)(c_idx << 2), m_ld32(m, x26 + 0xd8u));

        uint32_t cam_src = m_ldp32(m, x19 + 0x3d0u);
        uint64_t cam_res;
        if ((m_ld8(m, x20 + 0x43cu) & 8u) != 0u) {
            uint64_t p78 = m_ld64(m, cam_src + 0x78u);
            cam_res = (p78 != 0ull) ? p78 : m_ld64(m, 0x0431a0c0u);
        } else {
            c->x[0] = (uint64_t)cam_src;
            t36_call_weak(c, hle_game_02a25050, 0x02a25050ull, 0x02b2584cull);
            cam_res = c->x[0];
        }

        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x23;
        c->x[4] = 0ull;
        c->x[5] = cam_res + 8ull;
        c->x[6] = m_ld64(m, x19 + 0x18u) + 0xc0ull;
        t36_call_self(c, hle_game_02b25290, 0x02b25290ull, 0x02b25880ull);

        uint32_t c_cap = m_ld32(m, x25 + 0x10u);
        uint32_t c_arr = m_ldp32(m, x25 + 0x18u);
        uint32_t c_obj = (c_cap > v_idx) ? (c_arr + v_idx * 0x68u) : c_arr;
        uint32_t x24   = c_obj + 8u;
        uint32_t c378  = m_ldp32(m, x23 + 0x378u);
        for (uint32_t o = 0u; o < 0x30u; o += 8u) {
            m_st64(m, c_obj + 0x38u + o, m_ld64(m, c378 + 0x270u + o));
        }
        c->x[0] = (uint64_t)c_obj;
        c->x[1] = (uint64_t)x24;
        t36_call(c, m_ld64(m, m_ldp32(m, c_obj) + 0x20u), 0x02b258c8ull);

        uint32_t p_cap = m_ld32(m, x25 + 0x20u);
        uint32_t p_arr = m_ldp32(m, x25 + 0x28u);
        uint32_t p_obj = (p_cap > v_idx) ? (p_arr + v_idx * 0xf8u) : p_arr;
        c->x[0] = (uint64_t)p_obj;
        c->x[1] = (uint64_t)(m_ldp32(m, x23 + 0x378u) + 0x2a0u);
        c->x[2] = 0ull;
        t36_call(c, 0x029a7de0ull, 0x02b258f4ull);

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x28 + 0x0au);
        c->x[2] = (uint64_t)x24;
        c->x[3] = (uint64_t)p_obj;
        c->x[4] = (uint64_t)x24;
        t36_call_weak(c, hle_game_02ade860, 0x02ade860ull, 0x02b2590cull);

        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)v_idx;
        c->x[2] = m_ld64(m, x23 + 0x550u);
        c->x[3] = (uint64_t)(m_ldp32(m, x23 + 0x378u) + 0x2e0u);
        t36_call(c, 0x02af5ab0ull, 0x02b25924ull);
    }

    c->sp = saved_sp;
}

// 0x02b25a10 (360 insns): ModelSceneShadow::calcViewShadowUBO
// NOTE: Writes main-view shadow sampling UBO matrices needed on EVERY frame when camera moves;
// NEVER skipped even when directional shadow pass is skipped!
ACNH_HOT void hle_game_02b25a10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xf0ull);
    c->sp = (uint64_t)sp32;

    uint32_t w22 = (uint32_t)m_ld8(m, x19 + 8u);
    uint64_t mtx_p = 0x041b3ff8ull;
    if ((m_ld8(m, x20 + 0x43cu) & 1u) != 0u &&
        m_ld8(m, m_ldp32(m, x20 + 8u) + 0x510u) != 0u) {
        if (!(m_ldf32(m, x20 + 0x1340u) > m_ldf32(m, x20 + 0x134cu)) &&
            !(m_ldf32(m, x20 + 0x1344u) > m_ldf32(m, x20 + 0x1350u)) &&
            !(m_ldf32(m, x20 + 0x1348u) > m_ldf32(m, x20 + 0x1354u))) {
            mtx_p = (uint64_t)(x20 + 0x1060u);
        }
    }
    c->x[0] = (uint64_t)x19;
    c->x[1] = mtx_p;
    t36_call(c, 0x02ae0b00ull, 0x02b25a94ull);

    int32_t n_ext = (int32_t)m_ld32(m, x20 + 0x1628u);
    if (n_ext >= 1) {
        uint32_t x27   = m_ldp32(m, 0x0431aab0u);
        uint32_t v_bit = 1u << w22;
        uint32_t off23 = 0u;
        for (uint32_t x24 = 0u; x24 < (uint32_t)n_ext; x24++, off23 += 0x68u) {
            uint32_t cur_n = m_ld32(m, x20 + 0x1628u);
            uint32_t arr   = m_ldp32(m, x20 + 0x1630u);
            uint32_t x28   = (x24 < cur_n) ? (arr + off23) : arr;
            uint32_t x21   = m_ldp32(m, x28 + 0x30u);
            if (x21 == 0u) continue;
            if ((int32_t)(m_ld32(m, x21 + 0x1a0u) & v_bit) < 1) continue;
            c->x[0] = (uint64_t)x21;
            t36_call(c, m_ld64(m, m_ldp32(m, x21) + 0xb0u), 0x02b25b04ull);
            int32_t want = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x27));
            if ((int32_t)(uint32_t)c->x[0] != want) continue;
            uint32_t h1 = (uint32_t)m_ld16(m, x21 + 0xb0u);
            if (h1 > 0x0du) continue;
            uint32_t dcap = m_ld32(m, x28);
            uint32_t darr = m_ldp32(m, x28 + 8u);
            uint32_t ds   = (dcap > w22) ? (darr + w22 * 0x1010u) : darr;
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)h1;
            c->x[2] = (uint64_t)(m_ldp32(m, ds + 0x378u) + 0x2e0u);
            t36_call(c, 0x02ae0b70ull, 0x02b25b48ull);
        }
    }

    uint32_t sp_bias = sp32 + 0x88u; // x29 - 0x58
    m_st64(m, sp_bias, 0ull);
    m_st64(m, sp32 + 0x70u, m_ld64(m, 0x039d5a70u));
    m_st64(m, sp32 + 0x78u, m_ld64(m, 0x039d5a78u));

    uint32_t p8 = m_ldp32(m, x20 + 8u);
    int has_casc = (m_ld8(m, p8 + 0xa10u) != 0u &&
                    m_ld8(m, p8 + 0x4d0u) != 0u &&
                    m_ld8(m, p8 + 0x1660u) == 0u &&
                    (m_ld32(m, x20 + 0x550u) & (1u << w22)) != 0u);
    if (!has_casc) {
        for (uint32_t ci = 0u; ci < 4u; ci++) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)ci;
            c->x[2] = 0x041b3ff8ull;
            t36_call(c, 0x02ae0a80ull, 0x02b25b9cull);
        }
        float fmax = m_ldf32(m, 0x039d60c8u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)sp_bias;
        t36_v_set_f32_zero_hi(c, 0u, 0.0f);
        t36_v_set_f32_zero_hi(c, 1u, fmax);
        t36_v_set_f32_zero_hi(c, 2u, fmax);
        t36_v_set_f32_zero_hi(c, 3u, fmax);
        t36_call(c, 0x02ae09b0ull, 0x02b25becull);
    } else {
        uint32_t dcap = m_ld32(m, x20 + 0x478u);
        uint32_t darr = m_ldp32(m, x20 + 0x480u);
        uint32_t x23  = (dcap > w22) ? (darr + w22 * 0x1010u) : darr;
        float    s1_c = m_ldf32(m, p8 + 0x17a0u);
        m_stf32(m, sp_bias + 0u, s1_c / (float)(int32_t)m_ld32(m, x23 + 0x3e8u));
        m_stf32(m, sp_bias + 4u, s1_c / (float)(int32_t)m_ld32(m, x23 + 0x408u));

        float    s8_off = ((m_ld8(m, x20 + 0x558u) & 1u) != 0u) ? m_ldf32(m, x20 + 0x55cu) : 0.0f;
        uint32_t x24    = m_ldp32(m, x19 + 0x18u);
        int64_t  n_casc = (int64_t)(int32_t)m_ld32(m, x23 + 0x238u);

        for (uint32_t ci = 0u; ci < 4u; ci++) {
            if ((int64_t)ci >= n_casc) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)ci;
                c->x[2] = 0x041b3ff8ull;
                t36_call(c, 0x02ae0a80ull, 0x02b25f38ull);
            } else {
                uint32_t c_cap = m_ld32(m, x23 + 0x370u);
                uint32_t c_arr = m_ldp32(m, x23 + 0x378u);
                uint32_t ce    = (ci < c_cap) ? (c_arr + ci * 0x5d0u) : c_arr;
                if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x1840u) != 0u) {
                    t36_mul_mat44_mat34_fma(m, ce + 0x2e0u, x24 + 0x30u, m, sp32);
                } else {
                    for (uint32_t o = 0u; o < 0x40u; o += 8u) {
                        m_st64(m, sp32 + o, m_ld64(m, ce + 0x2e0u + o));
                    }
                }
                float dist = m_ldf32(m, m_ldp32(m, x23 + 0x318u) + ((ci + 1u) << 2)) - s8_off;
                m_stf32(m, sp32 + 0x70u + (ci << 2), dist);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)ci;
                c->x[2] = (uint64_t)sp32;
                t36_call(c, 0x02ae0a80ull, 0x02b25f88ull);
            }
        }
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)sp_bias;
        t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, sp32 + 0x70u));
        t36_v_set_f32_zero_hi(c, 1u, m_ldf32(m, sp32 + 0x74u));
        t36_v_set_f32_zero_hi(c, 2u, m_ldf32(m, sp32 + 0x78u));
        t36_v_set_f32_zero_hi(c, 3u, m_ldf32(m, sp32 + 0x7cu));
        t36_call(c, 0x02ae09b0ull, 0x02b25becull);
    }

    m_st64(m, sp32 + 0x68u, 0x3f8000003f800000ull);
    uint32_t n_vol = m_ld32(m, x20 + 0x1618u);
    float s0_out = 1.0f, s1_out = 1.0f;
    if (n_vol != 0u) {
        uint32_t v_arr = m_ldp32(m, x20 + 0x1620u);
        uint32_t dst_p = sp32;
        uint32_t flt_p = sp32 + 0x68u;
        for (uint32_t vi = 0u; vi < n_vol; vi++, dst_p += 0x30u, flt_p += 4u) {
            uint32_t elem = v_arr + vi * 0x7e8u;
            if (m_ld8(m, elem + 0x5a8u) == 0u) {
                for (uint32_t o = 0u; o < 0x10u; o += 8u) {
                    m_st64(m, dst_p + 0x00u + o, m_ld64(m, 0x039d5680u + o));
                    m_st64(m, dst_p + 0x10u + o, m_ld64(m, 0x039d59a0u + o));
                    m_st64(m, dst_p + 0x20u + o, m_ld64(m, 0x039d50f0u + o));
                }
            } else {
                float a = m_ldf32(m, elem + 0x4d8u);
                float ca = (a < 0.0f) ? 0.0f : ((a < 1.0f || a != a) ? a : 1.0f);
                float b = m_ldf32(m, elem + 0x59cu);
                float cb = (b < 0.0f) ? 0.0f : ((b < 1.0f || b != b) ? b : 1.0f);
                m_stf32(m, flt_p, ca * cb);

                if (m_ld8(m, m_ldp32(m, x20 + 8u) + 0x1b00u) != 0u) {
                    uint32_t b3cb = (uint32_t)m_ld8(m, x19 + 0x3cbu);
                    uint32_t vm   = m_ldp32(m, x19 + 0x18u) + b3cb * 0x410u;
                    float a0[4], a1[4], a2[4];
                    for (int k = 0; k < 4; k++) {
                        a0[k] = m_ldf32(m, vm + 0x30u + (uint32_t)(k << 2));
                        a1[k] = m_ldf32(m, vm + 0x40u + (uint32_t)(k << 2));
                        a2[k] = m_ldf32(m, vm + 0x50u + (uint32_t)(k << 2));
                    }
                    static const uint32_t k_ro[3] = { 0x550u, 0x560u, 0x580u };
                    for (int r = 0; r < 3; r++) {
                        uint32_t so = elem + k_ro[r];
                        float q0 = m_ldf32(m, so + 0x00u);
                        float q1 = m_ldf32(m, so + 0x04u);
                        float q2 = m_ldf32(m, so + 0x08u);
                        float q3 = m_ldf32(m, so + 0x0cu);
                        for (int k = 0; k < 4; k++) {
                            float acc = fmaf(a2[k], q2, fmaf(a1[k], q1, a0[k] * q0));
                            m_stf32(m, dst_p + (uint32_t)(r << 4) + (uint32_t)(k << 2),
                                    ((k == 3) ? q3 : 0.0f) + acc);
                        }
                    }
                } else {
                    static const uint32_t k_ro[3] = { 0x550u, 0x560u, 0x580u };
                    for (int r = 0; r < 3; r++) {
                        uint32_t so = elem + k_ro[r];
                        m_st64(m, dst_p + (uint32_t)(r << 4) + 0x0u, m_ld64(m, so + 0x0u));
                        m_st32(m, dst_p + (uint32_t)(r << 4) + 0x8u, m_ld32(m, so + 0x8u));
                        m_st32(m, dst_p + (uint32_t)(r << 4) + 0xcu, m_ld32(m, so + 0xcu));
                    }
                }
            }
        }
        s0_out = m_ldf32(m, sp32 + 0x68u);
        s1_out = m_ldf32(m, sp32 + 0x6cu);
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)sp32;
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    t36_v_set_f32_zero_hi(c, 0u, s0_out);
    t36_v_set_f32_zero_hi(c, 1u, s1_out);
    t36_call(c, 0x02ae0bf0ull, 0x02b25dc8ull);
    c->sp = saved_sp;
}

// 0x02b21260 (216 insns): ModelScenePostFx::calcViewPostFx
ACNH_HOT void hle_game_02b21260(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    uint32_t p8 = m_ldp32(m, x20 + 8u);
    if (m_ld8(m, p8 + 0x950u) != 0u) {
        uint32_t p2c0 = m_ldp32(m, x20 + 0x2c0u);
        if (p2c0 != 0u && (m_ld8(m, x20 + 0x280u) & 1u) == 0u) {
            uint32_t vi   = (uint32_t)m_ld8(m, x19 + 8u);
            uint32_t cap  = m_ld32(m, p2c0 + 8u);
            uint32_t arr  = m_ldp32(m, p2c0 + 0x10u);
            uint32_t elem = (cap > vi) ? (arr + vi * 0x118u) : arr;
            m_st64(m, elem + 0xf0u, 0ull);
            m_st64(m, elem + 0xe8u, 0ull);
            uint32_t def_p = m_ldp32(m, 0x042d1748u);
            m_st32(m, elem + 0xf8u, m_ld32(m, def_p));
            m_st32(m, elem + 0xfcu, m_ld32(m, def_p + 4u));
            p8 = m_ldp32(m, x20 + 8u);
        }
    }

    uint32_t vi = (uint32_t)m_ld8(m, x19 + 8u);
    uint32_t w8 = 0u;
    if (m_ld8(m, p8 + 0x8b0u) != 0u) {
        uint32_t p288 = m_ldp32(m, x20 + 0x288u);
        if (p288 != 0u && m_ld8(m, p288 + 0x7d8u) != 0u) {
            w8 = ((m_ld32(m, p288 + 8u) & (1u << vi)) != 0u) ? 1u : 0u;
        }
    }
    w8 &= w2;

    if (m_ld8(m, p8 + 0x950u) != 0u) {
        uint32_t p2c0 = m_ldp32(m, x20 + 0x2c0u);
        if (p2c0 != 0u && (m_ld8(m, x20 + 0x280u) & 1u) == 0u) {
            if (w8 != 0u) {
                uint32_t p288 = m_ldp32(m, x20 + 0x288u);
                uint32_t c5c0 = m_ld32(m, p288 + 0x5c0u);
                uint32_t a5c8 = m_ldp32(m, p288 + 0x5c8u);
                uint32_t src  = (c5c0 > vi) ? (a5c8 + vi * 0x838u) : a5c8;
                uint32_t c8   = m_ld32(m, p2c0 + 8u);
                uint32_t a10  = m_ldp32(m, p2c0 + 0x10u);
                uint32_t dst  = (c8 > vi) ? (a10 + vi * 0x118u) : a10;
                m_st64(m, dst + 0xf0u, (uint64_t)src);
            }
            uint32_t p2a8 = m_ldp32(m, x20 + 0x2a8u);
            if (p2a8 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x970u) != 0u &&
                m_ld8(m, p2a8 + 0x218u) != 0u && (m_ld8(m, p2a8 + 0x23f8u) & 0x10u) != 0u) {
                uint32_t vi2 = (uint32_t)m_ld8(m, x19 + 8u);
                uint32_t pc  = m_ldp32(m, x20 + 0x2c0u);
                uint32_t c8  = m_ld32(m, pc + 8u);
                uint32_t a10 = m_ldp32(m, pc + 0x10u);
                uint32_t dst = (c8 > vi2) ? (a10 + vi2 * 0x118u) : a10;
                m_st64(m, dst + 0xe8u, (uint64_t)(p2a8 + 0x22e8u));
                m_st32(m, dst + 0xf8u, m_ld32(m, p2a8 + 0x1a14u));
                m_st32(m, dst + 0xfcu, m_ld32(m, p2a8 + 0x1a18u));
            }
            uint32_t p2a0 = m_ldp32(m, x20 + 0x2a0u);
            if (p2a0 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x930u) != 0u &&
                m_ld8(m, p2a0 + 0x48u) != 0u) {
                uint32_t pc = m_ldp32(m, x20 + 0x2c0u);
                m_st32(m, pc + 0x48u, m_ld32(m, pc + 0x48u) | 0x10u);
                uint32_t vi2  = (uint32_t)m_ld8(m, x19 + 8u);
                uint32_t c180 = m_ld32(m, p2a0 + 0x180u);
                uint32_t a188 = m_ldp32(m, p2a0 + 0x188u);
                uint32_t s12  = (c180 > vi2) ? (a188 + vi2 * 0xdd0u) : a188;
                int32_t  i13  = (int32_t)m_ld32(m, s12 + 0xdc4u);
                uint32_t src  = s12 + (uint32_t)(i13 * 0x300) + 0x1c8u;
                uint32_t c8   = m_ld32(m, pc + 8u);
                uint32_t a10  = m_ldp32(m, pc + 0x10u);
                uint32_t dst  = (c8 > vi2) ? (a10 + vi2 * 0x118u) : a10;
                m_st64(m, dst + 0xe0u, (uint64_t)src);
            } else {
                uint32_t pc = m_ldp32(m, x20 + 0x2c0u);
                m_st32(m, pc + 0x48u, m_ld32(m, pc + 0x48u) & 0xffffffefu);
            }
        }
    }

    if (w8 != 0u) {
        uint32_t p288 = m_ldp32(m, x20 + 0x288u);
        uint32_t vi2  = (uint32_t)m_ld8(m, x19 + 8u);
        uint32_t c5c0 = m_ld32(m, p288 + 0x5c0u);
        uint32_t a5c8 = m_ldp32(m, p288 + 0x5c8u);
        uint32_t e288 = (c5c0 > vi2) ? (a5c8 + vi2 * 0x838u) : a5c8;
        m_st64(m, e288 + 0x7e8u, 0ull);

        uint32_t v18 = m_ldp32(m, x19 + 0x18u);
        c->x[0] = (uint64_t)p288;
        c->x[1] = (uint64_t)vi2;
        t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, v18 + 0x140u));
        t36_v_set_f32_zero_hi(c, 1u, m_ldf32(m, v18 + 0x144u));
        t36_call(c, 0x02a697a0ull, 0x02b214e8ull);

        uint32_t p2b0 = m_ldp32(m, x20 + 0x2b0u);
        uint32_t src_e = 0u;
        uint32_t vi3   = (uint32_t)m_ld8(m, x19 + 8u);
        if (p2b0 != 0u) {
            uint32_t c1a8 = m_ld32(m, p2b0 + 0x1a8u);
            uint32_t a1b0 = m_ldp32(m, p2b0 + 0x1b0u);
            src_e = ((c1a8 > vi3) ? (a1b0 + vi3 * 0x1420u) : a1b0) + 0x5e0u;
        } else {
            uint32_t p2b8 = m_ldp32(m, x20 + 0x2b8u);
            if (p2b8 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x8f0u) != 0u) {
                uint32_t c1e0 = m_ld32(m, p2b8 + 0x1e0u);
                uint32_t a1e8 = m_ldp32(m, p2b8 + 0x1e8u);
                src_e = ((c1e0 > vi3) ? (a1e8 + vi3 * 0x1708u) : a1e8) + 0xca8u;
            }
        }
        if (src_e != 0u) {
            uint32_t p288_2 = m_ldp32(m, x20 + 0x288u);
            uint32_t c2     = m_ld32(m, p288_2 + 0x5c0u);
            uint32_t a2     = m_ldp32(m, p288_2 + 0x5c8u);
            uint32_t dst2   = (c2 > vi3) ? (a2 + vi3 * 0x838u) : a2;
            m_st64(m, dst2 + 0x7e8u, (uint64_t)src_e);
        }
    }

    uint32_t p2b0 = m_ldp32(m, x20 + 0x2b0u);
    if (p2b0 != 0u) {
        c->x[0] = (uint64_t)p2b0;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        c->x[2] = m_ld64(m, x19 + 0x18u) + 0x60ull;
        t36_call(c, 0x02a988b0ull, 0x02b21548ull);
    }

    uint32_t p2b8 = m_ldp32(m, x20 + 0x2b8u);
    if (p2b8 != 0u && m_ld8(m, m_ldp32(m, x20 + 8u) + 0x8f0u) != 0u) {
        c->x[0] = (uint64_t)p2b8;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        c->x[2] = m_ld64(m, x19 + 0x18u) + 0x60ull;
        t36_tailcall(c, 0x02a95500ull);
    }
}

// 0x02b20fe0 (104 insns): ModelScenePostFx::calcPrePostFx
ACNH_HOT void hle_game_02b20fe0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp32;

    uint32_t p10 = m_ldp32(m, x19 + 8u);
    if (m_ld8(m, p10 + 0x950u) != 0u) {
        uint32_t p2c0 = m_ldp32(m, x19 + 0x2c0u);
        if (p2c0 != 0u && (m_ld8(m, x19 + 0x280u) & 1u) == 0u) {
            uint32_t w9 = 0u;
            uint32_t p2a8 = m_ldp32(m, x19 + 0x2a8u);
            if (p2a8 != 0u && m_ld8(m, p10 + 0x970u) != 0u && m_ld8(m, p2a8 + 0x218u) != 0u) {
                w9 = ((uint32_t)m_ld8(m, p2a8 + 0x23f8u) >> 4) & 1u;
            }
            uint32_t w10 = 0u;
            if (m_ld8(m, p10 + 0x8b0u) != 0u) {
                uint32_t p288 = m_ldp32(m, x19 + 0x288u);
                if (p288 != 0u && m_ld8(m, p288 + 0x7d8u) != 0u &&
                    m_ld32(m, p288 + 8u) != 0u &&
                    (m_ld32(m, p288 + 0x438u) - 1u) <= 1u) {
                    w10 = (uint32_t)m_ld8(m, x19 + 0x278u) & 1u;
                }
            }
            uint32_t fl = m_ld32(m, p2c0 + 0x48u);
            fl = (w9 != 0u) ? (fl | 2u) : (fl & 0xfffffffdu);
            m_st32(m, p2c0 + 0x48u, fl);

            p2c0 = m_ldp32(m, x19 + 0x2c0u);
            fl   = m_ld32(m, p2c0 + 0x48u);
            if ((w10 & 1u) != 0u) {
                m_st32(m, p2c0 + 0x48u, fl | 1u);
                uint32_t mode = m_ld32(m, m_ldp32(m, x19 + 0x288u) + 0x438u);
                m_st32(m, m_ldp32(m, x19 + 0x2c0u) + 0x1cu, (mode == 2u) ? 1u : 0u);
            } else {
                m_st32(m, p2c0 + 0x48u, fl & 0xfffffffeu);
            }

            p2c0 = m_ldp32(m, x19 + 0x2c0u);
            fl   = m_ld32(m, p2c0 + 0x48u);
            fl   = ((w2 & 1u) != 0u) ? (fl | 4u) : (fl & 0xfffffff3u);
            fl  &= 0xfffffff7u;
            m_st32(m, p2c0 + 0x48u, fl);

            c->x[0] = (uint64_t)p2c0;
            t36_call(c, 0x02a93a10ull, 0x02b21100ull);
        }
    }

    uint32_t p2b0 = m_ldp32(m, x19 + 0x2b0u);
    if (p2b0 != 0u) {
        m_st32(m, sp32 + 0x0cu, 0u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)(sp32 + 0x0cu);
        c->x[2] = (uint64_t)p2b0;
        t36_call(c, 0x02b1dcb0ull, 0x02b21118ull);

        p2b0 = m_ldp32(m, x19 + 0x2b0u);
        m_st32(m, p2b0 + 0x3e0u, m_ld32(m, sp32 + 0x0cu));
        c->x[0] = (uint64_t)p2b0;
        t36_call(c, 0x02a988a0ull, 0x02b2112cull);
    }

    uint32_t p2b8 = m_ldp32(m, x19 + 0x2b8u);
    if (p2b8 != 0u && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x8f0u) != 0u) {
        c->x[0] = (uint64_t)p2b8;
        t36_call(c, 0x02a954f0ull, 0x02b21144ull);
    }

    uint32_t p2a0 = m_ldp32(m, x19 + 0x2a0u);
    if (p2a0 != 0u && m_ld8(m, m_ldp32(m, x19 + 8u) + 0x930u) != 0u) {
        c->x[0] = (uint64_t)p2a0;
        t36_call(c, 0x02a9c170ull, 0x02b2115cull);
    }

    c->sp = saved_sp;
}

// 0x02b09500 (127 insns): ModelSceneMask::calcViewMask
ACNH_HOT void hle_game_02b09500(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint64_t x2  = c->x[2];

    uint32_t w8 = m_ld32(m, x19 + 0x10u);
    if ((w8 & 0x100u) == 0u) return;

    uint64_t x9  = m_ld64(m, x19 + 0x30u);
    uint32_t lo9 = (uint32_t)x9;
    uint32_t w10 = ((w8 & 0x202u) == 0u) ? ((lo9 & 0xffe7ffffu) | 0x80000u) : (lo9 | 0x180000u);
    w10 = ((w8 & 4u) == 0u) ? (w10 & 0xffdfffffu) : (w10 | 0x200000u);
    uint32_t flags = ((w8 & 1u) != 0u) ? w10 : (lo9 & 0xfff7ffffu);

    uint32_t mode = (uint32_t)m_ld8(m, x19 + 0x15u);
    uint32_t b14  = (uint32_t)m_ld8(m, x19 + 0x14u);
    uint32_t w3;
    switch (mode) {
    case 0u:
        w3 = 1u << (b14 & 31u);
        break;
    case 1u:
        w3 = (b14 <= 0x0fu) ? ((0xffffu << b14) & 0xffffu) : 0u;
        break;
    case 2u:
        w3 = (b14 >= 31u) ? 0xffffffffu : ((2u << b14) - 1u);
        break;
    case 3u:
        w3 = 0xffffu;
        break;
    default:
        w3 = 0u;
        break;
    }

    uint64_t x5 = (x2 == 0ull) ? m_ld64(m, 0x042d17b0u) : (x2 + 8ull);
    c->x[0] = x1;
    c->x[1] = (uint64_t)flags;
    c->x[2] = x9 >> 32;
    c->x[3] = (uint64_t)w3;
    c->x[4] = (uint64_t)m_ld32(m, x19 + 0x18u);
    c->x[5] = x5;
    t36_call(c, 0x02ae0e70ull, 0x02b096ecull);

    c->x[0] = m_ld64(m, x19 + 0xb8u);
    t36_tailcall(c, 0x02a781c0ull);
}

// 0x02a6cb50 (128 insns): agl::fx::OcclusionQuery::updateView
ACNH_HOT void hle_game_02a6cb50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    if ((m_ld8(m, x21) & 1u) == 0u) return;

    int32_t  w1 = (int32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint32_t x3 = (uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    uint32_t cap = m_ld32(m, x21 + 0x90u);
    uint32_t arr = m_ldp32(m, x21 + 0x98u);
    uint32_t x19 = (cap > (uint32_t)w1) ? (arr + (uint32_t)(w1 * 0xc8)) : arr;

    t36_mul_mat44_mat34_fma(m, x3, x2, m, x19);

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = (uint64_t)x2;
    t36_call_weak(c, hle_game_01058f00, 0x01058f00ull, 0x02a6cc1cull);

    m_st32(m, x19 + 0x40u, m_ld32(m, sp32 + 0x14u));
    m_st32(m, x19 + 0x44u, m_ld32(m, sp32 + 0x24u));
    m_st32(m, x19 + 0x48u, m_ld32(m, sp32 + 0x34u));

    uint32_t x20 = x19 + 0x50u;
    uint8_t  ba4 = m_ld8(m, x21 + 0xa4u);
    m_st8(m, x19 + 0x89u, ba4);
    uint32_t mul_idx = (uint32_t)m_ld16(m, x19 + 0x8au) * (uint32_t)ba4;
    uint32_t sz      = m_ld32(m, x19 + 0x80u);

    uint32_t w22 = sz + t36_call_ubo_vfn20(c, x20, 0x02a6cc58ull) - 1u;
    uint32_t aligned = w22 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, x20, 0x02a6cc70ull));
    uint32_t off21   = m_ld32(m, x19 + 0x68u) + mul_idx * aligned;

    uint64_t base_ptr = m_ld64(m, x19 + 0x70u);
    if (base_ptr != 0ull) {
        c->x[0] = base_ptr;
        t36_call(c, m_ld64(m, m_ldp32(m, 0x042e7060u)), 0x02a6cc98ull);
        base_ptr = c->x[0];
    }
    uint64_t dst_ptr = base_ptr + (uint64_t)off21;
    m_st64(m, x19 + 0x60u, dst_ptr);

    (void)t36_call_ubo_vfn20(c, x20, 0x02a6ccb0ull);
    (void)t36_call_ubo_vfn20(c, x20, 0x02a6ccc0ull);
    c->x[0] = (uint64_t)x20;
    c->x[1] = dst_ptr;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)x19;
    c->x[4] = 0ull;
    c->x[5] = 4ull;
    t36_call_weak(c, hle_game_029daa30, 0x029daa30ull, 0x02a6ccdcull);

    uint32_t mul2 = (uint32_t)m_ld16(m, x19 + 0x8au) * (uint32_t)m_ld8(m, x19 + 0x89u);
    uint32_t sz2  = m_ld32(m, x19 + 0x80u);
    uint32_t t2 = sz2 + t36_call_ubo_vfn20(c, x20, 0x02a6ccfcull) - 1u;
    uint32_t al2  = t2 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, x20, 0x02a6cd14ull));
    uint32_t off2 = m_ld32(m, x19 + 0x68u) + mul2 * al2;

    m_st32(m, sp32 + 0x38u, off2);
    m_st32(m, sp32 + 0x3cu, m_ld32(m, x19 + 0x6cu));
    m_st64(m, sp32 + 0x40u, m_ld64(m, x19 + 0x70u));
    m_st64(m, sp32 + 0x48u, m_ld64(m, x19 + 0x78u));
    c->x[0] = (uint64_t)(sp32 + 0x38u);
    c->x[1] = (uint64_t)m_ld32(m, x19 + 0x80u);
    t36_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x02a6cd3cull);

    c->sp = saved_sp;
}

// 0x02a6c9c0 (98 insns): agl::fx::OcclusionQuery::calc
ACNH_HOT void hle_game_02a6c9c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if ((m_ld8(m, x19) & 1u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp32;

    uint32_t x20 = x19 + 0x18u;
    uint8_t  flp = (uint8_t)(1u - (uint32_t)m_ld8(m, x20 + 0x8cu));
    m_st8(m, x20 + 0x8cu, flp);
    m_st8(m, x20 + 0x39u, flp);

    uint32_t mul_idx = (uint32_t)m_ld16(m, x20 + 0x3au) * (uint32_t)flp;
    uint32_t sz      = m_ld32(m, x20 + 0x30u);
    uint32_t w22 = sz + t36_call_ubo_vfn20(c, x20, 0x02a6ca20ull) - 1u;
    uint32_t aligned = w22 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, x20, 0x02a6ca38ull));
    uint32_t off21   = m_ld32(m, x20 + 0x18u) + mul_idx * aligned;

    uint64_t base_ptr = m_ld64(m, x20 + 0x20u);
    if (base_ptr != 0ull) {
        c->x[0] = base_ptr;
        t36_call(c, m_ld64(m, m_ldp32(m, 0x042e7060u)), 0x02a6ca60ull);
        base_ptr = c->x[0];
    }
    m_st64(m, x19 + 0x28u, base_ptr + (uint64_t)off21);

    uint32_t x22 = m_ldp32(m, x19 + 0x10u);
    int32_t  cnt = (int32_t)m_ld32(m, x19 + 8u);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t elem = m_ldp32(m, x22 + ((uint32_t)i << 3));
        c->x[0] = (uint64_t)elem;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)(uint32_t)i;
        t36_call(c, m_ld64(m, m_ldp32(m, elem) + 0x20u), 0x02a6caa0ull);

        uint32_t elem2 = m_ldp32(m, x22 + ((uint32_t)i << 3));
        uint32_t b8    = ((uint32_t)m_ld8(m, elem2 + 8u) + 1u) % 3u;
        m_st8(m, elem2 + 8u, (uint8_t)b8);

        uint32_t w25 = (uint32_t)m_ld16(m, x19 + 0x52u) * (uint32_t)m_ld8(m, x19 + 0x51u) + (uint32_t)i;
        uint32_t sz2 = m_ld32(m, x19 + 0x48u);
        uint32_t t2 = sz2 + t36_call_ubo_vfn20(c, x20, 0x02a6cae0ull) - 1u;
        uint32_t al2  = t2 & (uint32_t)(-(int32_t)t36_call_ubo_vfn20(c, x20, 0x02a6caf8ull));
        uint32_t off2 = m_ld32(m, x19 + 0x30u) + al2 * w25;

        m_st32(m, sp32 + 0x08u, off2);
        m_st32(m, sp32 + 0x0cu, m_ld32(m, x19 + 0x34u));
        m_st64(m, sp32 + 0x10u, m_ld64(m, x19 + 0x38u));
        m_st64(m, sp32 + 0x18u, m_ld64(m, x19 + 0x40u));
        c->x[0] = (uint64_t)(sp32 + 8u);
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x48u);
        t36_call_weak(c, hle_game_029c3a70, 0x029c3a70ull, 0x02a6cb20ull);
    }

    c->sp = saved_sp;
}

// 0x02af0340 (146 insns): ModelScene::buildViewRenderPassMask_
ACNH_HOT void hle_game_02af0340(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    uint32_t p118 = m_ldp32(m, x20 + 0x118u);
    uint32_t w21  = (m_ld8(m, p118 + 0x1080u) != 0u || (m_ld8(m, x1 + 0x402u) & 8u) != 0u) ? 1u : 0u;

    if (m_ld8(m, p118 + 0x590u) != 0u) {
        uint32_t fl400 = m_ld32(m, x1 + 0x400u);
        uint32_t s7    = fl400 >> 7;
        uint32_t s6    = fl400 >> 6;
        uint32_t w9    = w21 | (s7 & 2u) | (s6 & 0x10u) | (s7 & 4u) | (s7 & 0x20u);
        w21 = (m_ld8(m, p118 + 0x12e0u) != 0u) ? (w9 | 8u) : w9;

        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        t36_call(c, 0x02b1d4b0ull, 0x02af03d8ull);
        if ((c->x[0] & 1ull) != 0ull) {
            uint32_t addb;
            if ((m_ld8(m, x20 + 0x4b30u) & 1u) == 0u) {
                addb = 5u;
            } else if ((m_ld8(m, x20 + 0x55e8u) & 2u) != 0u &&
                       m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x1280u) == 0u) {
                addb = 0x21800u;
            } else {
                addb = 0x1804u;
            }
            w21 |= addb;
        }
        uint32_t f55ec = m_ld32(m, x20 + 0x55ecu);
        if ((f55ec & 1u) != 0u) w21 |= 0x3fu;
        if ((f55ec & 2u) != 0u) w21 &= 0xffffffc1u;
    }

    c->x[0] = (uint64_t)(x20 + 0x46f8u);
    t36_call(c, 0x02b1e950ull, 0x02af044cull);
    uint32_t w22 = w21 | ((uint32_t)c->x[0] & 1u);

    uint32_t x21  = x20 + 0x15f8u;
    uint32_t p1a2 = m_ldp32(m, x20 + 0x1a20u);
    if (p1a2 != 0u && m_ld8(m, m_ldp32(m, x20 + 0x1600u) + 0x830u) != 0u) {
        uint32_t w8 = m_ld32(m, p1a2 + 0x5d0u);
        if ((w8 & 1u) != 0u) {
            uint32_t w9 = ((w8 << 11) & 0x1000u) | w22;
            w22 = ((w8 & 6u) == 2u) ? (w9 | 0x800u) : (w9 | 1u);
        }
    }

    c->x[0] = (uint64_t)x21;
    t36_call(c, 0x02b24950ull, 0x02af049cull);
    if ((c->x[0] & 1ull) != 0ull) {
        if (m_ld32(m, m_ldp32(m, x20 + 0x1a28u) + 0x488u) == 1u) {
            w22 |= 0x1000u;
        }
    }

    c->x[0] = (uint64_t)(x20 + 0x2f30u);
    t36_call(c, 0x02b19180ull, 0x02af04c0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        if (m_ld32(m, m_ldp32(m, x20 + 0x31c0u) + 0x488u) == 1u) {
            w22 |= 0x1000u;
        }
    }

    c->x[0] = (uint64_t)x21;
    t36_call(c, 0x02b26a40ull, 0x02af04e0ull);
    uint32_t w8 = ((c->x[0] & 1ull) != 0ull) ? (w22 | 0x1800u) : w22;

    uint32_t p9 = m_ldp32(m, x20 + 0x118u);
    if (m_ld8(m, p9 + 0x1160u) != 0u) {
        w8 |= (m_ld8(m, p9 + 0x1180u) != 0u) ? 0x6800u : 0x2800u;
    }
    if ((m_ld8(m, x20 + 0x55eeu) & 2u) != 0u && m_ld8(m, p9 + 0x810u) != 0u) {
        w8 |= ((m_ld8(m, x19 + 2u) & 1u) != 0u) ? 0xa801u : 0x2801u;
    }
    if ((m_ld8(m, m_ldp32(m, x20 + 0x3468u) + 0x19u) & 8u) != 0u && m_ld8(m, p9 + 0x810u) != 0u) {
        w8 |= ((m_ld8(m, x19 + 2u) & 1u) != 0u) ? 0x8801u : 0x0801u;
    }
    m_st32(m, x19, m_ld32(m, x19) | w8);
}

// 0x02af05a0 (327 insns): ModelScene::updateViewContext_
ACNH_HOT void hle_game_02af05a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    int32_t  w1  = (int32_t)c->x[1];

    uint32_t g_mgr = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
    if (g_mgr == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    uint32_t cap = m_ld32(m, x20 + 0x108u);
    uint32_t arr = m_ldp32(m, x20 + 0x110u);
    uint32_t x23 = (cap > (uint32_t)w1) ? (arr + (uint32_t)(w1 * 0x430)) : arr;
    uint32_t x19 = m_ldp32(m, x23 + 0x3e0u);

    m_st64(m, x19 + 0x10u, (uint64_t)x20);
    m_st64(m, x19 + 0x20u, m_ld64(m, x20 + 0x388u));

    c->x[0] = (uint64_t)(x20 + 0x53d8u);
    c->x[1] = (uint64_t)(g_mgr + 0x3a8u);
    t36_call(c, 0x02a50ac0ull, 0x02af0608ull);
    uint32_t x21 = (uint32_t)c->x[0];

    if (x21 != 0u) {
        uint32_t x25 = m_ldp32(m, 0x042e7de0u);
        int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x25));
        uint32_t p20  = m_ldp32(m, x21 + 0x20u);
        uint32_t c18  = m_ld32(m, x21 + 0x18u);
        uint32_t rng  = (c18 > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
        uint32_t obj0 = 0u;
        if (m_ld16(m, rng + 2u) != 0u) {
            obj0 = m_ldp32(m, m_ldp32(m, x21 + 0x30u) + ((uint32_t)m_ld16(m, rng) << 3));
        }
        uint32_t cast0 = t36_rtti_cast48(c, obj0, 0x042e7de8u, 0x042e7df0u, 0x042e7dd8u,
                                         0x02af06a4ull, 0x02af06ccull, 0x02af068cull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)cast0;
        t36_call(c, 0x02b4fdf0ull, 0x02af06dcull);

        t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, x25));
        p20  = m_ldp32(m, x21 + 0x20u);
        c18  = m_ld32(m, x21 + 0x18u);
        rng  = (c18 > (uint32_t)t_id) ? (p20 + (uint32_t)(t_id << 2)) : p20;
        uint32_t obj1 = 0u;
        if (m_ld16(m, rng + 2u) >= 2u) {
            obj1 = m_ldp32(m, m_ldp32(m, x21 + 0x30u) + ((uint32_t)m_ld16(m, rng) << 3) + 8u);
        }
        uint32_t cast1 = t36_rtti_cast48(c, obj1, 0x042e7de8u, 0x042e7df0u, 0x042e7dd8u,
                                         0x02af0760ull, 0x02af0788ull, 0x02af0748ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)cast1;
        t36_call(c, 0x02b4fe50ull, 0x02af0798ull);
    }

    uint32_t p4b4 = m_ldp32(m, x20 + 0x4b40u);
    if (p4b4 != 0u) {
        uint64_t def_tex = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d1b78u)) + 0x30u);
        uint32_t x24     = m_ldp32(m, 0x0431a7e8u);
        uint64_t str_vt  = m_ld64(m, 0x042d0668u) + 0x10ull;

        for (uint32_t k = 0u; k < 8u; k++) {
            uint32_t cur_4b4 = m_ldp32(m, x20 + 0x4b40u);
            c->x[0] = m_ld64(m, x24);
            t36_call(c, 0x02ac6190ull, 0x02af07c0ull);
            c->x[1] = (uint64_t)k;
            t36_call(c, 0x02b40b70ull, 0x02af07c8ull);
            m_st64(m, sp32 + 0u, str_vt);
            m_st64(m, sp32 + 8u, c->x[0]);
            c->x[0] = (uint64_t)cur_4b4;
            c->x[1] = (uint64_t)sp32;
            t36_call(c, 0x02a52b40ull, 0x02af07e4ull);
            int32_t idx = (int32_t)(uint32_t)c->x[0];
            uint64_t out_tex = def_tex;
            if (idx != -1) {
                uint32_t c1d0 = m_ld32(m, cur_4b4 + 0x1d0u);
                uint32_t a1d8 = m_ldp32(m, cur_4b4 + 0x1d8u);
                uint32_t elem = (c1d0 > (uint32_t)idx) ? (a1d8 + (uint32_t)(idx * 0x910)) : a1d8;
                if (elem != 0u) out_tex = (uint64_t)(elem + 0x188u);
            }
            m_st64(m, x19 + 0x28u + (k << 3), out_tex);
        }
    }

    m_st64(m, x19 + 0x18u, (uint64_t)x23);
    c->sp = saved_sp;
}

// Helper for 0x02af0ac0 probe lookup
ACNH_ALWAYS_INLINE uint32_t t36_probe_lookup(Cpu *c, uint32_t x20, int32_t idx,
                                             uint32_t tid_got, uint32_t grd_got,
                                             uint32_t rtti_got, uint64_t lr_a,
                                             uint64_t lr_r, uint64_t lr_c) {
    const uint8_t *m = c->mem;
    uint32_t obj = 0u;
    if (idx >= 0) {
        int32_t  t_id = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, m_ldp32(m, tid_got)));
        uint32_t cap  = m_ld32(m, x20 + 0x4f68u);
        uint32_t p70  = m_ldp32(m, x20 + 0x4f70u);
        uint32_t rng  = (cap > (uint32_t)t_id) ? (p70 + (uint32_t)(t_id << 2)) : p70;
        if (idx < (int32_t)m_ld16(m, rng + 2u)) {
            int32_t ii = idx + (int32_t)m_ld16(m, rng);
            obj = m_ldp32(m, m_ldp32(m, x20 + 0x4f80u) + (uint32_t)((int64_t)ii << 3));
        }
    }
    return t36_rtti_cast48(c, obj, grd_got, rtti_got, 0x042e7dd8u, lr_a, lr_r, lr_c);
}

// 0x02af0ac0 (450 insns): ModelScene::calcViewEnvProbe_
ACNH_HOT void hle_game_02af0ac0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    if (m_ld64(m, x20 + 0x1110u) == 0ull) return;
    if ((m_ld8(m, x20 + 0x1126u) & 1u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    uint32_t v18 = m_ldp32(m, x19 + 0x18u);
    m_st32(m, sp32 + 0x40u, m_ld32(m, v18 + 0x9cu));
    m_st32(m, sp32 + 0x44u, m_ld32(m, v18 + 0xacu));
    m_st32(m, sp32 + 0x48u, m_ld32(m, v18 + 0xbcu));
    m_st32(m, sp32 + 0x30u, m_ld32(m, v18 + 0x98u) ^ 0x80000000u);
    m_st32(m, sp32 + 0x34u, m_ld32(m, v18 + 0xa8u) ^ 0x80000000u);
    m_st32(m, sp32 + 0x38u, m_ld32(m, v18 + 0xb8u) ^ 0x80000000u);

    uint32_t p3d0 = m_ldp32(m, x19 + 0x3d0u);
    uint8_t  b91  = m_ld8(m, p3d0 + 0x91u);
    if (b91 == 0xffu) b91 = m_ld8(m, p3d0 + 0x90u);
    uint32_t w24  = (b91 != 0u) ? 1u : 0u;
    uint32_t x22p = x20 + 0xec0u;

    c->x[0] = (uint64_t)x22p;
    c->x[1] = 2ull;
    t36_call(c, 0x02afd580ull, 0x02af0b5cull);
    int32_t w23 = (int32_t)(uint32_t)c->x[0];

    c->x[0] = (uint64_t)x22p;
    c->x[1] = (uint64_t)(sp32 + 0x08u);
    c->x[2] = (uint64_t)(sp32 + 0x40u);
    c->x[3] = (uint64_t)(sp32 + 0x30u);
    t36_call(c, 0x02afc640ull, 0x02af0b74ull);

    float s0_final;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x22p;
        c->x[1] = (uint64_t)m_ld32(m, sp32 + 0x08u);
        c->x[2] = (uint64_t)w24;
        t36_call(c, 0x02afc5e0ull, 0x02af0b88ull);
        uint32_t x21 = (uint32_t)c->x[0];

        c->x[0] = (uint64_t)x22p;
        c->x[1] = (uint64_t)m_ld32(m, sp32 + 0x0cu);
        c->x[2] = (uint64_t)w24;
        t36_call(c, 0x02afc5e0ull, 0x02af0b9cull);
        uint32_t x22 = (uint32_t)c->x[0];

        if (w23 != -1) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(uint32_t)w23;
            c->x[2] = (uint64_t)m_ld32(m, x21 + 8u);
            c->x[3] = (uint64_t)m_ld32(m, x22 + 8u);
            t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, sp32 + 0x10u));
            t36_call(c, 0x02ade7d0ull, 0x02af0bc0ull);
        }

        uint32_t a0 = t36_probe_lookup(c, x20, (int32_t)m_ld32(m, x21),
                                       0x0431a4c0u, 0x0431a4b0u, 0x0431a4b8u,
                                       0x02af1058ull, 0x02af1080ull, 0x02af0cf0ull);
        uint32_t a1 = t36_probe_lookup(c, x20, (int32_t)m_ld32(m, x22),
                                       0x0431a4c0u, 0x0431a4b0u, 0x0431a4b8u,
                                       0x02af1094ull, 0x02af10bcull, 0x02af0d70ull);
        if (a1 != 0u && a0 != 0u) {
            uint32_t dst0 = m_ldp32(m, x20 + 0x2ed0u);
            if (dst0 != 0u) {
                c->x[0] = (uint64_t)dst0;
                c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
                c->x[2] = (uint64_t)a0;
                c->x[3] = (uint64_t)a1;
                t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, sp32 + 0x10u));
                t36_call(c, 0x02a001b0ull, 0x02af0d98ull);
            }
        }

        uint32_t b0 = t36_probe_lookup(c, x20, (int32_t)m_ld32(m, x21 + 4u),
                                       0x0431a498u, 0x0431a488u, 0x0431a490u,
                                       0x02af10d8ull, 0x02af1100ull, 0x02af0e28ull);
        uint32_t b1 = t36_probe_lookup(c, x20, (int32_t)m_ld32(m, x22 + 4u),
                                       0x0431a498u, 0x0431a488u, 0x0431a490u,
                                       0x02af1114ull, 0x02af113cull, 0x02af0ea8ull);
        if (b1 != 0u && b0 != 0u) {
            uint32_t dst1 = m_ldp32(m, x20 + 0x2ee0u);
            if (dst1 != 0u) {
                c->x[0] = (uint64_t)dst1;
                c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
                c->x[2] = (uint64_t)b0;
                c->x[3] = (uint64_t)b1;
                t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, sp32 + 0x10u));
                t36_call(c, 0x02a001b0ull, 0x02af0ed0ull);
            }
        }

        float f0 = m_ldf32(m, x21 + 0x2cu);
        float f1 = m_ldf32(m, x22 + 0x2cu);
        float ft = m_ldf32(m, sp32 + 0x10u);
        s0_final = f0 + ((f1 - f0) * ft);
    } else {
        c->x[0] = (uint64_t)x22p;
        c->x[1] = (uint64_t)w24;
        t36_call(c, 0x02afc620ull, 0x02af0c2cull);
        uint32_t x21 = (uint32_t)c->x[0];

        if (w23 != -1) {
            int32_t v8 = (int32_t)m_ld32(m, x21 + 8u);
            if (v8 != -1) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(uint32_t)w23;
                c->x[2] = (uint64_t)(uint32_t)v8;
                c->x[3] = (uint64_t)(uint32_t)v8;
                t36_v_set_f32_zero_hi(c, 0u, 0.0f);
                t36_call(c, 0x02ade7d0ull, 0x02af0c58ull);
            }
        }

        int32_t id0 = (int32_t)m_ld32(m, x21);
        if (id0 != -1) {
            uint32_t a0 = t36_probe_lookup(c, x20, id0,
                                           0x0431a4c0u, 0x0431a4b0u, 0x0431a4b8u,
                                           0x02af1158ull, 0x02af1180ull, 0x02af0f50ull);
            uint32_t dst0 = m_ldp32(m, x20 + 0x2ed0u);
            if (dst0 != 0u && a0 != 0u) {
                c->x[0] = (uint64_t)dst0;
                c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
                c->x[2] = (uint64_t)a0;
                t36_call(c, 0x02a00110ull, 0x02af0f6cull);
            }
        }

        int32_t id1 = (int32_t)m_ld32(m, x21 + 4u);
        if (id1 != -1) {
            uint32_t b0 = t36_probe_lookup(c, x20, id1,
                                           0x0431a498u, 0x0431a488u, 0x0431a490u,
                                           0x02af1194ull, 0x02af11bcull, 0x02af1004ull);
            uint32_t dst1 = m_ldp32(m, x20 + 0x2ee0u);
            if (dst1 != 0u && b0 != 0u) {
                c->x[0] = (uint64_t)dst1;
                c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
                c->x[2] = (uint64_t)b0;
                t36_call(c, 0x02a00110ull, 0x02af1020ull);
            }
        }

        s0_final = m_ldf32(m, x21 + 0x2cu);
    }

    if (m_ld8(m, x20 + 0x1408u) != 0u) {
        uint32_t p2f08 = m_ldp32(m, x20 + 0x2f08u);
        if (p2f08 != 0u) {
            uint32_t vi   = (uint32_t)m_ld8(m, x19 + 8u);
            uint32_t cap  = m_ld32(m, p2f08 + 8u);
            uint32_t arr  = m_ldp32(m, p2f08 + 0x10u);
            uint32_t elem = (cap > vi) ? (arr + vi * 0x118u) : arr;
            m_stf32(m, elem + 0x100u, s0_final);
        }
    }

    c->sp = saved_sp;
}

// 0x02aefb70 (135 insns): ModelScene::execCalcGlobalTask_
ACNH_HOT void hle_game_02aefb70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];

    switch (w1) {
    case 0u:
        c->x[0] = (uint64_t)(x19 + 0x4f50u);
        t36_call_weak(c, hle_game_029e7ed0, 0x029e7ed0ull, 0x02aefbb0ull);
        c->x[0] = (uint64_t)(x19 + 0x2f30u);
        c->x[1] = m_ld64(m, x19 + 0x5620u);
        t36_tail_weak(c, hle_game_02b18c90, 0x02b18c90ull);
        return;
    case 1u:
        c->x[0] = (uint64_t)(x19 + 0x2f30u);
        t36_tail_weak(c, hle_game_02b190d0, 0x02b190d0ull);
        return;
    case 2u:
        c->x[0] = (uint64_t)(x19 + 0x2f30u);
        c->x[1] = m_ld64(m, x19 + 0x5620u);
        t36_tail_weak(c, hle_game_02b18c40, 0x02b18c40ull);
        return;
    case 3u:
        c->x[0] = (uint64_t)(x19 + 0x46f8u);
        c->x[1] = m_ld64(m, x19 + 0x5620u);
        t36_tail_self(c, hle_game_02b1ce20, 0x02b1ce20ull);
        return;
    case 4u: {
        uint32_t p118 = m_ldp32(m, x19 + 0x118u);
        int set_b0 = 0;
        if (m_ld8(m, p118 + 0x1480u) != 0u) {
            set_b0 = 1;
        } else {
            uint32_t p570 = m_ldp32(m, x19 + 0x5708u);
            if (p570 != 0u && (m_ld8(m, p570 + 0x1cu) & 1u) != 0u &&
                m_ld8(m, p118 + 0x1320u) != 0u) {
                uint32_t p4f3 = m_ldp32(m, x19 + 0x4f30u);
                if ((p4f3 == 0u || (m_ld8(m, p4f3 + 0x11u) & 1u) == 0u) &&
                    (m_ld8(m, p570 + 0x20u) & 4u) != 0u) {
                    int32_t  i9   = (int32_t)m_ld32(m, p570 + 0x18u);
                    uint32_t cap  = m_ld32(m, p570 + 8u);
                    uint32_t arr  = m_ldp32(m, p570 + 0x10u);
                    uint32_t elem = (cap > (uint32_t)i9) ? (arr + (uint32_t)(i9 * 0x588)) : arr;
                    if (m_ld8(m, elem + 0x60u) != 0u) set_b0 = 1;
                }
            }
        }
        uint16_t h = m_ld16(m, x19 + 0x4b30u);
        m_st16(m, x19 + 0x4b30u, set_b0 ? (uint16_t)(h | 1u) : (uint16_t)(h & 0xfffeu));
        c->x[0] = (uint64_t)(x19 + 0x46f8u);
        t36_tail_weak(c, hle_game_02b1cd80, 0x02b1cd80ull);
        return;
    }
    case 5u: {
        uint8_t b1040 = m_ld8(m, m_ldp32(m, x19 + 0x118u) + 0x1040u);
        uint32_t w2;
        if (b1040 != 0u && (m_ld8(m, x19 + 0x55e4u) & 0x10u) == 0u) {
            w2 = 1u;
        } else {
            w2 = ((uint32_t)m_ld8(m, x19 + 0x55e1u) >> 4) & 1u;
        }
        c->x[0] = (uint64_t)(x19 + 0x2c48u);
        c->x[1] = (uint64_t)(x19 + 0x46f8u);
        c->x[2] = (uint64_t)w2;
        t36_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x19 + 0x5604u));
        t36_tail_self(c, hle_game_02b20fe0, 0x02b20fe0ull);
        return;
    }
    case 6u: {
        uint32_t p5610 = m_ldp32(m, x19 + 0x5610u);
        if (p5610 != 0u && m_ld8(m, m_ldp32(m, x19 + 0x118u) + 0x6b0u) != 0u) {
            c->x[0] = (uint64_t)p5610;
            t36_tail_self(c, hle_game_02a6c9c0, 0x02a6c9c0ull);
        }
        return;
    }
    default:
        return;
    }
}

// 0x02af1220 (74 insns): ModelScene::execCalcViewPostTask_
ACNH_HOT void hle_game_02af1220(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];

    uint32_t cap = m_ld32(m, x20 + 0x108u);
    uint32_t arr = m_ldp32(m, x20 + 0x110u);
    uint32_t x19 = (cap > (uint32_t)w2) ? (arr + (uint32_t)(w2 * 0x430)) : arr;

    switch (w1) {
    case 0u:
        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_self(c, hle_game_02b1d5f0, 0x02b1d5f0ull);
        return;
    case 1u:
        c->x[0] = (uint64_t)(x20 + 0x15f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_self(c, hle_game_02b25a10, 0x02b25a10ull);
        return;
    case 2u:
        c->x[0] = (uint64_t)(x20 + 0x2c48u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b21c40, 0x02b21c40ull);
        return;
    case 3u: {
        uint32_t p4f3 = m_ldp32(m, x20 + 0x4f30u);
        if (p4f3 == 0u) return;
        uint32_t bi   = (uint32_t)m_ld8(m, p4f3 + 0x16u);
        uint32_t view = (cap > bi) ? (arr + bi * 0x430u) : arr;
        uint32_t cam  = m_ldp32(m, view + 0x3d0u);
        uint64_t x2_res = 0ull;
        if (cam != 0u) {
            if ((m_ld8(m, x20 + 0x1a34u) & 8u) != 0u) {
                uint64_t p78 = m_ld64(m, cam + 0x78u);
                x2_res = (p78 != 0ull) ? p78 : m_ld64(m, 0x0431a0c0u);
            } else {
                c->x[0] = (uint64_t)cam;
                t36_call_weak(c, hle_game_02a25050, 0x02a25050ull, 0x02af12ecull);
                x2_res = c->x[0];
                p4f3   = m_ldp32(m, x20 + 0x4f30u);
            }
        }
        c->x[0] = (uint64_t)p4f3;
        c->x[1] = (uint64_t)x19;
        c->x[2] = x2_res;
        t36_tail_self(c, hle_game_02b09500, 0x02b09500ull);
        return;
    }
    default:
        return;
    }
}

// 0x02aefda0 (360 insns): ModelScene::execCalcViewTask_
ACNH_HOT void hle_game_02aefda0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];

    uint32_t cap = m_ld32(m, x20 + 0x108u);
    uint32_t arr = m_ldp32(m, x20 + 0x110u);
    uint32_t x19 = (cap > (uint32_t)w2) ? (arr + (uint32_t)(w2 * 0x430)) : arr;

    switch (w1) {
    case 0u: {
        uint64_t v18 = m_ld64(m, x19 + 0x18u);
        c->x[0] = (uint64_t)(x20 + 0x4f50u);
        c->x[1] = v18;
        c->x[2] = v18 + 0xc0ull;
        c->x[3] = (uint64_t)m_ld8(m, x19 + 8u);
        t36_call_weak(c, hle_game_029e81c0, 0x029e81c0ull, 0x02aefe14ull);
        c->x[0] = (uint64_t)(x20 + 0x2f30u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b191f0, 0x02b191f0ull);
        return;
    }
    case 1u:
        c->x[0] = (uint64_t)(x20 + 0x15f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b24990, 0x02b24990ull);
        return;
    case 2u:
        c->x[0] = (uint64_t)(x20 + 0x15f8u);
        c->x[1] = (uint64_t)x19;
        t36_call_self(c, hle_game_02b255c0, 0x02b255c0ull, 0x02aefe74ull);
        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b1d4e0, 0x02b1d4e0ull);
        return;
    case 3u: {
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
        c->sp = (uint64_t)sp32;

        uint32_t x22 = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
        uint32_t w21 = 0u, w25 = 0u, w26 = 0u, w0_r = 0u;

        if (x22 != 0u) {
            uint32_t ctx = m_ldp32(m, x19 + 0x3e0u);
            uint32_t x23 = ctx + 0x88u;
            uint32_t w24 = m_ld32(m, ctx + 0x108u);
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q13: Compute combined EffectMgr::hasGroupMaskA (0x02b52f80) bitmask ONCE
            // instead of calling hle_game_02b52f80 up to 5 times with identical (x22, x23, w24),
            // and inline pure-leaf ModelSceneView::hasDrawListMask (0x02b08c20) (0-ULP exact!).
            uint32_t cfg118 = m_ldp32(m, x20 + 0x118u);
            uint8_t  en_810 = m_ld8(m, cfg118 + 0x810u);
            uint8_t  en_7f0 = m_ld8(m, cfg118 + 0x7f0u);
            uint8_t  en_7b0 = m_ld8(m, cfg118 + 0x7b0u);
            uint32_t need_a = (en_810 != 0u ? 0x00800100u : 0u) |
                              (en_7b0 != 0u ? 0x00000018u : 0u);
            uint32_t mask_a = 0u;
            if (need_a != 0u) {
                uint32_t x9  = m_ldp32(m, x22 + 0x18u);
                int32_t  cnt = (int32_t)m_ld32(m, x9 + 0x1b0u);
                if (cnt >= 1) {
                    uint32_t base = m_ldp32(m, x9 + 0x1b8u);
                    for (int32_t i = 0; i < (int32_t)w24; i++) {
                        int32_t  gidx = (int32_t)m_ld32(m, x23 + ((uint32_t)i << 2));
                        uint32_t p    = (uint32_t)((int64_t)base + ((int64_t)gidx << 2));
                        for (int32_t j = 0; j < cnt; j++, p += 0x300u) {
                            mask_a |= m_ld32(m, p);
                        }
                        if ((mask_a & need_a) == need_a) break;
                    }
                    if ((mask_a & need_a) != need_a) {
                        uint32_t p2 = base + 0xfcu;
                        for (int32_t j = 0; j < cnt; j++, p2 += 0x300u) {
                            mask_a |= m_ld32(m, p2);
                            if ((mask_a & need_a) == need_a) break;
                        }
                    }
                }
            }

            uint32_t dl_list = m_ldp32(m, x19 + 0x3e8u);
            if (en_810 != 0u) {
                if ((mask_a & 0x00800100u) != 0u) {
                    w21 = 1u;
                } else if (dl_list != 0u &&
                           (int32_t)m_ld32(m, dl_list + 0x40u + 0x3cu) >= 1 &&
                           (m_ld32(m, dl_list + 0x40u + 0x1cu) & 4u) != 0u) {
                    w21 = 1u;
                }
            }

            if (en_7f0 != 0u) {
                uint32_t p31b = m_ldp32(m, x20 + 0x31b8u);
                if (p31b != 0u && ((int32_t)m_ld32(m, p31b + 0xa0u) > 0 ||
                                   (m_ld32(m, p31b + 0x28u) & (1u << ((uint32_t)w2 & 31u))) != 0u)) {
                    w25 = 1u;
                } else {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)x23;
                    c->x[2] = (uint64_t)w24;
                    c->x[3] = 1ull;
                    t36_call_weak(c, hle_game_02b53020, 0x02b53020ull, 0x02aeff48ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        w25 = 1u;
                    } else if (dl_list != 0u &&
                               (((int32_t)m_ld32(m, dl_list + 0x3cu) >= 1 &&
                                 (m_ld32(m, dl_list + 0x1cu) & 8u) != 0u) ||
                                ((int32_t)m_ld32(m, dl_list + 0x40u + 0x3cu) >= 1 &&
                                 (m_ld32(m, dl_list + 0x40u + 0x1cu) & 1u) != 0u))) {
                        w25 = 1u;
                    }
                }
            }

            if (en_810 != 0u) {
                w26 = ((mask_a & 0x800000u) != 0u) ? 1u : 0u;
            }

            if (en_7b0 != 0u) {
                if ((mask_a & 0x18u) != 0u) {
                    w0_r = 1u;
                } else if (dl_list != 0u &&
                           (((int32_t)m_ld32(m, dl_list + 0x3cu) >= 1 &&
                             (m_ld32(m, dl_list + 0x1cu) & 0x100u) != 0u) ||
                            ((int32_t)m_ld32(m, dl_list + 0x40u + 0x3cu) >= 1 &&
                             (m_ld32(m, dl_list + 0x40u + 0x1cu) & 0x400u) != 0u))) {
                    w0_r = 1u;
                }
            }
#else
            if (m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x810u) != 0u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)x23;
                c->x[2] = (uint64_t)w24;
                c->x[3] = 0x100ull;
                t36_call_weak(c, hle_game_02b52f80, 0x02b52f80ull, 0x02aefedcull);
                if ((c->x[0] & 1ull) != 0ull) {
                    w21 = 1u;
                } else {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)x23;
                    c->x[2] = (uint64_t)w24;
                    c->x[3] = 0x800000ull;
                    t36_call_weak(c, hle_game_02b52f80, 0x02b52f80ull, 0x02aefef4ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        w21 = 1u;
                    } else {
                        m_st32(m, sp32 + 8u, 4u);
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = 1ull;
                        c->x[2] = (uint64_t)(sp32 + 8u);
                        t36_call_weak(c, hle_game_02b08c20, 0x02b08c20ull, 0x02af0304ull);
                        w21 = (uint32_t)c->x[0];
                    }
                }
            }

            if (m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x7f0u) != 0u) {
                uint32_t p31b = m_ldp32(m, x20 + 0x31b8u);
                if (p31b != 0u && ((int32_t)m_ld32(m, p31b + 0xa0u) > 0 ||
                                   (m_ld32(m, p31b + 0x28u) & (1u << ((uint32_t)w2 & 31u))) != 0u)) {
                    w25 = 1u;
                } else {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)x23;
                    c->x[2] = (uint64_t)w24;
                    c->x[3] = 1ull;
                    t36_call_weak(c, hle_game_02b53020, 0x02b53020ull, 0x02aeff48ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        w25 = 1u;
                    } else {
                        m_st32(m, sp32 + 8u, 8u);
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)(sp32 + 8u);
                        t36_call_weak(c, hle_game_02b08c20, 0x02b08c20ull, 0x02aeff64ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            w25 = 1u;
                        } else {
                            m_st32(m, sp32, 1u);
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = 1ull;
                            c->x[2] = (uint64_t)sp32;
                            t36_call_weak(c, hle_game_02b08c20, 0x02b08c20ull, 0x02aeff80ull);
                            w25 = (uint32_t)c->x[0];
                        }
                    }
                }
            }

            if (m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x810u) != 0u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)x23;
                c->x[2] = (uint64_t)w24;
                c->x[3] = 0x800000ull;
                t36_call_weak(c, hle_game_02b52f80, 0x02b52f80ull, 0x02af012cull);
                w26 = (uint32_t)c->x[0];
            }

            if (m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x7b0u) != 0u) {
                c->x[0] = (uint64_t)x22;
                c->x[1] = (uint64_t)x23;
                c->x[2] = (uint64_t)w24;
                c->x[3] = 8ull;
                t36_call_weak(c, hle_game_02b52f80, 0x02b52f80ull, 0x02af0150ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    w0_r = 1u;
                } else {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = (uint64_t)x23;
                    c->x[2] = (uint64_t)w24;
                    c->x[3] = 0x10ull;
                    t36_call_weak(c, hle_game_02b52f80, 0x02b52f80ull, 0x02af0168ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        w0_r = 1u;
                    } else {
                        m_st32(m, sp32 + 8u, 0x100u);
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)(sp32 + 8u);
                        t36_call_weak(c, hle_game_02b08c20, 0x02b08c20ull, 0x02af0184ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            w0_r = 1u;
                        } else {
                            m_st32(m, sp32, 0x400u);
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = 1ull;
                            c->x[2] = (uint64_t)sp32;
                            t36_call_weak(c, hle_game_02b08c20, 0x02b08c20ull, 0x02af0330ull);
                            w0_r = (uint32_t)c->x[0];
                        }
                    }
                }
            }
#endif
        }

        uint32_t f55 = m_ld32(m, x20 + 0x55ecu);
        uint32_t b8  = (f55 & 4u) << 17;
        if ((f55 & 4u) == 0u && (w25 & 1u) != 0u) {
            b8 = 0x80000u & ~(f55 << 16);
        }
        uint32_t b10 = (f55 >> 8) & 1u;
        if (b10 == 0u && (w26 & 1u) != 0u) {
            b10 = ((f55 & 0x200u) == 0u) ? 1u : 0u;
        }
        uint32_t b11 = 0u;
        if ((f55 & 0x40u) != 0u) {
            b11 = 0x201000u;
        } else if (((w21 | b10) & 1u) != 0u) {
            b11 = ((f55 & 0x80u) == 0u) ? 0x201000u : 0u;
        }
        uint32_t b12 = (f55 & 0x10u) << 16;
        if ((f55 & 0x10u) == 0u && (w0_r & 1u) != 0u) {
            b12 = 0x100000u & ~(f55 << 15);
        }
        uint32_t b13 = (b10 != 0u) ? 0x400000u : 0u;
        uint32_t b9  = (b10 != 0u) ? ((m_ld32(m, m_ldp32(m, x20 + 0x3468u) + 0x18u) >> 4) & 0x10000u) : 0u;
        m_st32(m, sp32 + 8u, b13 | b8 | b11 | b12 | b9);

        c->x[0] = (uint64_t)(x20 + 0x4d98u);
        c->x[1] = (uint64_t)(int64_t)(int8_t)m_ld8(m, x19 + 0x3cau);
        t36_call_weak(c, hle_game_02afa4a0, 0x02afa4a0ull, 0x02af025cull);

        uint32_t m400 = m_ld32(m, x20 + 0x55f8u) | (uint32_t)c->x[0];
        if ((m_ld32(m, x20 + 0x55ecu) & 0x8000u) != 0u) m400 = 0xffffffffu;
        m_st32(m, x19 + 0x400u, m400);

        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)(sp32 + 8u);
        t36_call_self(c, hle_game_02af0340, 0x02af0340ull, 0x02af0288ull);

        uint32_t p3468 = m_ldp32(m, x20 + 0x3468u);
        uint32_t vi    = (uint32_t)m_ld8(m, x19 + 8u);
        uint32_t c8    = m_ld32(m, p3468 + 8u);
        uint32_t a10   = m_ldp32(m, p3468 + 0x10u);
        uint32_t dst   = (c8 > vi) ? (a10 + vi * 0x2558u) : a10;
        m_st32(m, dst + 4u, m_ld32(m, sp32 + 8u));

        uint32_t cb = m_ldp32(m, x20 + 0x55d8u);
        if (cb != 0u) {
            c->x[0] = (uint64_t)cb;
            c->x[1] = 1ull;
            c->x[2] = (uint64_t)x20;
            c->x[3] = (uint64_t)x19;
            t36_call(c, m_ld64(m, m_ldp32(m, cb) + 0x30u), 0x02af02d0ull);
        }
        c->sp = saved_sp;
        return;
    }
    case 4u:
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
        t36_tail_self(c, hle_game_02af05a0, 0x02af05a0ull);
        return;
    case 5u: {
        uint32_t p5610 = m_ldp32(m, x20 + 0x5610u);
        if (p5610 != 0u && m_ld8(m, m_ldp32(m, x20 + 0x118u) + 0x6b0u) != 0u) {
            uint64_t v18 = m_ld64(m, x19 + 0x18u);
            c->x[0] = (uint64_t)p5610;
            c->x[1] = (uint64_t)m_ld8(m, x19 + 8u);
            c->x[2] = v18;
            c->x[3] = v18 + 0xc0ull;
            t36_tail_self(c, hle_game_02a6cb50, 0x02a6cb50ull);
        }
        return;
    }
    case 6u:
        c->x[0] = (uint64_t)(x20 + 0x2f30u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b191c0, 0x02b191c0ull);
        return;
    case 7u:
        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b1d520, 0x02b1d520ull);
        return;
    case 8u:
        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        c->x[1] = (uint64_t)x19;
        t36_call_weak(c, hle_game_02b1e980, 0x02b1e980ull, 0x02af0068ull);
        c->x[0] = (uint64_t)(x20 + 0x46f8u);
        c->x[1] = (uint64_t)x19;
        t36_tail_weak(c, hle_game_02b1e920, 0x02b1e920ull);
        return;
    case 9u:
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)x19;
        t36_tail_self(c, hle_game_02af0ac0, 0x02af0ac0ull);
        return;
    case 10u:
        return; // Jump table case 10 -> 0x02af02d0 (no-op epilogue)
    case 11u:
        c->x[0] = (uint64_t)(x20 + 0x2c48u);
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)((m_ld32(m, x20 + 0x55e0u) >> 5) & 1u);
        t36_tail_self(c, hle_game_02b21260, 0x02b21260ull);
        return;
    default:
        return;
    }
}

// 0x02af3540 (52 insns): Job #2 top dispatcher
ACNH_HOT ACNH_HOT_O3 void hle_game_02af3540(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t job  = (uint32_t)c->x[0];
    uint32_t kind = m_ld32(m, job + 0x20u);

    switch (kind) {
    case 0u:
        c->x[0] = m_ld64(m, job + 0x18u);
        c->x[1] = (uint64_t)m_ld32(m, job + 0x24u);
        c->x[2] = (uint64_t)m_ld32(m, job + 0x28u);
        t36_tail_self(c, hle_game_02aefda0, 0x02aefda0ull);
        return;
    case 1u:
        c->x[0] = m_ld64(m, job + 0x18u);
        c->x[1] = (uint64_t)m_ld32(m, job + 0x24u);
        c->x[2] = (uint64_t)m_ld32(m, job + 0x28u);
        t36_tail_self(c, hle_game_02af1220, 0x02af1220ull);
        return;
    case 2u:
        c->x[0] = m_ld64(m, job + 0x18u);
        c->x[1] = (uint64_t)m_ld32(m, job + 0x24u);
        t36_tail_self(c, hle_game_02aefb70, 0x02aefb70ull);
        return;
    case 3u: {
        uint32_t sub = m_ld32(m, job + 0x24u);
        uint64_t sc  = m_ld64(m, job + 0x18u);
        if (sub == 0u) {
            c->x[0] = sc + 0x2c48ull;
            t36_tail_weak(c, hle_game_02b21bd0, 0x02b21bd0ull);
        } else if (sub == 1u) {
            c->x[0] = sc + 0x46f8ull;
            t36_tail_weak(c, hle_game_02b1d590, 0x02b1d590ull);
        }
        return;
    }
    case 4u: {
        uint32_t sub = m_ld32(m, job + 0x24u);
        uint64_t sc  = m_ld64(m, job + 0x18u);
        switch (sub) {
        case 0u:
            c->x[0] = sc + 0x46f8ull;
            t36_tail_weak(c, hle_game_02b1ef60, 0x02b1ef60ull);
            return;
        case 1u: {
            uint32_t p5608 = m_ldp32(m, (uint32_t)sc + 0x5608u);
            if (p5608 != 0u && m_ld8(m, m_ldp32(m, (uint32_t)sc + 0x118u) + 0x4b0u) != 0u) {
                c->x[0] = (uint64_t)p5608;
                t36_tail_weak(c, hle_game_02b49c30, 0x02b49c30ull);
            }
            return;
        }
        case 2u:
            c->x[0] = sc + 0x2c48ull;
            t36_tail_weak(c, hle_game_02b21b10, 0x02b21b10ull);
            return;
        case 3u:
            c->x[0] = sc + 0x2f30ull;
            t36_tail_weak(c, hle_game_02b19ce0, 0x02b19ce0ull);
            return;
        default:
            return;
        }
    }
    default:
        return;
    }
}

// ============================================================================
// SECTION 6: Job #3 (0x02a29050 — 11 functions)
// ============================================================================

// 0x02a250d0 (5 insns): agl::lyr::Layer::updateMaxCmdSize_
ACNH_HOT void hle_game_02a250d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint64_t cur = (uint64_t)m_ld32(m, x0 + 0xc0u);
    if (cur < x1) {
        m_st32(m, x0 + 0xc0u, (uint32_t)x1);
    }
}

// 0x02a2b710 (32 insns): agl::lyr::RenderInfo::RenderInfo
ACNH_HOT void hle_game_02a2b710(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint8_t  b2  = (uint8_t)c->x[2];
    uint32_t w3  = (uint32_t)c->x[3];
    uint64_t x4  = c->x[4];
    uint8_t  b5  = (uint8_t)(c->x[5] & 1ull);
    uint32_t x6  = (uint32_t)c->x[6];

    m_st32(m, x19 + 0x00u, 0xffffffffu);
    m_st32(m, x19 + 0x04u, w3);
    m_st8(m,  x19 + 0x08u, b2);
    m_st64(m, x19 + 0x10u, x4);
    m_st64(m, x19 + 0x18u, 0ull);
    m_st64(m, x19 + 0x20u, (uint64_t)x6);
    m_st32(m, x19 + 0x28u, m_ld32(m, x6 + 0x94u));
    m_st64(m, x19 + 0x30u, 0ull);
    m_st64(m, x19 + 0x38u, 0ull);
    m_st64(m, x19 + 0x40u, 0ull);
    m_st8(m,  x19 + 0x48u, b5);
    m_st64(m, x19 + 0x50u, x1);

    c->x[0] = (uint64_t)x6;
    t36_call_weak(c, hle_game_02a25050, 0x02a25050ull, 0x02a2b75cull);
    m_st64(m, x19 + 0x30u, c->x[0]);

    c->x[0] = m_ld64(m, x19 + 0x20u);
    t36_call_weak(c, hle_game_02a25090, 0x02a25090ull, 0x02a2b768ull);
    uint32_t x8 = m_ldp32(m, x19 + 0x20u);
    m_st64(m, x19 + 0x38u, c->x[0]);
    m_st64(m, x19 + 0x40u, (uint64_t)(x8 + 0x50u));

    uint8_t b88 = m_ld8(m, x8 + 0x88u);
    uint8_t b48 = m_ld8(m, x19 + 0x48u);
    m_st8(m, x19 + 0x48u, (uint8_t)(b48 & ~(b88 >> 2)));
}

// 0x029c3350 (23 insns): agl::DrawContext::DrawContext
ACNH_HOT void hle_game_029c3350(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q4 (J4): Inline 0x029820a0 + 0x028fa140 (zeros [x19+8..x19+0xf0), sets [x19+0x10]=[drv+0x48] & [x19+8]=2)
    memset(m + x19 + 8u, 0, 0xe8u);
    uint32_t drv = m_ldp32(m, m_ldp32(m, 0x042e7ad8u));
    m_st64(m, x19 + 0x10u,  m_ld64(m, drv + 0x48u));
    m_st8(m,  x19 + 8u,     2u);
    m_st8(m,  x19 + 0x100u, 0u);
    m_st64(m, x19 + 0xf0u,  0ull);
    m_st64(m, x19 + 0xf8u,  0ull);
    m_st64(m, x19 + 0x00u,  m_ld64(m, 0x04319ad0u) + 0x10ull);
    m_st16(m, x19 + 0x101u, 4u);
    m_st64(m, x19 + 0x108u, 0ull);
    m_st64(m, x19 + 0xc0u,  m_ld64(m, drv + 0x40u));
#else
    t36_call(c, 0x029820a0ull, 0x029c3364ull);
    m_st8(m,  x19 + 0x100u, 0u);
    m_st64(m, x19 + 0xf0u,  0ull);
    m_st64(m, x19 + 0xf8u,  0ull);
    m_st64(m, x19 + 0x00u,  m_ld64(m, 0x04319ad0u) + 0x10ull);
    m_st16(m, x19 + 0x101u, 4u);
    m_st64(m, x19 + 0x108u, 0ull);
    uint32_t drv = m_ldp32(m, m_ldp32(m, 0x042e7ad8u));
    m_st64(m, x19 + 0xc0u,  m_ld64(m, drv + 0x40u));
#endif
}

// 0x029c33f0 (31 insns): agl::DrawContext::~DrawContext
ACNH_HOT void hle_game_029c33f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    m_st64(m, x19, m_ld64(m, 0x04319ad0u) + 0x10ull);
    if ((m_ld8(m, x19 + 0x100u) & 1u) != 0u) {
        c->x[0] = m_ld64(m, x19 + 0xf0u);
        t36_call_weak(c, hle_game_029cdee0, 0x029cdee0ull, 0x029c3420ull);

        uint32_t dl = m_ldp32(m, x19 + 0xf0u);
        if ((m_ld8(m, dl + 0x258u) & 1u) != 0u) {
            c->x[0] = (uint64_t)dl;
            c->x[1] = (uint64_t)x19;
            t36_call(c, 0x029ce0f0ull, 0x029c3434ull);
        }
        uint8_t b100 = m_ld8(m, x19 + 0x100u);
        if ((b100 & 1u) != 0u) {
            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x0430dda0u));
            t36_cs_unlock(c, mgr + 0x78u, 0x029c3450ull);
            b100 = m_ld8(m, x19 + 0x100u);
        }
        m_st8(m, x19 + 0x100u, (uint8_t)(b100 & 0xfeu));
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q4 (J4): Inline 0x029820f0 + 0x028fa180 (pure `ret`)
    m_st64(m, x19, m_ld64(m, 0x04319570u) + 0x10ull);
    m_st8(m, x19 + 8u, 0u);
#else
    c->x[0] = (uint64_t)x19;
    t36_tailcall(c, 0x029820f0ull);
#endif
}

// 0x02a286d0 (24 insns): agl::lyr::RenderDisplay::onEndDraw_
ACNH_HOT void hle_game_02a286d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    if (m_ld64(m, x19 + 0xc60u) == 0ull) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)(sp32 + 8u);
    c->x[1] = x1;
    c->x[2] = (uint64_t)m_ld8(m, x19 + 8u);
    c->x[3] = (uint64_t)(x19 + 0x10u);
    t36_call_weak(c, hle_game_02a2b790, 0x02a2b790ull, 0x02a286fcull);

    m_st32(m, sp32 + 8u, 1u);
    uint32_t cb = m_ldp32(m, x19 + 0xc60u);
    if ((m_ld8(m, cb + 0x38u) & 1u) != 0u) {
        uint32_t fn_obj = cb + 0x3cu;
        c->x[0] = (uint64_t)fn_obj;
        c->x[1] = (uint64_t)(sp32 + 8u);
        t36_call(c, m_ld64(m, m_ldp32(m, fn_obj)), 0x02a28720ull);
    }

    c->sp = saved_sp;
}

// 0x02a27d40 (33 insns): agl::lyr::RenderDisplay::pushCommandList_
ACNH_HOT void hle_game_02a27d40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];

    if ((m_ld8(m, x19 + 0x258u) & 1u) == 0u) return;

    if (x21 != 0u) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)m_ld32(m, x19 + 0x24u);
        t36_call_self(c, hle_game_02a250d0, 0x02a250d0ull, 0x02a27d74ull);
        m_st64(m, x19 + 0x260u, (uint64_t)x21);
        if ((m_ld8(m, x21 + 0x89u) & 4u) == 0u) return;
    } else {
        m_st64(m, x19 + 0x260u, 0ull);
    }

    int32_t  slot = (int32_t)t36_atomic_fetch_add32(c, x20 + 0xc28u, 1u);
    uint32_t arr  = m_ldp32(m, x20 + 0xc30u);
    m_st64(m, arr + (uint32_t)((int64_t)slot << 3), (uint64_t)x19);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q9 (Cut Q9-1A): Pin serial layer DisplayList cmd_pos to fixed 4 KiB-aligned per-layer
// slots inside the pre-SMP [0 .. 8/32) command-ring region (or monotonic 4 KiB grid once past
// the fixed slot) strictly for dynamic ring pools (cmd_cap >= 64 KiB).
static inline void t36_pin_serial_layer_cmd_pos(uint8_t *m, uint32_t dl_pool_va,
                                                int32_t core, uint32_t slot_hint) {
    if (__builtin_expect(dl_pool_va == 0u || core < 0 || core >= 3, 0)) return;
    uint32_t c_hdr   = dl_pool_va + (uint32_t)(core * 0x28);
    uint32_t cmd_pos = m_ld32(m, c_hdr + 0x98u);
    uint32_t cmd_cap = m_ld32(m, c_hdr + 0x9cu);
    if (__builtin_expect(cmd_cap < 0x10000u, 0)) return;
    uint32_t limit = (uint32_t)(((uint64_t)cmd_cap * 31ull) >> 5) & ~0xFFFu;
    if (__builtin_expect(cmd_pos >= limit, 0)) return;
    if (slot_hint < 16u && cmd_cap >= 0x40000u) {
        uint32_t base_budget = (cmd_cap >> 2) & ~0xFFFu;
        uint32_t stride      = (base_budget >> 4) & ~0xFFFu;
        if (stride >= 0x1000u) {
            uint32_t target = slot_hint * stride;
            if (cmd_pos <= target && target < base_budget) {
                if (target != cmd_pos) {
                    m_st32(m, c_hdr + 0x98u, target);
                }
                return;
            }
        }
    }
    uint32_t aligned = (cmd_pos + 0xFFFu) & ~0xFFFu;
    if (aligned > cmd_pos && aligned < limit) {
        m_st32(m, c_hdr + 0x98u, aligned);
    }
}
#endif

// 0x02a29b80 (97 insns): agl::lyr::RenderDLManager::beginDL
ACNH_HOT void hle_game_02a29b80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = c->x[1];
    uint64_t x23 = c->x[2];
    uint64_t x3  = c->x[3];
    uint32_t w4  = (uint32_t)c->x[4];

    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp32;

    int32_t core = t36_get_sead_core_id(c, 0x02a29bc4ull, 0x02a29bd4ull);

    int32_t w26 = (int32_t)t36_atomic_fetch_add32(c, x19 + 0x80u, 1u);

    uint32_t c_hdr = x19 + (uint32_t)(core * 0x28);
    uint32_t dl_n  = m_ld32(m, x19 + 0x100u);
    uint32_t dl_a  = m_ldp32(m, x19 + 0x108u);
    uint32_t x24   = (dl_n > (uint32_t)w26) ? (dl_a + (uint32_t)(w26 * 0x398)) : dl_a;

    uint32_t buf_i = (uint32_t)m_ld8(m, x19 + 0x111u);
    uint32_t b_cap = m_ld32(m, c_hdr + 0x88u);
    uint32_t b_arr = m_ldp32(m, c_hdr + 0x90u);
    uint32_t b_ent = (b_cap > buf_i) ? (b_arr + buf_i * 0x18u) : b_arr;

    uint32_t w8_u  = m_ld32(m, c_hdr + 0x98u);
    uint32_t w8_cap = m_ld32(m, c_hdr + 0x9cu);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 (Cut Q9-1A): Keep dynamic ring-pool (cap >= 64 KiB) DisplayList origins 4 KiB-aligned
    // so frame-to-frame byte drift never creates new Overflow nodes; write back to c_hdr+0x98 so
    // endDL advances monotonically from the same origin.
    if (__builtin_expect(w8_cap >= 0x10000u && (w8_u & 0xFFFu) != 0u, 0)) {
        uint32_t limit   = (uint32_t)(((uint64_t)w8_cap * 31ull) >> 5) & ~0xFFFu;
        uint32_t aligned = (w8_u + 0xFFFu) & ~0xFFFu;
        if (aligned < limit) {
            w8_u = aligned;
            m_st32(m, c_hdr + 0x98u, w8_u);
        }
    }
#endif
    uint32_t w10_u = w8_cap - w8_u;
    uint32_t w25   = ((w10_u >> 25) == 0u) ? w10_u : 0x02000000u;

    uint32_t w11_u = m_ld32(m, c_hdr + 0xa8u);
    int32_t  w12_s = (int32_t)(m_ld32(m, c_hdr + 0xacu) - w11_u);

    uint32_t w20_o = m_ld32(m, b_ent + 0x00u) + w8_u;
    uint32_t w28_o = m_ld32(m, b_ent + 0x04u);
    uint64_t x21_o = m_ld64(m, b_ent + 0x08u);
    uint64_t x22_o = m_ld64(m, b_ent + 0x10u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 (A3) + Wave Q11 (Cut #6a): Inline 0x029cdba0 (setControlBuffer) + 0x029cdc70
    // (setCommandBuffer) + 0x029c33b0 (DrawContext link) + 0x029cddb0 (DisplayList::beginDisplayList)
    // directly inside RenderDLManager::beginDL — ZERO nested HLE calls, ZERO redundant loads/checks!
    uint32_t cmd_sz = (x21_o == 0ull) ? 0u : w25;
    uint8_t  fl258  = (uint8_t)(m_ld8(m, x24 + 0x258u) & 0xf4u);
    {
        uint64_t ctrl_ptr = m_ld64(m, c_hdr + 0xa0u) + (uint64_t)w11_u;
        if (__builtin_expect(ctrl_ptr != 0ull, 1)) {
            fl258 |= 8u;
            m_st64(m, x24 + 0x38u,  ctrl_ptr);
            m_st32(m, x24 + 0x248u, (uint32_t)w12_s);
        } else {
            m_st64(m, x24 + 0x38u,  ((uint64_t)x24 + 0x47ull) & ~7ull);
            m_st32(m, x24 + 0x248u, 0x200u);
        }
        m_st32(m, x24 + 0x24cu, 0u);
        m_st32(m, x24 + 0x20u,  cmd_sz);
        m_st32(m, x24 + 0x08u,  w20_o);
        m_st32(m, x24 + 0x0cu,  w28_o);
        m_st64(m, x24 + 0x10u,  x21_o);
        m_st64(m, x24 + 0x18u,  x22_o);
        m_st32(m, x24 + 0x24u,  0u);
    }

    // Wave Q4 (J4) + Wave Q8: Inline 0x02a29310 (14 insns): call name1->assureTerminationImpl_()
    // (fast-pathing static ret stub 0x010019c0 on sead::SafeStringBase<char> WITHOUT reading
    // guest .text below GUEST_LO 0x03200000 on Real Wii U!) and store name1->mStringTop.
    (void)x3;
    if (__builtin_expect(x23 != 0ull, 1)) {
        uint32_t svt = m_ldp32(m, (uint32_t)x23);
        if (__builtin_expect(svt != 0u, 1)) {
            uint64_t vfn = m_ld64(m, svt + 0x18u);
            if (__builtin_expect(vfn != 0ull && vfn != 0x010019c0ull &&
                                 !(vfn >= 0x03200000ull && vfn < 0x03900000ull &&
                                   (vfn & 3ull) == 0ull && m_ld32(m, (uint32_t)vfn) == 0xd65f03c0u), 0)) {
                c->x[0] = x23;
                t36_call(c, vfn, 0x02a29334ull);
            }
        }
        m_st64(m, x24 + 0x28u, m_ld64(m, (uint32_t)x23 + 8u));
    }

    m_st8(m,  x24 + 0x278u, (uint8_t)core);
    m_st64(m, x24 + 0x260u, 0ull);
    m_st32(m, x24 + 0x25cu, w4);

    // Wave Q5 (A3): Skip rt_ticks() on beginDL when agl::lyr profiler flag (mgr+0x112 & 4) == 0!
    uint8_t b112 = m_ld8(m, x19 + 0x112u);
    m_st64(m, x24 + 0x268u, ((b112 & 4u) != 0u) ? t36_get_system_tick(c, 0x02a29ca8ull) : 0ull);

    // Wave Q11 (Cut #6a): Inline 0x029c33b0 (DrawContext::setDisplayList) directly!
    {
        uint64_t prev = m_ld64(m, (uint32_t)x1 + 0xf0u);
        if (__builtin_expect(prev != 0ull, 0)) {
            m_st64(m, (uint32_t)prev + 0x30u, 0ull);
        }
        m_st64(m, (uint32_t)x1 + 0xf0u, (uint64_t)x24);
        if (__builtin_expect(x24 != 0u, 1)) {
            m_st64(m, x24 + 0x30u, x1);
        } else {
            uint32_t g1 = m_ldp32(m, m_ldp32(m, 0x042e7ad8u));
            m_st64(m, (uint32_t)x1 + 0xc0u, m_ld64(m, g1 + 0x40u));
        }
    }

    fl258 = ((b112 & 4u) != 0u) ? (uint8_t)(fl258 | 0x10u) : (uint8_t)(fl258 & 0xefu);
    m_st8(m, x24 + 0x258u, fl258);

#ifdef __WIIU__
    // Wave Q11 (Cut #6a): Inline 0x029cddb0 (agl::DisplayList::beginDisplayList) directly using
    // in-register x1 (p30), x21_o, w20_o, cmd_sz, fl258 (w24c == 0 known!) + nvn_cmdbuf_begin_dl_fast!
    if (__builtin_expect(x24 != 0u, 1)) {
        uint32_t fast_ok = t36_ld32_relaxed(&s_t36_begin_dl_fast_ok);
        if (__builtin_expect(fast_ok == 0u, 0)) {
            if (t36_check_got_va(m, 0x043186b8u, &s_slot_nvnCommandBufferInitialize,            s_va_nvnCommandBufferInitialize) &&
                t36_check_got_va(m, 0x043186d0u, &s_slot_nvnCommandBufferSetMemoryCallback,     s_va_nvnCommandBufferSetMemoryCallback) &&
                t36_check_got_va(m, 0x043186d8u, &s_slot_nvnCommandBufferSetMemoryCallbackData, s_va_nvnCommandBufferSetMemoryCallbackData) &&
                t36_check_got_va(m, 0x043186f0u, &s_slot_nvnCommandBufferAddControlMemory,      s_va_nvnCommandBufferAddControlMemory) &&
                t36_check_got_va(m, 0x043186e8u, &s_slot_nvnCommandBufferAddCommandMemory,      s_va_nvnCommandBufferAddCommandMemory) &&
                t36_check_got_va(m, 0x04318728u, &s_slot_nvnCommandBufferBeginRecording,        s_va_nvnCommandBufferBeginRecording)) {
                t36_st32_relaxed(&s_t36_begin_dl_fast_ok, 1u);
                fast_ok = 1u;
            }
        }
        if (__builtin_expect(fast_ok != 0u, 1)) {
            uint64_t x20          = x1 + 0x110ull;
            m_st64(m, (uint32_t)x1 + 0xc0u, x20);
            uint32_t g_dlmgr_slot = t36_nvn_resolve_slot(m, 0x0430dda0u, &s_t36_dlmgr_got_slot);
            uint32_t g_dlmgr      = m_ldp32(m, g_dlmgr_slot);
            (void)t36_atomic_fetch_add32(c, g_dlmgr + 0x644u, 1u);
            uint32_t w3 = (cmd_sz > 0x200u) ? cmd_sz : 0x200u;
            nvn_cmdbuf_begin_dl_fast(c, x20,
                                     m_ld64(m, 0x04319bb0u), (uint64_t)x24,
                                     x21_o, (uint64_t)w20_o, w3);
            m_st8(m, x24 + 0x258u, (uint8_t)(fl258 | 4u));
            c->x[0]  = (uint64_t)(uint32_t)w26;
            c->x[30] = saved_lr;
            c->sp    = saved_sp;
            return;
        }
    }
#else
    (void)cmd_sz;
#endif

    c->x[0] = (uint64_t)x24;
    t36_call_weak(c, hle_game_029cddb0, 0x029cddb0ull, 0x02a29cdcull);

    c->x[0]  = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(uint32_t)w26 : 0xffffffffull;
    c->x[30] = saved_lr;
    c->sp    = saved_sp;
#else
    c->x[0] = (uint64_t)x24;
    c->x[1] = m_ld64(m, c_hdr + 0xa0u) + (uint64_t)w11_u;
    c->x[2] = (uint64_t)(int64_t)w12_s;
    t36_call_weak(c, hle_game_029cdba0, 0x029cdba0ull, 0x02a29c6cull);

    m_st32(m, sp32 + 0x20u, w20_o);
    m_st32(m, sp32 + 0x24u, w28_o);
    m_st64(m, sp32 + 0x28u, x21_o);
    m_st64(m, sp32 + 0x30u, x22_o);
    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)(sp32 + 0x20u);
    c->x[2] = (uint64_t)w25;
    t36_call_weak(c, hle_game_029cdc70, 0x029cdc70ull, 0x02a29c84ull);

    c->x[0] = (uint64_t)x24;
    c->x[1] = x23;
    c->x[2] = x3;
    t36_call(c, 0x02a29310ull, 0x02a29c94ull);

    m_st8(m,  x24 + 0x278u, (uint8_t)core);
    m_st64(m, x24 + 0x260u, 0ull);
    m_st32(m, x24 + 0x25cu, w4);

    m_st64(m, x24 + 0x268u, t36_get_system_tick(c, 0x02a29ca8ull));

    c->x[0] = x1;
    c->x[1] = (uint64_t)x24;
    t36_call_weak(c, hle_game_029c33b0, 0x029c33b0ull, 0x02a29cb8ull);

    uint8_t b112 = m_ld8(m, x19 + 0x112u);
    uint8_t b258 = m_ld8(m, x24 + 0x258u);
    m_st8(m, x24 + 0x258u, ((b112 & 4u) != 0u) ? (uint8_t)(b258 | 0x10u) : (uint8_t)(b258 & 0xefu));

    c->x[0] = (uint64_t)x24;
    t36_call_weak(c, hle_game_029cddb0, 0x029cddb0ull, 0x02a29cdcull);

    c->x[0]  = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(uint32_t)w26 : 0xffffffffull;
    c->x[30] = saved_lr;
    c->sp    = saved_sp;
#endif
}

// 0x02a29d10 (44 insns): agl::lyr::RenderDLManager::endDL
ACNH_HOT void hle_game_02a29d10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  w20 = (int32_t)c->x[1];

    int32_t core = t36_get_sead_core_id(c, 0x02a29d38ull, 0x02a29d48ull);

    uint32_t dl_n = m_ld32(m, x19 + 0x100u);
    uint32_t dl_a = m_ldp32(m, x19 + 0x108u);
    uint32_t dl   = (dl_n > (uint32_t)w20) ? (dl_a + (uint32_t)(w20 * 0x398)) : dl_a;

    c->x[0] = (uint64_t)dl;
    t36_call_weak(c, hle_game_029cdee0, 0x029cdee0ull, 0x02a29d70ull);
    uint32_t used = (uint32_t)c->x[0];

    uint32_t c_hdr = x19 + (uint32_t)(core * 0x28);
    uint32_t n98   = (m_ld32(m, c_hdr + 0x98u) + used + 3u) & 0xfffffffcu;
    m_st32(m, c_hdr + 0x98u, n98);
    uint32_t na8   = (m_ld32(m, c_hdr + 0xa8u) + m_ld32(m, dl + 0x24cu) + 7u) & 0xfffffff8u;
    m_st32(m, c_hdr + 0xa8u, na8);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 (A3): Skip rt_ticks() on endDL when agl::lyr profiler flag (mgr+0x112 & 4) == 0!
    m_st64(m, dl + 0x270u, ((m_ld8(m, x19 + 0x112u) & 4u) != 0u)
                            ? t36_get_system_tick(c, 0x02a29da8ull) : 0ull);
#else
    m_st64(m, dl + 0x270u, t36_get_system_tick(c, 0x02a29da8ull));
#endif

    c->x[0] = (uint64_t)dl;
}

// 0x02a28650 (29 insns): agl::lyr::RenderDisplay::drawDebugLayer_
ACNH_HOT void hle_game_02a28650(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x1e0ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)sp32;
    t36_call_self(c, hle_game_029c3350, 0x029c3350ull, 0x02a28678ull);

    if ((0x1040u & ~m_ld32(m, x20 + 0x710u)) == 0u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = x19;
        c->x[3] = 4ull;
        c->x[4] = 0ull;
        c->x[5] = 1ull;
        c->x[6] = (uint64_t)(w21 + 1u);
        t36_call_weak(c, hle_game_02a27fe0, 0x02a27fe0ull, 0x02a286a8ull);
    }

    c->x[0] = (uint64_t)sp32;
    t36_call_self(c, hle_game_029c33f0, 0x029c33f0ull, 0x02a286b0ull);
    c->sp = saved_sp;
}

// 0x02a28730 (87 insns): agl::lyr::RenderDisplay::calcGPU
ACNH_HOT void hle_game_02a28730(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x260ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)(sp32 + 0x70u);
    t36_call_self(c, hle_game_029c3350, 0x029c3350ull, 0x02a2875cull);

    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t nm_ptr = m_ld64(m, m_ldp32(m, 0x042d07a8u) + 8u);
    m_st64(m, sp32 + 0x60u, str_vt);
    m_st64(m, sp32 + 0x68u, 0x039b2eb0ull); // "GPU"
    m_st64(m, sp32 + 0x08u, str_vt);
    m_st64(m, sp32 + 0x10u, nm_ptr);

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t dl_mgr_g = m_ldp32(m, x19 + 0x6d8u);
        int32_t  core_g   = t36_get_sead_core_id(c, 0x02a29bc4ull, 0x02a29bd4ull);
        t36_pin_serial_layer_cmd_pos(m, dl_mgr_g, core_g, m_ld32(m, x20 + 0x94u) & 0xFu);
    }
#endif
    c->x[0] = m_ld64(m, x19 + 0x6d8u);
    c->x[1] = (uint64_t)(sp32 + 0x70u);
    c->x[2] = (uint64_t)(sp32 + 0x08u);
    c->x[3] = (uint64_t)(sp32 + 0x60u);
    c->x[4] = (uint64_t)w21;
    t36_call_self(c, hle_game_02a29b80, 0x02a29b80ull, 0x02a2879cull);
    uint32_t dl_idx = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp32 + 0x08u);
    c->x[1] = (uint64_t)(sp32 + 0x70u);
    c->x[2] = (uint64_t)m_ld8(m, x19 + 8u);
    c->x[3] = 0ull;
    c->x[4] = (uint64_t)(x19 + 0x10u);
    c->x[5] = (uint64_t)((m_ld32(m, x19 + 0x710u) >> 3) & 1u);
    c->x[6] = (uint64_t)x20;
    t36_call_self(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a287c4ull);

    c->x[0] = (uint64_t)x20;
    t36_call(c, m_ld64(m, m_ldp32(m, x20) + 0x20u), 0x02a287d4ull);
    int32_t n_pass = (int32_t)(uint32_t)c->x[0];
    m_st32(m, sp32 + 8u, 0u);
    if (n_pass >= 1) {
        int32_t pi = 0;
        do {
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(uint32_t)pi;
            t36_call(c, m_ld64(m, m_ldp32(m, x20) + 0x78u), 0x02a287f8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x20;
                c->x[1] = (uint64_t)(sp32 + 8u);
                t36_call_weak(c, hle_game_02a26100, 0x02a26100ull, 0x02a28808ull);
            }
            pi = (int32_t)m_ld32(m, sp32 + 8u) + 1;
            m_st32(m, sp32 + 8u, (uint32_t)pi);
        } while (pi < n_pass);
    }

    c->x[0] = m_ld64(m, x19 + 0x6d8u);
    c->x[1] = (uint64_t)dl_idx;
    t36_call_self(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a28828ull);
    uint32_t dl = (uint32_t)c->x[0];

    if ((m_ld8(m, dl + 0x258u) & 1u) != 0u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)m_ld32(m, dl + 0x24u);
        t36_call_self(c, hle_game_02a250d0, 0x02a250d0ull, 0x02a28840ull);
        m_st64(m, dl + 0x260u, (uint64_t)x20);
        if ((m_ld8(m, x20 + 0x89u) & 4u) != 0u) {
            int32_t  slot = (int32_t)t36_atomic_fetch_add32(c, x19 + 0xc28u, 1u);
            uint32_t arr  = m_ldp32(m, x19 + 0xc30u);
            m_st64(m, arr + (uint32_t)((int64_t)slot << 3), (uint64_t)dl);
        }
    }

    c->x[0] = (uint64_t)(sp32 + 0x70u);
    t36_call_self(c, hle_game_029c33f0, 0x029c33f0ull, 0x02a28874ull);
    c->sp = saved_sp;
}

// 0x02a29050 (104 insns): Job #3 top dispatcher (agl::lyr::Renderer draw-layer job)
ACNH_HOT ACNH_HOT_O3 void hle_game_02a29050(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t x1  = m_ld64(m, x19 + 0x20u);
    uint32_t w8  = m_ld32(m, x19 + 0x18u);

    if (x1 == 0ull && (w8 | 4u) == 4u) return;
    if (w8 > 4u) return;

    uint32_t disp = m_ldp32(m, x19 + 0x28u);
    switch (w8) {
    case 0u:
        c->x[0] = (uint64_t)disp;
        c->x[1] = x1;
        c->x[2] = (uint64_t)(m_ld32(m, (uint32_t)x1 + 0x94u) * 0x102u + 0xffffu);
        t36_call_weak(c, hle_game_02a282f0, 0x02a282f0ull, c->x[30]);
        return;
    case 1u:
        c->x[0] = (uint64_t)disp;
        c->x[1] = x1;
        c->x[2] = (uint64_t)(m_ld32(m, (uint32_t)x1 + 0x94u) * 0x102u + 0xffffu);
        t36_tail_self(c, hle_game_02a28650, 0x02a28650ull);
        return;
    case 2u:
    case 3u: {
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x200ull);
        c->sp = (uint64_t)sp32;

        uint32_t dl_mgr = m_ldp32(m, disp + 0x6d8u);
        c->x[0] = (uint64_t)(sp32 + 0x20u);
        t36_call_self(c, hle_game_029c3350, 0x029c3350ull,
                      (w8 == 2u) ? 0x02a290fcull : 0x02a29154ull);

        uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp32 + 0x10u, str_vt);
        m_st64(m, sp32 + 0x18u, 0x039d2f6eull); // "agl::lyr::Renderer"
        m_st64(m, sp32 + 0x00u, str_vt);
        m_st64(m, sp32 + 0x08u, (w8 == 2u) ? 0x039c47b5ull : 0x039c8e32ull); // "begin" / "end"

#ifndef GAME_HOT_HLE_STANDALONE
        {
            int32_t core_be = t36_get_sead_core_id(c, 0x02a29bc4ull, 0x02a29bd4ull);
            t36_pin_serial_layer_cmd_pos(m, dl_mgr, core_be, (w8 == 2u) ? 0u : 15u);
        }
#endif
        c->x[0] = (uint64_t)dl_mgr;
        c->x[1] = (uint64_t)(sp32 + 0x20u);
        c->x[2] = (uint64_t)(sp32 + 0x10u);
        c->x[3] = (uint64_t)sp32;
        c->x[4] = (w8 == 2u) ? 0ull : 0x201ffull;
        t36_call_self(c, hle_game_02a29b80, 0x02a29b80ull,
                      (w8 == 2u) ? 0x02a29138ull : 0x02a29194ull);
        uint32_t dl_idx = (uint32_t)c->x[0];

        c->x[0] = m_ld64(m, x19 + 0x28u);
        c->x[1] = (uint64_t)(sp32 + 0x20u);
        if (w8 == 2u) {
            t36_call_weak(c, hle_game_02a27dd0, 0x02a27dd0ull, 0x02a29148ull);
        } else {
            t36_call_self(c, hle_game_02a286d0, 0x02a286d0ull, 0x02a291a4ull);
        }

        c->x[0] = (uint64_t)dl_mgr;
        c->x[1] = (uint64_t)dl_idx;
        t36_call_self(c, hle_game_02a29d10, 0x02a29d10ull, 0x02a291b0ull);
        uint64_t dl = c->x[0];

        c->x[0] = m_ld64(m, x19 + 0x28u);
        c->x[1] = dl;
        c->x[2] = 0ull;
        t36_call_self(c, hle_game_02a27d40, 0x02a27d40ull, 0x02a291c0ull);

        c->x[0] = (uint64_t)(sp32 + 0x20u);
        t36_call_self(c, hle_game_029c33f0, 0x029c33f0ull, 0x02a291c8ull);
        c->sp = saved_sp;
        return;
    }
    case 4u:
        c->x[0] = (uint64_t)disp;
        c->x[1] = x1;
        c->x[2] = (uint64_t)(m_ld32(m, (uint32_t)x1 + 0x94u) + 1u);
        t36_tail_self(c, hle_game_02a28730, 0x02a28730ull);
        return;
    default:
        return;
    }
}

// ============================================================================
// SECTION 7: Job #4 (0x02b4f1a0 thunk + 4 Stage-0 prep callees)
// ============================================================================

// 0x02b4f1a0 (8 insns): Job #4 thunk -> direct tail-call to hle_game_02b4e5c0
ACNH_HOT void hle_game_02b4f1a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t job = (uint32_t)c->x[0];
    if (m_ld32(m, job + 0x18u) != 0u) return;
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042e8290u));
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02b4e5c0(c);
#else
    t36_tailcall(c, 0x02b4e5c0ull);
#endif
}

// 0x02a2a7f0 (291 insns): agl::lyr::Renderer::calc
ACNH_HOT void hle_game_02a2a7f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp32;

    uint32_t cs_va = x20 + 0x4d8u;
    t36_cs_lock(c, cs_va, 0x02a2a81cull);

    uint32_t w8_any = 0u;
    uint32_t n20    = m_ld32(m, x20 + 0x20u);
    if (n20 != 0u) {
        uint32_t arr = m_ldp32(m, x20 + 0x28u);
        for (uint32_t i = 0u; i < n20; i++) {
            uint32_t x11 = m_ldp32(m, arr + (i << 3));
            if (x11 != 0u && (m_ld8(m, x11 + 0x88u) & 0x20u) != 0u) {
                m_st32(m, x20 + 0x190u, m_ld32(m, x20 + 0x190u) | 1u);
                uint16_t h = m_ld16(m, x11 + 0x88u);
                if ((h & 0x800u) != 0u) {
                    h = (uint16_t)(h & 0xffefu);
                    w8_any = 1u;
                    m_st16(m, x11 + 0x88u, h);
                }
                m_st16(m, x11 + 0x88u, (uint16_t)(h & 0xffdfu));
            }
        }
    }

    if ((m_ld32(m, x20 + 0x190u) & 1u) != 0u) {
        uint32_t n20_2 = m_ld32(m, x20 + 0x20u);
        if (n20_2 != 0u && (w8_any & 1u) != 0u) {
            uint32_t arr = m_ldp32(m, x20 + 0x28u);
            for (uint32_t i = 0u; i < n20_2; i++) {
                uint32_t x10 = m_ldp32(m, arr + (i << 3));
                if (x10 != 0u) {
                    uint16_t h = m_ld16(m, x10 + 0x88u);
                    if ((h & 0x800u) == 0u) {
                        m_st16(m, x10 + 0x88u, (uint16_t)(h | 0x10u));
                    }
                }
            }
        }
        m_st32(m, x20 + 0x190u, m_ld32(m, x20 + 0x190u) & 0xfffffffeu);
    }

    uint32_t n10 = m_ld32(m, x20 + 0x10u);
    if (n10 != 0u) {
        uint32_t arr = m_ldp32(m, x20 + 0x18u);
        for (uint32_t i = 0u; i < n10; i++) {
            uint32_t disp = m_ldp32(m, arr + (i << 3));
            uint32_t fl   = m_ld32(m, x20 + 0x190u);
            c->x[0] = (uint64_t)disp;
            c->x[1] = (uint64_t)((fl >> 2) & 1u);
            t36_call_weak(c, hle_game_02a27210, 0x02a27210ull, 0x02a2a904ull);
            disp = m_ldp32(m, arr + (i << 3));
            if ((m_ld8(m, disp + 0x710u) & 0x80u) != 0u) {
                m_st32(m, x20 + 0x190u, m_ld32(m, x20 + 0x190u) | 0x10u);
            }
        }
        uint32_t n10_2 = m_ld32(m, x20 + 0x10u);
        if (n10_2 != 0u) {
            uint32_t arr2 = m_ldp32(m, x20 + 0x18u);
            for (uint32_t i = 0u; i < n10_2; i++) {
                if ((0x8010u & ~m_ld32(m, x20 + 0x190u)) == 0u) {
                    c->x[0] = m_ld64(m, arr2 + (i << 3));
                    t36_call_weak(c, hle_game_02a26ce0, 0x02a26ce0ull, 0x02a2a944ull);
                }
            }
        }
    }

    if ((0x8010u & ~m_ld32(m, x20 + 0x190u)) == 0u) {
        uint32_t n10_3 = m_ld32(m, x20 + 0x10u);
        if (n10_3 != 0u) {
            uint32_t arr3 = m_ldp32(m, x20 + 0x18u);
            for (uint32_t i = 0u; i < n10_3; i++) {
                uint32_t disp = m_ldp32(m, arr3 + (i << 3));
                uint32_t fl   = m_ld32(m, x20 + 0x190u);
                uint64_t x2_p = (m_ld8(m, disp + 8u) != 0u && (fl & 8u) != 0u)
                              ? m_ld64(m, m_ldp32(m, x20 + 0x18u))
                              : 0ull;
                uint32_t w6_a = ((fl & 0x20u) != 0u) ? (uint32_t)m_ld8(m, x20 + 0x53du) : 0xffffffffu;
                m_st8(m, sp32, (uint8_t)((fl >> 13) & 1u));
                c->x[0] = (uint64_t)disp;
                c->x[1] = (uint64_t)m_ld32(m, x20 + 8u);
                c->x[2] = x2_p;
                c->x[3] = (uint64_t)m_ld32(m, x20 + 0x188u);
                c->x[4] = (uint64_t)m_ld8(m, x20 + 0x53cu);
                c->x[5] = (uint64_t)m_ld32(m, x20 + 0x18cu);
                c->x[6] = (uint64_t)w6_a;
                c->x[7] = (uint64_t)((fl >> 11) & 1u);
                t36_call_weak(c, hle_game_02a272f0, 0x02a272f0ull, 0x02a2a9c8ull);
            }
        }
    }

    uint32_t x22 = 0u;
    if (m_ld32(m, x20 + 0x518u) == 1u) {
        x22 = m_ldp32(m, x20 + 0x520u);
        if (x22 != 0u) {
            if ((m_ld8(m, x20 + 0x195u) & 1u) != 0u) {
                uint32_t f8   = m_ld32(m, x22 + 8u);
                uint32_t f114 = m_ld32(m, x22 + 0x114u);
                if (((f8 & 0x20u) != 0u && (f114 & 4u) != 0u) ||
                    ((f8 & 4u) != 0u && (f114 & 0x20u) != 0u)) {
                    int32_t cur = (int32_t)m_ld32(m, x20 + 0x51cu);
                    m_st32(m, x20 + 0x51cu, (cur > 0) ? 0u : (uint32_t)(cur + 1));
                }
            } else {
                m_st32(m, x20 + 0x51cu, 0u);
            }
        }
    }

    uint32_t n23 = m_ld32(m, x20 + 0x20u);
    if (n23 != 0u) {
        uint32_t arr = m_ldp32(m, x20 + 0x28u);
        for (uint32_t i = 0u; i < n23; i++) {
            uint32_t layer = m_ldp32(m, arr + (i << 3));
            if (layer == 0u) continue;
            uint8_t b = m_ld8(m, layer + 0x91u);
            if (b == 0xffu) b = m_ld8(m, layer + 0x90u);
            int32_t s8  = (int32_t)(int8_t)b;
            int32_t cnt = (int32_t)m_ld32(m, x20 + 0x10u);
            uint64_t x1_d = 0ull;
            if (cnt > s8) {
                uint32_t idx = ((uint32_t)cnt > (uint32_t)s8) ? (uint32_t)s8 : 0u;
                x1_d = m_ld64(m, m_ldp32(m, x20 + 0x18u) + (uint32_t)((int64_t)(int32_t)idx << 3));
            }
            c->x[0] = (uint64_t)layer;
            c->x[1] = x1_d;
            c->x[2] = (uint64_t)x22;
            c->x[3] = (uint64_t)m_ld32(m, x20 + 0x51cu);
            c->x[4] = (uint64_t)m_ld8(m, x20 + 0x195u);
            t36_call_weak(c, hle_game_02a25480, 0x02a25480ull, 0x02a2aa74ull);
        }
    }

    if (m_ld32(m, x20 + 0x518u) == 0u && m_ld8(m, x20 + 0x538u) != 0u) {
        m_st8(m, x20 + 0x538u, 0u);
    }

    uint32_t n10_4 = m_ld32(m, x20 + 0x10u);
    if (n10_4 != 0u) {
        uint32_t arr4 = m_ldp32(m, x20 + 0x18u);
        for (uint32_t i = 0u; i < n10_4; i++) {
            uint32_t disp = m_ldp32(m, arr4 + (i << 3));
            uint32_t fl   = m_ld32(m, x20 + 0x190u);
            uint8_t  b195 = m_ld8(m, x20 + 0x195u);
            uint32_t w2_a = ((b195 & 8u) != 0u) ? 0u : ((m_ld8(m, x20 + 0x538u) != 0u) ? 1u : 0u);
            uint32_t w1_a = ((fl & 2u) == 0u) ? 1u : 0u;
            c->x[0] = (uint64_t)disp;
            c->x[1] = (uint64_t)w1_a;
            c->x[2] = (uint64_t)w2_a;
            t36_call_weak(c, hle_game_02a27b50, 0x02a27b50ull, 0x02a2aad0ull);
        }
    }

    {
        uint32_t fl  = m_ld32(m, x20 + 0x190u);
        uint32_t w9  = ((fl & 0x300u) == 0x100u) ? 1u : 0u;
        uint32_t w1a = w9 & w21;
        fl = (w1a != 0u) ? (fl | 0x4000u) : (fl & 0xffffbfffu);
        m_st32(m, x20 + 0x190u, fl);
        uint8_t b172 = m_ld8(m, x20 + 0x172u);
        m_st8(m, x20 + 0x172u, ((fl & 0x10000u) != 0u) ? (uint8_t)(b172 | 4u) : (uint8_t)(b172 & 0xfbu));
        c->x[0] = (uint64_t)(x20 + 0x60u);
        c->x[1] = (uint64_t)w1a;
        t36_call_weak(c, hle_game_02a29a70, 0x02a29a70ull, 0x02a2ab24ull);
    }

    m_st32(m, x20 + 0x190u, (m_ld32(m, x20 + 0x190u) & 0xffffffefu) | 0x100u);
    m_st8(m,  x20 + 0x539u, (uint8_t)(m_ld8(m, x20 + 0x539u) + 1u));

    static const uint32_t k_prof_off[4] = { 0x1a8u, 0x270u, 0x338u, 0x400u };
    uint32_t x23_cnt = m_ldp32(m, 0x04319920u);
    for (int p = 0; p < 4; p++) {
        uint32_t po = x20 + k_prof_off[p];
        c->x[0] = (uint64_t)po;
        t36_call_weak(c, hle_game_029b6380, 0x029b6380ull, 0x02a2ab4cull);
        uint32_t cnt = m_ld32(m, x23_cnt);
        for (uint32_t i = 0u; i < cnt; ) {
            c->x[0] = (uint64_t)po;
            c->x[1] = (uint64_t)i;
            c->x[2] = (uint64_t)m_ld8(m, x20 + 0x53bu);
            t36_call_weak(c, hle_game_029b6290, 0x029b6290ull, 0x02a2ab70ull);
            i++;
            cnt = m_ld32(m, x23_cnt);
        }
    }

    c->sp = saved_sp;
    t36_cs_unlock(c, cs_va, c->x[30]);
}

// 0x02ad0630 (225 insns): gsys::ModelMgr::calcSceneList_
ACNH_HOT void hle_game_02ad0630(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];

    if ((m_ld8(m, x20 + 8u) & 0x80u) != 0u) {
        uint32_t cs1 = x20 + 0x118u;
        t36_cs_lock(c, cs1, 0x02ad066cull);

        uint32_t mode = m_ld32(m, x20 + 0x234u);
        uint32_t head = x20 + 0x158u;
        if (mode == 1u) {
            if ((int32_t)m_ld32(m, x20 + 0x168u) >= 2) {
                int32_t off = (int32_t)m_ld32(m, x20 + 0x16cu);
                c->x[0] = (uint64_t)head;
                c->x[1] = 1ull;
                t36_call(c, 0x02967d30ull, 0x02ad06a4ull);
                uint32_t x23 = (uint32_t)c->x[0];
                while (x23 != head) {
                    uint32_t x24 = m_ldp32(m, x23);
                    uint32_t x26 = m_ldp32(m, x23 + 8u);
                    int32_t  k_p = (int32_t)m_ld32(m, (uint32_t)((int32_t)x24 - off) + 0x2a0u);
                    int32_t  k_c = (int32_t)m_ld32(m, (uint32_t)((int32_t)x23 - off) + 0x2a0u);
                    if ((int32_t)((uint32_t)k_p - (uint32_t)k_c) >= 1) {
                        for (;;) {
                            x24 = m_ldp32(m, x24);
                            if (x24 == head) break;
                            int32_t k2 = (int32_t)m_ld32(m, (uint32_t)((int32_t)x24 - off) + 0x2a0u);
                            if ((int32_t)((uint32_t)k2 - (uint32_t)k_c) <= 0) break;
                        }
                        c->x[0] = (uint64_t)x23;
                        t36_call_weak(c, hle_game_02967c60, 0x02967c60ull, 0x02ad0704ull);
                        c->x[0] = (uint64_t)x24;
                        c->x[1] = (uint64_t)x23;
                        t36_call(c, 0x02967c20ull, 0x02ad0710ull);
                    }
                    x23 = x26;
                }
            }
        } else if (mode == 0u) {
            if ((int32_t)m_ld32(m, x20 + 0x168u) >= 2) {
                c->x[0] = (uint64_t)head;
                c->x[1] = 1ull;
                t36_call(c, 0x02967d30ull, 0x02ad073cull);
                uint32_t x23 = (uint32_t)c->x[0];
                if (x23 != head) {
                    t36_call(c, 0x02ad09c0ull, 0x02ad074cull);
                    int32_t w24 = (int32_t)(uint32_t)c->x[0];
                    while (x23 != head) {
                        uint32_t x26 = m_ldp32(m, x23 + 8u);
                        if (w24 >= 1) {
                            uint32_t x25 = m_ldp32(m, x23);
                            for (;;) {
                                x25 = m_ldp32(m, x25);
                                if (x25 == head) break;
                                t36_call(c, 0x02ad09c0ull, 0x02ad0770ull);
                                if ((int32_t)(uint32_t)c->x[0] <= 0) break;
                            }
                            c->x[0] = (uint64_t)x23;
                            t36_call_weak(c, hle_game_02967c60, 0x02967c60ull, 0x02ad0788ull);
                            c->x[0] = (uint64_t)x25;
                            c->x[1] = (uint64_t)x23;
                            t36_call(c, 0x02967c20ull, 0x02ad0794ull);
                        }
                        x23 = x26;
                    }
                }
            }
        } else if (mode == 2u) {
            if ((int32_t)m_ld32(m, x20 + 0x168u) >= 2) {
                int32_t off = (int32_t)m_ld32(m, x20 + 0x16cu);
                c->x[0] = (uint64_t)head;
                c->x[1] = 1ull;
                t36_call(c, 0x02967d30ull, 0x02ad07c4ull);
                uint32_t x23 = (uint32_t)c->x[0];
                while (x23 != head) {
                    uint32_t x24 = m_ldp32(m, x23);
                    uint32_t x27 = m_ldp32(m, x23 + 8u);
                    uint32_t x25 = (uint32_t)((int32_t)x23 - off);
                    c->x[0] = (uint64_t)(uint32_t)((int32_t)x24 - off);
                    c->x[1] = 0ull;
                    t36_call(c, 0x02ab6cf0ull, 0x02ad07e8ull);
                    float s8 = t36_v_get_f32(c, 0u);
                    c->x[0] = (uint64_t)x25;
                    c->x[1] = 0ull;
                    t36_call(c, 0x02ab6cf0ull, 0x02ad07f8ull);
                    float s0 = t36_v_get_f32(c, 0u);
                    if (s0 > s8) {
                        for (;;) {
                            x24 = m_ldp32(m, x24);
                            if (x24 == head) break;
                            c->x[0] = (uint64_t)(uint32_t)((int32_t)x24 - off);
                            c->x[1] = 0ull;
                            t36_call(c, 0x02ab6cf0ull, 0x02ad0818ull);
                            float s8b = t36_v_get_f32(c, 0u);
                            c->x[0] = (uint64_t)x25;
                            c->x[1] = 0ull;
                            t36_call(c, 0x02ab6cf0ull, 0x02ad0828ull);
                            float s0b = t36_v_get_f32(c, 0u);
                            if (s8b >= s0b) break;
                        }
                        c->x[0] = (uint64_t)x23;
                        t36_call_weak(c, hle_game_02967c60, 0x02967c60ull, 0x02ad0840ull);
                        c->x[0] = (uint64_t)x24;
                        c->x[1] = (uint64_t)x23;
                        t36_call(c, 0x02967c20ull, 0x02ad084cull);
                    }
                    x23 = x27;
                }
            }
        }

        int32_t n1b0 = (int32_t)m_ld32(m, x20 + 0x1b0u);
        if (n1b0 != 0) {
            uint32_t arr = m_ldp32(m, x20 + 0x1b8u);
            for (int32_t i = 0; i < n1b0; i++) {
                uint32_t obj = m_ldp32(m, arr + ((uint32_t)i << 3));
                c->x[0] = (uint64_t)obj;
                t36_call(c, m_ld64(m, m_ldp32(m, obj) + 8u), 0x02ad0878ull);
            }
        }

        uint32_t first = m_ldp32(m, x20 + 0x160u);
        m_st32(m, x20 + 0x1b0u, 0u);
        if (first != head) {
            int32_t  off = (int32_t)m_ld32(m, x20 + 0x16cu);
            uint32_t end = (uint32_t)((int32_t)head - off);
            uint32_t cur = (uint32_t)((int32_t)first - off);
            while (cur != end) {
                int do_add = 1;
                if (m_ld32(m, x20 + 0x234u) == 2u) {
                    if (m_ld64(m, cur + 0x70u) == 0ull) {
                        do_add = 0;
                    } else {
                        c->x[0] = (uint64_t)cur;
                        t36_call(c, 0x02ab6c60ull, 0x02ad08c4ull);
                        uint32_t p70 = m_ldp32(m, cur + 0x70u);
                        if ((uint32_t)c->x[0] != m_ld32(m, p70 + 0x57b0u)) do_add = 0;
                    }
                }
                if (do_add) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)cur;
                    t36_call(c, 0x02ad09d0ull, 0x02ad08e0ull);
                }
                uint32_t nxt = m_ldp32(m, (uint32_t)((int32_t)cur + off) + 8u);
                cur = (uint32_t)((int32_t)nxt - off);
            }
        }

        m_st32(m, x20 + 8u, m_ld32(m, x20 + 8u) & 0xffffff7fu);
        t36_cs_unlock(c, cs1, 0x02ad0908ull);
    }

    uint32_t cs2 = x20 + 0x98u;
    t36_cs_lock(c, cs2, 0x02ad0914ull);
    {
        int32_t n20 = (int32_t)m_ld32(m, x20 + 0x20u);
        if (n20 != 0) {
            uint32_t arr = m_ldp32(m, x20 + 0x28u);
            for (int32_t i = 0; i < n20; i++) {
                uint32_t sc  = m_ldp32(m, arr + ((uint32_t)i << 3));
                int32_t  cnt = (int32_t)m_ld32(m, x20 + 0x10u);
                int32_t  cap = (int32_t)m_ld32(m, x20 + 0x14u);
                if (cnt < cap) {
                    m_st64(m, m_ldp32(m, x20 + 0x18u) + (uint32_t)((int64_t)cnt << 3), (uint64_t)sc);
                    m_st32(m, x20 + 0x10u, m_ld32(m, x20 + 0x10u) + 1u);
                }
                c->x[0] = (uint64_t)sc;
                c->x[1] = 1ull;
                c->x[2] = 0ull;
                t36_call(c, 0x02aeee40ull, 0x02ad0958ull);
            }
        }
        m_st32(m, x20 + 0x20u, 0u);
    }
    t36_cs_unlock(c, cs2, 0x02ad0970ull);

    int32_t n10 = (int32_t)m_ld32(m, x20 + 0x10u);
    if (n10 != 0) {
        uint32_t arr = m_ldp32(m, x20 + 0x18u);
        for (int32_t i = 0; i < n10; i++) {
            c->x[0] = m_ld64(m, arr + ((uint32_t)i << 3));
            c->x[1] = (uint64_t)w19;
            t36_call_weak(c, hle_game_02aeefe0, 0x02aeefe0ull, 0x02ad098cull);
        }
    }
}

// 0x02ad0b70 (67 insns): gsys::ModelMgr::calcActiveScenes_
// Wave Q6: Inlines NSO-verified 0x02aeef50 (34i ModelScene::isActive) and
//          0x02b53b50 (8i EffectMgr memset(g_mgr+0x4f8, 0, 0x1400) when [g_mgr+0x398]!=2).
ACNH_HOT void hle_game_02ad0b70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    float    s8  = t36_v_get_f32(c, 0u);

    uint32_t cs = x19 + 0xd8u;
    t36_cs_lock(c, cs, 0x02ad0b9cull);
    m_st32(m, x19 + 0x30u, 0u);
    {
        int32_t n10 = (int32_t)m_ld32(m, x19 + 0x10u);
        if (n10 != 0) {
            uint32_t arr = m_ldp32(m, x19 + 0x18u);
            for (int32_t i = 0; i < n10; i++) {
                uint32_t sc = m_ldp32(m, arr + ((uint32_t)i << 3));

                // Inlined 0x02aeef50 (34 insns): gsys::ModelScene::isActive
                uint32_t sc_cs = sc + 0x5750u;
                t36_cs_lock(c, sc_cs, 0x02aeef70ull);
                uint32_t is_active = 0u;
                uint32_t n108      = m_ld32(m, sc + 0x108u);
                if (n108 != 0u) {
                    uint32_t p = m_ldp32(m, sc + 0x110u) + 0x3d0u;
                    for (uint32_t k = 0u; k < n108; k++, p += 0x430u) {
                        uint64_t layer64 = m_ld64(m, p);
                        if (layer64 != 0ull) {
                            uint32_t layer = (uint32_t)layer64;
                            if (m_ld8(m, layer + 0x92u) != 0u) {
                                if ((m_ld8(m, layer + 0xaa4u) & 0x10u) == 0u ||
                                    m_ld64(m, layer + 0x230u) == 0ull) {
                                    is_active = 1u;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (is_active == 0u) {
                    is_active = (uint32_t)((m_ld8(m, sc + 0x55e1u) >> 5) & 1u);
                }
                t36_cs_unlock(c, sc_cs, 0x02aeefc8ull);

                if (is_active != 0u) {
                    int32_t cnt = (int32_t)m_ld32(m, x19 + 0x30u);
                    int32_t cap = (int32_t)m_ld32(m, x19 + 0x34u);
                    if (cnt < cap) {
                        m_st64(m, m_ldp32(m, x19 + 0x38u) + (uint32_t)((int64_t)cnt << 3), (uint64_t)sc);
                        m_st32(m, x19 + 0x30u, m_ld32(m, x19 + 0x30u) + 1u);
                    }
                } else {
                    c->x[0] = (uint64_t)sc;
                    t36_call(c, 0x02aeef30ull, 0x02ad0c00ull);
                }
            }
        }
    }
    t36_cs_unlock(c, cs, 0x02ad0c14ull);

    uint32_t g_mgr = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
    if (g_mgr != 0u && m_ld32(m, g_mgr + 0x398u) != 2u) {
        // Inlined 0x02b53b50 (8 insns): memset(g_mgr + 0x4f8, 0, 0x1400)
        memset(m + g_mgr + 0x4f8u, 0, 0x1400u);
    }

    int32_t n30 = (int32_t)m_ld32(m, x19 + 0x30u);
    if (n30 != 0) {
        uint32_t arr = m_ldp32(m, x19 + 0x38u);
        for (int32_t i = 0; i < n30; i++) {
            uint32_t sc = m_ldp32(m, arr + ((uint32_t)i << 3));
            c->x[0] = (uint64_t)sc;
            t36_call_weak(c, hle_game_02af2f70, 0x02af2f70ull, 0x02ad0c44ull);
            c->x[0] = (uint64_t)sc;
            t36_v_set_f32_zero_hi(c, 0u, s8);
            t36_call_weak(c, hle_game_02aef0e0, 0x02aef0e0ull, 0x02ad0c50ull);
        }
    }

    c->x[0] = (uint64_t)(x19 + 0x50u);
    c->x[1] = (uint64_t)(x19 + 0x30u);
    t36_tail_weak(c, hle_game_02ad1a50, 0x02ad1a50ull);
}

// 0x02b48ea0 (264 insns): gsys::SystemTask::calcDebugModel_
ACNH_HOT void hle_game_02b48ea0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042e8aa0u));
    int32_t  n12 = (int32_t)m_ld32(m, mgr + 0x10u);
    int skip_ac1140 = 0;

    if (n12 >= 1) {
        uint32_t arr = m_ldp32(m, mgr + 0x18u);
        uint64_t cur = m_ld64(m, x19 + 8u);
        int found = 0;
        for (int32_t i = 0; i < n12; i++) {
            if (m_ld64(m, arr + ((uint32_t)i << 3)) == cur) {
                found = 1;
                break;
            }
        }
        if (!found) {
            uint64_t first = m_ld64(m, arr);
            if (cur != first) {
                m_st64(m, x19 + 8u, first);
                uint32_t p790 = m_ldp32(m, m_ldp32(m, 0x0431a790u));
                if (p790 == 0u) {
                    skip_ac1140 = 1;
                } else {
                    m_st64(m, p790 + 0x18u, first);
                    c->x[0] = (uint64_t)p790;
                    t36_call(c, 0x02ac11b0ull, 0x02b48f68ull);
                }
            }
        }
    } else {
        if (m_ld64(m, x19 + 8u) != 0ull) {
            m_st64(m, x19 + 8u, 0ull);
            uint32_t p790 = m_ldp32(m, m_ldp32(m, 0x0431a790u));
            if (p790 == 0u) {
                skip_ac1140 = 1;
            } else {
                m_st64(m, p790 + 0x18u, 0ull);
                c->x[0] = (uint64_t)p790;
                t36_call(c, 0x02ac11b0ull, 0x02b48f68ull);
            }
        }
    }

    if (!skip_ac1140) {
        uint32_t p790 = m_ldp32(m, m_ldp32(m, 0x0431a790u));
        if (p790 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave M: Verified 0x02ac1140 early-out: skips CS lock/unlock + rt_call when
            // [p790 + 0x18] == 0 or ([*(u32*)0x0431a798] & 1) != 0!
            uint32_t fl798 = m_ldp32(m, 0x0431a798u);
            if (__builtin_expect(m_ld64(m, p790 + 0x18u) != 0ull &&
                                 (fl798 == 0u || (m_ld8(m, fl798) & 1u) == 0u), 0))
#endif
            {
                c->x[0] = (uint64_t)p790;
                c->x[1] = (uint64_t)(w20 & 1u);
                t36_call(c, 0x02ac1140ull, 0x02b48f80ull);
            }
        }
    }

    uint32_t x21 = m_ldp32(m, x19 + 0x878u);
    if (x21 != 0u) {
        uint64_t x22 = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x042d4d60u)) + 0x58u);
        c->x[0] = (uint64_t)(sp32 + 0x20u);
        t36_call(c, 0x02ab57d0ull, 0x02b48fa0ull);

        m_st32(m, sp32 + 0x24u, 8u);
        m_st64(m, sp32 + 0x08u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x10u, 0x039bf472ull);
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)(sp32 + 0x08u);
        c->x[2] = (uint64_t)(sp32 + 0x20u);
        c->x[3] = x22;
        c->x[4] = 0ull;
        t36_call(c, 0x02ab5ae0ull, 0x02b48fd8ull);
        m_st64(m, x19 + 0x880u, c->x[0]);

        c->x[0] = (uint64_t)(sp32 + 0x08u);
        t36_call(c, 0x02ab8c20ull, 0x02b48fe4ull);
        m_st32(m, sp32 + 0x0cu, 0x0cu);
        m_st64(m, sp32 + 0x38u, (uint64_t)x21);
        c->x[0] = m_ld64(m, x19 + 0x880u);
        c->x[1] = (uint64_t)(sp32 + 0x38u);
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)(sp32 + 0x08u);
        c->x[4] = x22;
        t36_call(c, 0x02ab6670ull, 0x02b49008ull);

        uint32_t am = m_ldp32(m, m_ldp32(m, x19 + 0x880u) + 0x50u);
        if ((int32_t)m_ld32(m, am + 0x80u) >= 1) {
            uint32_t p40 = m_ldp32(m, am + 0x40u);
            if (m_ld32(m, p40) != 0u || m_ld64(m, p40 + 8u) != 0ull) {
                c->x[0] = (uint64_t)am;
                c->x[1] = (uint64_t)p40;
                c->x[2] = 0ull;
                c->x[3] = 0ull;
                t36_call(c, 0x02abc6f0ull, 0x02b49040ull);
            }
        }

        static const uint32_t k_types[6] = { 2u, 1u, 0u, 3u, 4u, 5u };
        uint32_t w22 = 0u;
        for (int t = 0; t < 6; t++) {
            c->x[0] = (uint64_t)am;
            c->x[1] = (uint64_t)k_types[t];
            t36_call(c, 0x02abd9a0ull, 0x02b4904cull);
            if ((int32_t)(uint32_t)c->x[0] >= 1) {
                c->x[0] = (uint64_t)am;
                c->x[1] = (uint64_t)w22;
                c->x[2] = (uint64_t)k_types[t];
                t36_v_set_f32_zero_hi(c, 0u, 0.0f);
                t36_call(c, 0x02abddf0ull, 0x02b49068ull);
                w22++;
            }
        }

        if ((int32_t)m_ld32(m, am + 0xb0u) >= 1) {
            c->x[0] = (uint64_t)am;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t36_call(c, 0x02abce20ull, 0x02b49178ull);
        }

        uint64_t sc = m_ld64(m, x19 + 8u);
        if (sc != 0ull) {
            c->x[0] = m_ld64(m, x19 + 0x880u);
            c->x[1] = sc;
            t36_call_weak(c, hle_game_02ab6310, 0x02ab6310ull, 0x02b49188ull);
        }
        m_st64(m, x19 + 0x878u, 0ull);
    }

    uint32_t mdl = m_ldp32(m, x19 + 0x880u);
    if (mdl != 0u && m_ld64(m, mdl + 0x70u) != 0ull) {
        uint32_t am = m_ldp32(m, mdl + 0x50u);
        int32_t n38 = (int32_t)m_ld32(m, am + 0x38u);
        if (n38 >= 1) {
            uint32_t off22 = 0u;
            for (int32_t i = 0; i < n38; i++, off22 += 0xb8u) {
                uint32_t arr = m_ldp32(m, am + 0x40u);
                uint32_t ent = ((uint32_t)i < (uint32_t)n38) ? (arr + off22) : arr;
                uint32_t w10 = m_ld32(m, ent);
                if (w10 <= 0xfffeffffu && (w10 & 0xffffu) != 0xffffu) {
                    uint32_t x25 = m_ldp32(m, ent + 0x20u);
                    float s0 = m_ldf32(m, x25) + 1.0f;
                    float s1 = m_ldf32(m, x25 + 4u);
                    float s2 = m_ldf32(m, x25 + 8u);
                    uint64_t fn = m_ld64(m, x25 + 0x10u);
                    c->x[0] = m_ld64(m, x25 + 0x18u);
                    t36_v_set_f32_zero_hi(c, 0u, s0);
                    t36_v_set_f32_zero_hi(c, 1u, s1);
                    t36_v_set_f32_zero_hi(c, 2u, s2);
                    t36_call(c, fn, 0x02b491fcull);
                    m_stf32(m, x25, t36_v_get_f32(c, 0u));
                    n38 = (int32_t)m_ld32(m, am + 0x38u);
                }
            }
        }

        int32_t n48 = (int32_t)m_ld32(m, am + 0x48u);
        if (n48 >= 1) {
            uint32_t off23 = 0u;
            for (int32_t i = 0; i < n48; i++, off23 += 0x30u) {
                uint32_t arr = m_ldp32(m, am + 0x50u);
                uint32_t ent = ((uint32_t)i < (uint32_t)n48) ? (arr + off23) : arr;
                uint32_t w10 = m_ld32(m, ent);
                if (w10 <= 0xfffeffffu && (w10 & 0xffffu) != 0xffffu) {
                    uint32_t p8 = m_ldp32(m, m_ldp32(m, ent + 0x10u) + 8u);
                    float    s0 = m_ldf32(m, p8) + 1.0f;
                    c->x[0] = (uint64_t)am;
                    c->x[1] = (uint64_t)(uint32_t)i;
                    t36_v_set_f32_zero_hi(c, 0u, s0);
                    t36_call(c, 0x02abe120ull, 0x02b49274ull);
                    n48 = (int32_t)m_ld32(m, am + 0x48u);
                }
            }
        }

        c->x[0] = m_ld64(m, x19 + 0x880u);
        c->x[1] = 3ull;
        t36_call(c, 0x02ab8440ull, 0x02b49294ull);

        if ((w20 & 1u) != 0u) {
            c->x[0] = m_ld64(m, x19 + 0x880u);
            t36_call_weak(c, hle_game_02ab8640, 0x02ab8640ull, 0x02b492a0ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// SECTION 8: Job #5 (0x02c6fea0 delegate thunk + 8 Field/Actor/Audio callees)
// ============================================================================

// 0x01029090 (27 insns): Actor::calcPostUpdate
ACNH_HOT void hle_game_01029090(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];

    if ((m_ld32(m, x0 + 0x248u) & 0x8000u) == 0u) return;
    if ((m_ld32(m, x0 + 0x248u) & 2u) != 0u) return;

    uint32_t head  = x0 + 0xa8u;
    uint32_t first = m_ldp32(m, x0 + 0xb0u);
    if (first == head) return;

    int32_t  off = (int32_t)m_ld32(m, x0 + 0xbcu);
    uint32_t end = (uint32_t)((int32_t)head - off);
    uint32_t cur = (uint32_t)((int32_t)first - off);
    while (cur != end) {
        c->x[0] = (uint64_t)cur;
        t36_call_weak(c, hle_game_010322f0, 0x010322f0ull, 0x010290d8ull);
        uint32_t nxt = m_ldp32(m, (uint32_t)((int32_t)cur + off) + 8u);
        cur = (uint32_t)((int32_t)nxt - off);
    }
}

// 0x0104ac30 (20 insns): ActorMgr::calcPostUpdateJob
ACNH_HOT void hle_game_0104ac30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de0u));
    if (m_ld32(m, mgr + 0x5d0u) != 2u) return;
    int32_t n = (int32_t)m_ld32(m, mgr + 0x260u);
    if (n == 0) return;
    uint32_t arr = m_ldp32(m, mgr + 0x268u);
    for (int32_t i = 0; i < n; i++) {
        c->x[0] = m_ld64(m, arr + ((uint32_t)i << 3));
        t36_call_self(c, hle_game_01029090, 0x01029090ull, 0x0104ac6cull);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
static volatile uint32_t s_t36_last_tile_edit_frame = 0u;

ACNH_ALWAYS_INLINE int32_t t36_asr32(int32_t v, uint32_t sh) {
    uint32_t s = sh & 31u;
    if (s == 0u) return v;
    if (v < 0) return (int32_t)(~((~(uint32_t)v) >> s));
    return (int32_t)((uint32_t)v >> s);
}
#endif

// 0x0156b470 (57 insns): FieldUnitDirtyQueue::flush
ACNH_HOT void hle_game_0156b470(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];

    uint32_t w21 = m_ld32(m, x20 + 0x70u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (w21 != 0u) {
        s_t36_last_tile_edit_frame = acnh_perf_get_frame_count32();
        uint64_t saved_sp = c->sp;
        uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
        c->sp = (uint64_t)sp32;

        for (uint32_t w22 = 0u; w22 < w21; w22++) {
            int32_t  cap  = (int32_t)m_ld32(m, x20 + 0x68u);
            int32_t  head = (int32_t)m_ld32(m, x20 + 0x6cu);
            uint32_t buf  = m_ldp32(m, x20 + 0x60u);
            int32_t  sum  = (int32_t)w22 + head;
            int32_t  idx  = (sum < cap) ? sum : (sum - cap);
            uint32_t pair = buf + (uint32_t)((int64_t)idx << 2);

            int32_t px = (int32_t)(int16_t)m_ld16(m, pair);
            int32_t py = (int32_t)(int16_t)m_ld16(m, pair + 2u);
            int32_t cell_i = (int32_t)m_ld32(m, x20 + 0x18u) * py + px;

            m_st64(m, sp32, m_ld64(m, x20 + 0x10u));
            uint8_t b8 = m_ld8(m, x20 + 8u);
            m_st8(m, sp32 + 8u, (uint8_t)(b8 & 1u));
            m_st8(m, sp32 + 9u, (uint8_t)((b8 >> 1) & 1u));

            uint32_t c_cap = m_ld32(m, x20 + 0x30u);
            uint32_t c_arr = m_ldp32(m, x20 + 0x38u);
            uint32_t cell  = (c_cap > (uint32_t)cell_i) ? (c_arr + (uint32_t)(cell_i * 0x68)) : c_arr;

            c->x[0] = (uint64_t)cell;
            c->x[1] = (uint64_t)sp32;
            t36_call(c, 0x01568a50ull, 0x0156b510ull);

            uint32_t p90 = m_ldp32(m, x20 + 0x90u);
            if (p90 != 0u) {
                c->x[0] = (uint64_t)p90;
                c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, pair);
                c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, pair + 2u);
                t36_call(c, 0x01545d30ull, 0x0156b524ull);
            }
        }
        c->sp = saved_sp;
    }

    // Wave Q13: Exact inlined 0x0156c810 (BitSet::clearAll 0x0266a0a0 + zero [x20+0x6c..0x73]).
    // Eliminates 50x/f cold main_p1 -> hot_0 -> hle_memset bounce; when w21 == 0 and bitset
    // guard (+0xc == 0) & words are already zero, skips memset stores completely (0-ULP exact!).
    {
        uint32_t bs_buf = m_ldp32(m, x20 + 0x50u);
        if (bs_buf != 0u) {
            uint32_t w8  = m_ld32(m, x20 + 0x58u);
            uint32_t w9  = w8 - 1u;
            int32_t  sel = ((int32_t)w9 < 0) ? (int32_t)(w8 + 0x1eu) : (int32_t)w9;
            int32_t  nw  = t36_asr32(sel, 5u) + 1;
            if (nw > 0) {
                uint32_t nwords = (uint32_t)nw;
                uint8_t *p = m + bs_buf;
                if (w21 != 0u || m_ld32(m, x20 + 0x5cu) != 0u) {
                    memset(p, 0, (size_t)(nwords << 2));
                } else {
                    uint32_t k = 0u;
                    while (k + 4u <= nwords) {
                        const acnh_u32u *wp = (const acnh_u32u *)(p + (k << 2));
                        if ((wp[0] | wp[1] | wp[2] | wp[3]) != 0u) {
                            memset(p + (k << 2), 0, (size_t)((nwords - k) << 2));
                            k = nwords;
                            break;
                        }
                        k += 4u;
                    }
                    for (; k < nwords; k++) {
                        if (*(const acnh_u32u *)(p + (k << 2)) != 0u) {
                            memset(p + (k << 2), 0, (size_t)((nwords - k) << 2));
                            break;
                        }
                    }
                }
            }
        }
        if (m_ld64(m, x20 + 0x6cu) != 0ull) {
            m_st64(m, x20 + 0x6cu, 0ull);
        }
    }
#else
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    for (uint32_t w22 = 0u; w22 < w21; w22++) {
        int32_t  cap  = (int32_t)m_ld32(m, x20 + 0x68u);
        int32_t  head = (int32_t)m_ld32(m, x20 + 0x6cu);
        uint32_t buf  = m_ldp32(m, x20 + 0x60u);
        int32_t  sum  = (int32_t)w22 + head;
        int32_t  idx  = (sum < cap) ? sum : (sum - cap);
        uint32_t pair = buf + (uint32_t)((int64_t)idx << 2);

        int32_t px = (int32_t)(int16_t)m_ld16(m, pair);
        int32_t py = (int32_t)(int16_t)m_ld16(m, pair + 2u);
        int32_t cell_i = (int32_t)m_ld32(m, x20 + 0x18u) * py + px;

        m_st64(m, sp32, m_ld64(m, x20 + 0x10u));
        uint8_t b8 = m_ld8(m, x20 + 8u);
        m_st8(m, sp32 + 8u, (uint8_t)(b8 & 1u));
        m_st8(m, sp32 + 9u, (uint8_t)((b8 >> 1) & 1u));

        uint32_t c_cap = m_ld32(m, x20 + 0x30u);
        uint32_t c_arr = m_ldp32(m, x20 + 0x38u);
        uint32_t cell  = (c_cap > (uint32_t)cell_i) ? (c_arr + (uint32_t)(cell_i * 0x68)) : c_arr;

        c->x[0] = (uint64_t)cell;
        c->x[1] = (uint64_t)sp32;
        t36_call(c, 0x01568a50ull, 0x0156b510ull);

        uint32_t p90 = m_ldp32(m, x20 + 0x90u);
        if (p90 != 0u) {
            c->x[0] = (uint64_t)p90;
            c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, pair);
            c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, pair + 2u);
            t36_call(c, 0x01545d30ull, 0x0156b524ull);
        }
    }

    c->x[0] = (uint64_t)(x20 + 0x40u);
    t36_call(c, 0x0156c810ull, 0x0156b538ull);
    c->sp = saved_sp;
#endif
}

// 0x0152aad0 (80 insns): FieldScanner::step
ACNH_HOT void hle_game_0152aad0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if ((m_ld8(m, x19 + 8u) & 2u) != 0u) return;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q13 + Wave R2 Eng 7: Gate background FieldScanner::step to 15 Hz on steady-state dense Island
    // (gov >= 3, zero recent tile edits, !cam_cut); wakes immediately on any tile edit, cam-cut,
    // or heap-destroy epoch change (prevents stale-heap pointer aliasing on x19!).
    {
        static uint32_t s_fscan_last_x19   = 0u;
        static uint32_t s_fscan_last_frame = 0u;
        static uint32_t s_fscan_epoch      = 0u;
        uint32_t cur_epoch = rt_heap_destroy_epoch();
        if (__builtin_expect(cur_epoch != s_fscan_epoch, 0)) {
            s_fscan_last_x19   = 0u;
            s_fscan_last_frame = 0u;
            s_fscan_epoch      = cur_epoch;
        }
        uint32_t cur_frame = acnh_perf_get_frame_count32();
        uint32_t last_edit = s_t36_last_tile_edit_frame;
        int no_tile_edits  = (last_edit == 0u || (cur_frame - last_edit) > 2u);
        const uint32_t pf  = t36_perf_flags();
        if (x19 == s_fscan_last_x19 &&
            cur_frame != 0u &&
            (cur_frame - s_fscan_last_frame) < 2u &&
            no_tile_edits &&
            (pf & ACNH_PF_DENSE_ISLAND) != 0u &&
            (acnh_perf_cpu_gov_level() >= 3u || acnh_perf_prop_gov_level() >= 3u) &&
            (pf & ACNH_PF_CAM_CUT_CD) == 0u) {
            return;
        }
        s_fscan_last_x19   = x19;
        s_fscan_last_frame = cur_frame;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1ba8u));
    c->x[1] = 0ull;
    t36_call_weak(c, hle_game_01565070, 0x01565070ull, 0x0152ab0cull);
    uint32_t fld = (uint32_t)c->x[0];
    if (fld == 0u) { c->sp = saved_sp; return; }

    uint32_t x21 = m_ldp32(m, fld + 0xa8u);
    if (x21 == 0u) { c->sp = saved_sp; return; }

    uint32_t x20 = x21 + 8u;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 (A3): Inline 5-insn leaf 0x0156c050 ((max_x+1) - min_x)!
    int32_t w22 = (int32_t)((m_ld32(m, x20 + 0x20u) + 1u) - m_ld32(m, x20 + 0x10u));
#else
    c->x[0] = (uint64_t)x20;
    t36_call(c, 0x0156c050ull, 0x0152ab24ull);
    int32_t w22 = (int32_t)(uint32_t)c->x[0];
#endif

    int32_t w9 = (int32_t)m_ld32(m, x19 + 0x0cu);
    int32_t w8 = (int32_t)m_ld32(m, x19 + 0x10u);
    if (w9 >= 1) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t pt_vtbl = (uint64_t)(m_ldp32(m, 0x042e49e8u) + 0x10u);
#endif
        int32_t w23 = 0;
        do {
            int32_t sum = (int32_t)((uint32_t)w8 + (uint32_t)w23);
            int32_t q;
            if (w22 == 0) q = 0;
            else if (sum == INT32_MIN && w22 == -1) q = INT32_MIN;
            else q = sum / w22;
            int32_t rem = (int32_t)((uint32_t)w23 + ((uint32_t)w8 - (uint32_t)(q * w22)));

#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q5 (A3): Inline 0x01568050 (point ctor) + 0x0156c270 (rect contains) and skip
            // proven pure-ret destructors 0x01547220 / 0x01542fd0 / 0x015681d0 (0x01565530/cb8 hot path)!
            m_st64(m, sp32 + 0x30u, pt_vtbl);
            m_st32(m, sp32 + 0x38u, (uint32_t)rem);
            m_st32(m, sp32 + 0x3cu, (uint32_t)q);
            int in_rect = ((int32_t)m_ld32(m, x20 + 0x10u) <= rem &&
                           rem <= (int32_t)m_ld32(m, x20 + 0x20u) &&
                           (int32_t)m_ld32(m, x20 + 0x14u) <= q &&
                           q <= (int32_t)m_ld32(m, x20 + 0x24u));
            if (in_rect) {
                c->x[8] = (uint64_t)(sp32 + 0x20u);
                c->x[0] = (uint64_t)x21;
                c->x[1] = (uint64_t)(sp32 + 0x30u);
                t36_call(c, 0x01541120ull, 0x0152ab78ull);

                m_st32(m, sp32 + 8u, 0u);
                int32_t idx = (int32_t)m_ld32(m, sp32 + 8u);
                uint32_t elem = ((uint32_t)idx < 2u) ? (sp32 + 0x20u + (uint32_t)(idx * 6)) : (sp32 + 0x20u);
                c->x[8] = (uint64_t)(sp32 + 8u);
                c->x[0] = (uint64_t)elem;
                t36_call(c, 0x01543320ull, 0x0152ab94ull);

                c->x[0] = (uint64_t)(sp32 + 8u);
                t36_call(c, 0x01547860ull, 0x0152ab9cull);
                int32_t delta = (int32_t)(int8_t)(uint8_t)c->x[0];
                m_st32(m, x19 + 0x14u, (uint32_t)((int32_t)m_ld32(m, x19 + 0x14u) + delta));
            }
#else
            c->x[0] = (uint64_t)(sp32 + 0x30u);
            c->x[1] = (uint64_t)(uint32_t)rem;
            c->x[2] = (uint64_t)(uint32_t)q;
            t36_call(c, 0x01568050ull, 0x0152ab58ull);

            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)(sp32 + 0x30u);
            t36_call(c, 0x0156c270ull, 0x0152ab64ull);

            if ((c->x[0] & 1ull) != 0ull) {
                // Note AArch64 indirect result pointer x8!
                c->x[8] = (uint64_t)(sp32 + 0x20u);
                c->x[0] = (uint64_t)x21;
                c->x[1] = (uint64_t)(sp32 + 0x30u);
                t36_call(c, 0x01541120ull, 0x0152ab78ull);

                m_st32(m, sp32 + 8u, 0u);
                int32_t idx = (int32_t)m_ld32(m, sp32 + 8u);
                uint32_t elem = ((uint32_t)idx < 2u) ? (sp32 + 0x20u + (uint32_t)(idx * 6)) : (sp32 + 0x20u);
                c->x[8] = (uint64_t)(sp32 + 8u);
                c->x[0] = (uint64_t)elem;
                t36_call(c, 0x01543320ull, 0x0152ab94ull);

                c->x[0] = (uint64_t)(sp32 + 8u);
                t36_call(c, 0x01547860ull, 0x0152ab9cull);
                int32_t delta = (int32_t)(int8_t)(uint8_t)c->x[0];
                m_st32(m, x19 + 0x14u, (uint32_t)((int32_t)m_ld32(m, x19 + 0x14u) + delta));

                c->x[0] = (uint64_t)(sp32 + 8u);
                t36_call(c, 0x01547220ull, 0x0152abb0ull);

                c->x[0] = (uint64_t)(sp32 + 0x20u);
                t36_call(c, 0x01542fd0ull, 0x0152abb8ull);
            }

            c->x[0] = (uint64_t)(sp32 + 0x30u);
            t36_call(c, 0x015681d0ull, 0x0152abc0ull);
#endif

            w9 = (int32_t)m_ld32(m, x19 + 0x0cu);
            w8 = (int32_t)m_ld32(m, x19 + 0x10u);
            w23++;
        } while (w23 < w9);
    }

    int32_t next_pos = (int32_t)((uint32_t)w8 + (uint32_t)w9);
    m_st32(m, x19 + 0x10u, (uint32_t)next_pos);
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t area_w = (m_ld32(m, x20 + 0x20u) + 1u) - m_ld32(m, x20 + 0x10u);
        uint32_t area_h = (m_ld32(m, x20 + 0x24u) + 1u) - m_ld32(m, x20 + 0x14u);
        int32_t  area   = (int32_t)(area_w * area_h);
        if (next_pos > area) {
            m_st32(m, x19 + 8u, m_ld32(m, x19 + 8u) | 2u);
        }
    }
#else
    c->x[0] = (uint64_t)x20;
    t36_call(c, 0x0156c090ull, 0x0152abe0ull);
    if (next_pos > (int32_t)(uint32_t)c->x[0]) {
        m_st32(m, x19 + 8u, m_ld32(m, x19 + 8u) | 2u);
    }
#endif

    c->sp = saved_sp;
}

// 0x01565530 (40 insns): FieldMgr::calcAsyncJob
ACNH_HOT void hle_game_01565530(Cpu *c) {
    uint8_t *m = c->mem;

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp32;

    t36_call_weak(c, hle_game_01fe8230, 0x01fe8230ull, 0x01565544ull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    m_st32(m, sp32 + 8u, 0x12u);
    c->x[0] = (uint64_t)(sp32 + 8u);
    t36_call_weak(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01565558ull);
    if ((c->x[0] & 1ull) != 0ull) { c->sp = saved_sp; return; }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0600u));
    t36_call(c, 0x01098b40ull, 0x0156556cull);
    if ((c->x[0] & 1ull) == 0ull) { c->sp = saved_sp; return; }

    uint32_t x20 = m_ldp32(m, 0x042d1ba8u);
    for (uint32_t i = 0u; i < 0x32u; i++) {
        c->x[0] = m_ld64(m, x20) + 0x28ull;
        c->x[1] = (uint64_t)i;
        t36_call_weak(c, hle_game_0154f3b0, 0x0154f3b0ull, 0x01565590ull);
        uint32_t u = (uint32_t)c->x[0];
        if (u != 0u) {
            uint64_t q = m_ld64(m, u + 0xb0u);
            if (q != 0ull) {
                c->x[0] = q;
                t36_call_self(c, hle_game_0156b470, 0x0156b470ull, 0x015655a0ull);
            }
        }
    }

    c->x[0] = m_ld64(m, x20) + 0x45f8ull;
    t36_call_self(c, hle_game_0152aad0, 0x0152aad0ull, 0x015655c0ull);
    c->sp = saved_sp;
}

// 0x02b8f130 (42 insns): aal::System::updateAudioFrame_
ACNH_HOT void hle_game_02b8f130(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    int32_t  w20 = (int32_t)c->x[1];

    uint64_t p;
    if ((p = m_ld64(m, x19 + 0x78u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02bfb320ull, 0x02b8f150ull); }
    if ((p = m_ld64(m, x19 + 0x60u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02b86bb0ull, 0x02b8f15cull); }
    if ((p = m_ld64(m, x19 + 0x78u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02bfb430ull, 0x02b8f168ull); }
    if ((p = m_ld64(m, x19 + 0x140u))!= 0ull) { c->x[0] = p; t36_call(c, 0x02c002f0ull, 0x02b8f174ull); }
    if ((p = m_ld64(m, x19 + 0x90u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02b7f2c0ull, 0x02b8f180ull); }
    if ((p = m_ld64(m, x19 + 0x98u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02bb7b80ull, 0x02b8f18cull); }
    if ((p = m_ld64(m, x19 + 0xa0u)) != 0ull) { c->x[0] = p; t36_call(c, 0x02b856c0ull, 0x02b8f198ull); }

    uint64_t g_snd = m_ld64(m, m_ldp32(m, 0x0431b670u));
    if (g_snd != 0ull) {
        c->x[0] = g_snd;
        t36_call(c, 0x02b92380ull, 0x02b8f1acull);
    } else if (w20 >= 1) {
        c->x[0] = (uint64_t)(uint32_t)w20;
        t36_call(c, 0x02c14780ull, 0x02b8f1c0ull);
    }

    m_st32(m, x19 + 0xc8u, m_ld32(m, x19 + 0xc8u) + 1u);
}

// 0x02c98df0 (89 insns): SoundSystem::calcPreUpdate_
ACNH_HOT void hle_game_02c98df0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld32(m, x19 + 0x350u) != 0u) return;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0e80u));
    t36_call(c, 0x02c9f830ull, 0x02c98e24ull);

    uint32_t head = x19 + 0x7a8u;
    uint32_t cur  = m_ldp32(m, x19 + 0x7b0u);
    while (cur != head) {
        c->x[0] = m_ld64(m, cur + 0x10u);
        t36_call_weak(c, hle_game_02c9ed60, 0x02c9ed60ull, 0x02c98e3cull);
        cur = m_ldp32(m, cur + 8u);
    }

    uint8_t  prev = m_ld8(m, x19 + 0x7ecu);
    uint32_t o9f0 = m_ldp32(m, m_ldp32(m, 0x042d09f0u));
    c->x[0] = (uint64_t)o9f0;
    t36_call(c, m_ld64(m, m_ldp32(m, o9f0) + 0x48u), 0x02c98e64ull);
    uint8_t cur_b = (uint8_t)(c->x[0] & 1ull);
    m_st8(m, x19 + 0x7ecu, cur_b);

    if (cur_b != prev) {
        uint64_t x20 = m_ld64(m, x19 + 0x7d8u);
        float s0, s1;
        if (cur_b != 0u) {
            c->x[0] = (uint64_t)(x19 + 0x448u);
            t36_call(c, m_ld64(m, m_ldp32(m, x19 + 0x448u) + 0xf0u), 0x02c98e8cull);
            s0 = m_ldf32(m, (uint32_t)c->x[0]);
            c->x[0] = (uint64_t)(x19 + 0x478u);
            t36_call(c, m_ld64(m, m_ldp32(m, x19 + 0x478u) + 0xf0u), 0x02c98ea0ull);
            s1 = m_ldf32(m, (uint32_t)c->x[0]);
        } else {
            c->x[0] = (uint64_t)(x19 + 0x4a8u);
            t36_call(c, m_ld64(m, m_ldp32(m, x19 + 0x4a8u) + 0xf0u), 0x02c98ec0ull);
            s0 = 1.0f;
            s1 = m_ldf32(m, (uint32_t)c->x[0]);
        }
        c->x[0] = x20;
        t36_v_set_f32_zero_hi(c, 0u, s0);
        t36_v_set_f32_zero_hi(c, 1u, s1);
        t36_call(c, 0x02bb2190ull, 0x02c98ed0ull);
    }

    c->x[0] = m_ld64(m, x19 + 0x7d0u); t36_call_weak(c, hle_game_02bb2040, 0x02bb2040ull, 0x02c98ed8ull);
    c->x[0] = m_ld64(m, x19 + 0x7d8u); t36_call_weak(c, hle_game_02bb2040, 0x02bb2040ull, 0x02c98ee0ull);
    c->x[0] = m_ld64(m, x19 + 0x7e0u); t36_call_weak(c, hle_game_02bb0900, 0x02bb0900ull, 0x02c98ee8ull);

    uint64_t p7c8 = m_ld64(m, x19 + 0x7c8u);
    if (p7c8 != 0ull) {
        c->x[0] = p7c8;
        t36_call(c, 0x02c01f60ull, 0x02c98ef4ull);
    }

    uint32_t oa18 = m_ldp32(m, m_ldp32(m, 0x042d0a18u));
    if (oa18 != 0u) {
        c->x[0] = (uint64_t)oa18;
        t36_call(c, m_ld64(m, m_ldp32(m, oa18) + 0x18u), 0x02c98f10ull);
        if ((uint32_t)c->x[0] == 1u) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0c90u));
            t36_call(c, 0x02cac080ull, 0x02c98f28ull);
        }
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x04300388u));
    t36_call_weak(c, hle_game_02b8f090, 0x02b8f090ull, 0x02c98f38ull);
    m_st32(m, x19 + 0x350u, 1u);
}

// 0x02c99170 (29 insns): SoundSystem::calcAsyncJob
ACNH_HOT void hle_game_02c99170(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = m_ldp32(m, m_ldp32(m, 0x042d0ca0u));

    c->x[0] = (uint64_t)x19;
    t36_call_self(c, hle_game_02c98df0, 0x02c98df0ull, 0x02c99190ull);

    if (m_ld32(m, x19 + 0x350u) == 1u) {
        uint32_t o9f0 = m_ldp32(m, m_ldp32(m, 0x042d09f0u));
        uint32_t w1_a = 1u;
        if (o9f0 != 0u) {
            c->x[0] = (uint64_t)o9f0;
            t36_call(c, m_ld64(m, m_ldp32(m, o9f0) + 0x38u), 0x02c991b8ull);
            w1_a = (uint32_t)c->x[0];
        }
        c->x[0] = m_ld64(m, m_ldp32(m, 0x04300388u));
        c->x[1] = (uint64_t)w1_a;
        t36_call_self(c, hle_game_02b8f130, 0x02b8f130ull, 0x02c991d4ull);
        m_st32(m, x19 + 0x350u, 0u);
    }
}

// 0x02c6fea0 (4 insns): Job #5 delegate thunk -> fast direct dispatch on Wii U
ACNH_HOT void hle_game_02c6fea0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = m_ldp32(m, (uint32_t)c->x[0] + 0x18u);
    uint64_t fn  = m_ld64(m, m_ldp32(m, obj) + 0x20u);
    c->x[0] = (uint64_t)obj;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x0104ac30ull) { hle_game_0104ac30(c); return; }
    if (fn == 0x01565530ull) { hle_game_01565530(c); return; }
    if (fn == 0x02c99170ull) { hle_game_02c99170(c); return; }
#endif
    t36_tailcall(c, fn);
}

// ============================================================================
// SECTION 8B: Wave J Eng 3 — Job #2 Cold main_p7 & Callee HLEs (3 PCs)
//   - 0x029e70d0 (13 insns): agl::lght::LightObj::calcGlobal
//   - 0x02b24a80 (111 insns): gsys::ModelSceneShadow::calcCascadeViews
//   - 0x02b24c40 (306 insns, cold main_p7_007.c!): gsys::ModelSceneShadow::calcStaticBounds
// ============================================================================

// 0x029e70d0 (13 insns): agl::lght::LightObj::calcGlobal
ACNH_HOT void hle_game_029e70d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t fn  = m_ld64(m, m_ldp32(m, x19) + 0x60u);
    t36_call(c, fn, 0x029e70ecull);
    m_st8(m, x19 + 0xb2u, (uint8_t)(m_ld8(m, x19 + 0xb2u) & 0xdfu));
}

// 0x02b24a80 (111 insns): gsys::ModelSceneShadow::calcCascadeViews
ACNH_HOT void hle_game_02b24a80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t p8 = m_ldp32(m, x20 + 8u);
    if (m_ld8(m, p8 + 0xa10u) == 0u ||
        m_ld8(m, p8 + 0x4d0u) == 0u ||
        m_ld8(m, p8 + 0x1660u) != 0u) {
        return;
    }

    uint32_t w24 = (uint32_t)m_ld8(m, x19 + 8u);
    if ((m_ld32(m, x20 + 0x550u) & (1u << (w24 & 31u))) == 0u) {
        return;
    }

    uint32_t cap478 = m_ld32(m, x20 + 0x478u);
    uint32_t arr480 = m_ldp32(m, x20 + 0x480u);
    uint32_t x21    = (cap478 > w24) ? (arr480 + w24 * 0x1010u) : arr480;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave R2 Eng 7: When Clean DepthShadow OFF is active on main view 0 (single-cascade
    // non-cube matching 0x02aa1200 in t53_wave_q4.c), 0x02aa1380 and 0x02b23970 are both
    // skipped while 0x02aa1200 clears D16 to 1.0f white. Skip dead cascade crop (0x02aa2440)
    // and Slot 5..8 frustum rebuild (0x02b27990 + 0x029a7de0 + 0x02ade860); warmup [ent+0x2e0]
    // remains valid for 0x02b25a10/0x02b265b0, and re-enable rebuilds fresh on frame 1!
    if (__builtin_expect(w24 == 0u && arr480 != 0u &&
                         (t36_perf_flags() & ACNH_PF_CLEAN_SHD_OFF) != 0u, 0)) {
        int32_t c_num = (int32_t)m_ld32(m, x21 + 0x238u);
        int32_t c_cap = (int32_t)m_ld32(m, x21 + 0x370u);
        int32_t w9    = (c_num > 1) ? c_num : 1;
        if (w9 >= c_cap) w9 = c_cap;
        if (m_ld32(m, x21 + 0x3c8u) != 1u && w9 == 1) {
            return;
        }
    }
#endif

    c->x[0] = (uint64_t)x21;
    t36_call(c, 0x02aa2440ull, 0x02b24b18ull);

    int32_t w25 = (int32_t)m_ld32(m, x21 + 0x238u);
    if (w25 < 1) {
        return;
    }

    for (uint32_t x27 = 0u; x27 < (uint32_t)w25; x27++) {
        uint32_t x26 = x27 * 0x5d0u;

        uint32_t c_dim0 = m_ld32(m, x20 + 0x488u);
        uint32_t c_dim1 = m_ld32(m, x20 + 0x48cu);
        uint32_t c_arr  = m_ldp32(m, x20 + 0x490u);
        uint32_t cam    = (c_dim0 > w24 && x27 < c_dim1)
                        ? (uint32_t)((int64_t)c_arr + (int64_t)(int32_t)(c_dim0 * x27 + w24) * 0x68LL)
                        : c_arr;

        uint32_t e_cap = m_ld32(m, x21 + 0x370u);
        uint32_t e_arr = m_ldp32(m, x21 + 0x378u);
        uint32_t ent   = (x27 < e_cap) ? (e_arr + x26) : e_arr;
        memcpy(m + cam + 0x38u, m + ent + 0x270u, 0x30u);

        uint32_t x22 = cam + 8u;
        c->x[0] = (uint64_t)cam;
        c->x[1] = (uint64_t)x22;
        t36_call(c, m_ld64(m, m_ldp32(m, cam) + 0x20u), 0x02b24ba0ull);

        uint32_t p_dim0 = m_ld32(m, x20 + 0x498u);
        uint32_t p_dim1 = m_ld32(m, x20 + 0x49cu);
        uint32_t p_arr  = m_ldp32(m, x20 + 0x4a0u);
        uint32_t x23    = (p_dim0 > w24 && x27 < p_dim1)
                        ? (uint32_t)((int64_t)p_arr + (int64_t)(int32_t)(p_dim0 * x27 + w24) * 0xf8LL)
                        : p_arr;

        e_cap = m_ld32(m, x21 + 0x370u);
        e_arr = m_ldp32(m, x21 + 0x378u);
        ent   = (x27 < e_cap) ? (e_arr + x26) : e_arr;
        c->x[0] = (uint64_t)(ent + 0x2a0u);
        t36_call(c, 0x02b27990ull, 0x02b24be8ull);

        if ((c->x[0] & 1ull) == 0ull) {
            e_cap = m_ld32(m, x21 + 0x370u);
            e_arr = m_ldp32(m, x21 + 0x378u);
            ent   = (x27 < e_cap) ? (e_arr + x26) : e_arr;
            c->x[0] = (uint64_t)x23;
            c->x[1] = (uint64_t)(ent + 0x2a0u);
            c->x[2] = 0ull;
            t36_call(c, 0x029a7de0ull, 0x02b24c10ull);
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x27 + 5u);
        c->x[2] = (uint64_t)x22;
        c->x[3] = (uint64_t)x23;
        c->x[4] = (uint64_t)x22;
        t36_call_weak(c, hle_game_02ade860, 0x02ade860ull, 0x02b24c28ull);
    }
}

// 0x02b24c40 (306 insns, cold main_p7_007.c!): gsys::ModelSceneShadow::calcStaticBounds
ACNH_HOT void hle_game_02b24c40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint16_t h8 = m_ld16(m, x20 + 0x43cu);
    if ((h8 & 0x0400u) != 0u) {
        m_st8(m, x20 + 0x7c0u, 1u);
    } else if (m_ld8(m, x20 + 0x7c0u) == 0u && m_ld8(m, x20 + 0x10e0u) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x80ull);
    c->sp = (uint64_t)sp32;

    uint32_t p13d8 = m_ldp32(m, x20 + 0x13d8u);
    if (p13d8 != 0u) {
        uint32_t vid = (uint32_t)m_ld8(m, x19 + 8u);
        uint32_t cap = m_ld32(m, p13d8 + 0x200u);
        uint32_t arr = m_ldp32(m, p13d8 + 0x208u);
        uint32_t src = (cap > vid) ? (arr + vid * 0xcu) : arr;
        m_st32(m, x20 + 0x10c4u, m_ld32(m, src + 0u));
        m_st32(m, x20 + 0x10c8u, m_ld32(m, src + 4u));
        m_st32(m, x20 + 0x10ccu, m_ld32(m, src + 8u));
    }

    if ((h8 & 0x0004u) != 0u) {
        m_st64(m, x20 + 0x1340u, 0x7f7fffff7f7fffffull); // { +FLT_MAX, +FLT_MAX }
        m_st64(m, x20 + 0x1348u, 0xff7fffff7f7fffffull); // { +FLT_MAX, -FLT_MAX }
        m_st64(m, x20 + 0x1350u, 0xff7fffffff7fffffull); // { -FLT_MAX, -FLT_MAX }

        uint32_t p3e8 = m_ldp32(m, x19 + 0x3e8u);
        uint32_t x28  = m_ldp32(m, p3e8 + 0xa8u);
        int32_t  w21  = (int32_t)m_ld32(m, p3e8 + 0xbcu);
        if (w21 >= 1) {
            uint32_t x26 = m_ldp32(m, 0x042d06b0u);
            for (uint32_t x25 = 0u; x25 < (uint32_t)w21; x25++) {
                uint32_t ent = m_ldp32(m, x28 + (x25 << 3));
                if ((m_ld8(m, ent + 8u) & 0x10u) == 0u) continue;

                uint32_t x22 = m_ldp32(m, ent + 0u);
                uint32_t x23 = m_ldp32(m, x22 + 8u);
                uint64_t p10 = m_ld64(m, x23 + 0x10u);
                if (p10 != 0ull) {
                    c->x[0] = p10;
                    t36_call_self(c, hle_game_02b35ab0, 0x02b35ab0ull, 0x02b24d40ull);
                    int32_t n_inst = (int32_t)(uint32_t)c->x[0];
                    if (n_inst >= 1) {
                        float cur_min_x = m_ldf32(m, x20 + 0x1340u);
                        for (uint32_t k = 0u; k < (uint32_t)n_inst; k++) {
                            uint32_t iarr = m_ldp32(m, m_ldp32(m, x23 + 0x10u) + 0x10u);
                            uint32_t obj  = m_ldp32(m, iarr + (k << 3));
                            float bx  = m_ldf32(m, obj + 0x98u);
                            float by  = m_ldf32(m, obj + 0x9cu);
                            float bz  = m_ldf32(m, obj + 0xa0u);
                            float rad = m_ldf32(m, obj + 0xa4u);

                            float mnx = bx - rad;
                            float mny = by - rad;
                            float mnz = bz - rad;
                            if (cur_min_x > mnx) {
                                cur_min_x = mnx;
                                m_stf32(m, x20 + 0x1340u, mnx);
                            }
                            if (m_ldf32(m, x20 + 0x1344u) > mny) {
                                m_stf32(m, x20 + 0x1344u, mny);
                            }
                            if (m_ldf32(m, x20 + 0x1348u) > mnz) {
                                m_stf32(m, x20 + 0x1348u, mnz);
                            }

                            float mxx = rad + bx;
                            float mxy = rad + by;
                            float mxz = rad + bz;
                            if (m_ldf32(m, x20 + 0x134cu) < mxx) {
                                m_stf32(m, x20 + 0x134cu, mxx);
                            }
                            if (m_ldf32(m, x20 + 0x1350u) < mxy) {
                                m_stf32(m, x20 + 0x1350u, mxy);
                            }
                            if (m_ldf32(m, x20 + 0x1354u) < mxz) {
                                m_stf32(m, x20 + 0x1354u, mxz);
                            }
                        }
                    }
                } else {
                    c->x[0] = (uint64_t)x22;
                    c->x[1] = 0ull;
                    t36_call(c, m_ld64(m, m_ldp32(m, x22) + 0x38u), 0x02b24e58ull);
                    int32_t n_sub = (int32_t)(uint32_t)c->x[0];
                    if (n_sub <= 1) {
                        m_st64(m, sp32 + 0x08u, m_ld64(m, x26));
                        m_st32(m, sp32 + 0x10u, m_ld32(m, x26 + 8u));
                        m_st32(m, sp32 + 0x14u, 0u);
                        c->x[0] = (uint64_t)x22;
                        c->x[1] = (uint64_t)(sp32 + 8u);
                        t36_call(c, 0x02ae68c0ull, 0x02b24e7cull);

                        float cx  = m_ldf32(m, sp32 + 0x08u);
                        float cy  = m_ldf32(m, sp32 + 0x0cu);
                        float cz  = m_ldf32(m, sp32 + 0x10u);
                        float rad = m_ldf32(m, sp32 + 0x14u);

                        float mnx = cx - rad;
                        float mny = cy - rad;
                        float mnz = cz - rad;
                        if (m_ldf32(m, x20 + 0x1340u) > mnx) m_stf32(m, x20 + 0x1340u, mnx);
                        if (m_ldf32(m, x20 + 0x1344u) > mny) m_stf32(m, x20 + 0x1344u, mny);
                        if (m_ldf32(m, x20 + 0x1348u) > mnz) m_stf32(m, x20 + 0x1348u, mnz);

                        float mxx = rad + cx;
                        float mxy = rad + cy;
                        float mxz = rad + cz;
                        if (m_ldf32(m, x20 + 0x134cu) < mxx) m_stf32(m, x20 + 0x134cu, mxx);
                        if (m_ldf32(m, x20 + 0x1350u) < mxy) m_stf32(m, x20 + 0x1350u, mxy);
                        if (m_ldf32(m, x20 + 0x1354u) < mxz) m_stf32(m, x20 + 0x1354u, mxz);
                    } else {
                        m_st64(m, sp32 + 0x08u, 0x7f7fffff7f7fffffull);
                        m_st64(m, sp32 + 0x10u, 0xff7fffff7f7fffffull);
                        m_st64(m, sp32 + 0x18u, 0xff7fffffff7fffffull);
                        for (uint32_t w24 = 0u; w24 < (uint32_t)n_sub; w24++) {
                            c->x[0] = (uint64_t)x22;
                            c->x[1] = 0ull;
                            c->x[2] = (uint64_t)w24;
                            c->x[3] = (uint64_t)(sp32 + 8u);
                            t36_call(c, m_ld64(m, m_ldp32(m, x22) + 0x40u), 0x02b24f94ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                float v0 = m_ldf32(m, sp32 + 0x08u);
                                float v1 = m_ldf32(m, sp32 + 0x0cu);
                                float v2 = m_ldf32(m, sp32 + 0x10u);
                                float v3 = m_ldf32(m, sp32 + 0x14u);
                                float v4 = m_ldf32(m, sp32 + 0x18u);
                                float v5 = m_ldf32(m, sp32 + 0x1cu);
                                if (m_ldf32(m, x20 + 0x1340u) > v0) m_stf32(m, x20 + 0x1340u, v0);
                                if (m_ldf32(m, x20 + 0x1344u) > v1) m_stf32(m, x20 + 0x1344u, v1);
                                if (m_ldf32(m, x20 + 0x1348u) > v2) m_stf32(m, x20 + 0x1348u, v2);
                                if (m_ldf32(m, x20 + 0x134cu) < v3) m_stf32(m, x20 + 0x134cu, v3);
                                if (m_ldf32(m, x20 + 0x1350u) < v4) m_stf32(m, x20 + 0x1350u, v4);
                                if (m_ldf32(m, x20 + 0x1354u) < v5) m_stf32(m, x20 + 0x1354u, v5);
                            }
                        }
                    }
                }
            }
        }
    }

    if (!(m_ldf32(m, x20 + 0x1340u) > m_ldf32(m, x20 + 0x134cu)) &&
        !(m_ldf32(m, x20 + 0x1344u) > m_ldf32(m, x20 + 0x1350u)) &&
        !(m_ldf32(m, x20 + 0x1348u) > m_ldf32(m, x20 + 0x1354u))) {
        m_st32(m, x20 + 0x10c0u, m_ld32(m, x20 + 0x1354u));
        m_st64(m, x20 + 0x10b8u, m_ld64(m, x20 + 0x134cu));
        m_st64(m, x20 + 0x10acu, m_ld64(m, x20 + 0x1340u));
        m_st32(m, x20 + 0x10b4u, m_ld32(m, x20 + 0x1348u));

        c->x[0] = (uint64_t)(x20 + 0x7b8u);
        t36_call(c, 0x02aadf90ull, 0x02b250d0ull);

        c->x[0] = (uint64_t)x19;
        c->x[1] = 9ull;
        c->x[2] = (uint64_t)(x20 + 0xf58u);
        c->x[3] = (uint64_t)(x20 + 0xfb0u);
        c->x[4] = (uint64_t)(x20 + 0xf58u);
        t36_call_weak(c, hle_game_02ade860, 0x02ade860ull, 0x02b250e8ull);
    }

    c->sp = saved_sp;
}

// ============================================================================
// SECTION 9: Registration table & entrypoint
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t36_jq_nngfx_table[] = {
    // Section 1: 4 nn::gfx::CommandBuffer wrappers
    { 0x028fa270u, hle_game_028fa270, "game_028fa270_nngfx_DrawIndexed" },
    { 0x028fb070u, hle_game_028fb070, "game_028fb070_nngfx_SetConstantBuffer" },
    { 0x028faff0u, hle_game_028faff0, "game_028faff0_nngfx_SetTextureAndSampler" },
    { 0x028fa490u, hle_game_028fa490, "game_028fa490_nngfx_SetBlendState" },

    // Section 2: 11 tbl1 common inner helpers
    { 0x02b1e8f0u, hle_game_02b1e8f0, "game_02b1e8f0_tbl1_flag46f8" },
    { 0x02b33af0u, hle_game_02b33af0, "game_02b33af0_frustum_sphere_test" },
    { 0x02b3c7b0u, hle_game_02b3c7b0, "game_02b3c7b0_lod_level_select" },
    { 0x02aa17a0u, hle_game_02aa17a0, "game_02aa17a0_DepthShadow_calcCascadeVis" },
    { 0x02b25110u, hle_game_02b25110, "game_02b25110_ModelSceneShadow_calcCascade" },
    { 0x02b35100u, hle_game_02b35100, "game_02b35100_inst_rec_begin" },
    { 0x02b35140u, hle_game_02b35140, "game_02b35140_inst_rec_push" },
    { 0x02b351c0u, hle_game_02b351c0, "game_02b351c0_inst_rec_end" },
    { 0x02b35ab0u, hle_game_02b35ab0, "game_02b35ab0_inst_get_count" },
    { 0x02b35ac0u, hle_game_02b35ac0, "game_02b35ac0_inst_commit_view" },
    { 0x02aca390u, hle_game_02aca390, "game_02aca390_SubMesh_updateBoundsUBO" },

    // Section 3: 16 tbl1[0..15] entries + 2 inner instanced entries
    { 0x02b2c2b0u, hle_game_02b2c2b0, "game_02b2c2b0_tbl1_00" },
    { 0x02b2c630u, hle_game_02b2c630, "game_02b2c630_tbl1_01" },
    { 0x02b2c9c0u, hle_game_02b2c9c0, "game_02b2c9c0_tbl1_02" },
    { 0x02b2cd70u, hle_game_02b2cd70, "game_02b2cd70_tbl1_03" },
    { 0x02b2d160u, hle_game_02b2d160, "game_02b2d160_tbl1_04" },
    { 0x02b2d5a0u, hle_game_02b2d5a0, "game_02b2d5a0_tbl1_05" },
    { 0x02b2da20u, hle_game_02b2da20, "game_02b2da20_tbl1_06" },
    { 0x02b2deb0u, hle_game_02b2deb0, "game_02b2deb0_tbl1_07" },
    { 0x02b2e370u, hle_game_02b2e370, "game_02b2e370_tbl1_08" },
    { 0x02b2e6f0u, hle_game_02b2e6f0, "game_02b2e6f0_tbl1_09" },
    { 0x02b2ea80u, hle_game_02b2ea80, "game_02b2ea80_tbl1_10" },
    { 0x02b2ee00u, hle_game_02b2ee00, "game_02b2ee00_tbl1_11" },
    { 0x02b2f190u, hle_game_02b2f190, "game_02b2f190_tbl1_12" },
    { 0x02b2f5d0u, hle_game_02b2f5d0, "game_02b2f5d0_tbl1_13" },
    { 0x02b2fa50u, hle_game_02b2fa50, "game_02b2fa50_tbl1_14" },
    { 0x02b2fe90u, hle_game_02b2fe90, "game_02b2fe90_tbl1_15" },
    { 0x02b31b90u, hle_game_02b31b90, "game_02b31b90_tbl1_inner_first" },
    { 0x02b31f90u, hle_game_02b31f90, "game_02b31f90_tbl1_inner_next" },

    // Section 4: Job #1 thunk + 11 hot callees
    { 0x02afa720u, hle_game_02afa720, "game_02afa720_job1_thunk" },
    { 0x0295fb70u, hle_game_0295fb70, "game_0295fb70_ModelObj_setDirtyBit8" },
    { 0x02955540u, hle_game_02955540, "game_02955540_ShapeAnimObj_Calculate" },
    { 0x02955670u, hle_game_02955670, "game_02955670_ShapeAnimObj_ApplyTo" },
    { 0x02abca30u, hle_game_02abca30, "game_02abca30_ModelAnim_resetMatAnim" },
    { 0x02abdb20u, hle_game_02abdb20, "game_02abdb20_ModelAnim_calcMatAnim" },
    { 0x02abd760u, hle_game_02abd760, "game_02abd760_ModelAnim_calcShapeAnim" },
    { 0x02ab77a0u, hle_game_02ab77a0, "game_02ab77a0_Model_calcAnimOnly" },
    { 0x02ab84e0u, hle_game_02ab84e0, "game_02ab84e0_Model_calcPostAnim" },
    { 0x02b2b6f0u, hle_game_02b2b6f0, "game_02b2b6f0_ModelUnit_updateMatFlags" },
    { 0x02b2bd00u, hle_game_02b2bd00, "game_02b2bd00_ModelUnit_refreshDirty" },
    { 0x02b20340u, hle_game_02b20340, "game_02b20340_ModelSceneEnv_submitRefl" },

    // Section 5: Job #2 (19 functions + 5 pure-ret stubs)
    { 0x02a69780u, hle_game_02a69780, "game_02a69780_noop_ret" },
    { 0x02a93a20u, hle_game_02a93a20, "game_02a93a20_noop_ret" },
    { 0x02a8f6c0u, hle_game_02a8f6c0, "game_02a8f6c0_noop_ret" },
    { 0x02a88870u, hle_game_02a88870, "game_02a88870_noop_ret" },
    { 0x02acd1c0u, hle_game_02acd1c0, "game_02acd1c0_noop_ret" },
    { 0x02b3f3d0u, hle_game_02b3f3d0, "game_02b3f3d0_DynLightMgr_applyLights" },
    { 0x02b1ce20u, hle_game_02b1ce20, "game_02b1ce20_SceneLight_calcPrePass" },
    { 0x02a2eda0u, hle_game_02a2eda0, "game_02a2eda0_LightPrePass_updateUBO" },
    { 0x02b1d5f0u, hle_game_02b1d5f0, "game_02b1d5f0_SceneLight_calcViewLight" },
    { 0x02b25290u, hle_game_02b25290, "game_02b25290_SceneShadow_clipPlanes" },
    { 0x02b255c0u, hle_game_02b255c0, "game_02b255c0_SceneShadow_extraViews" },
    { 0x02b25a10u, hle_game_02b25a10, "game_02b25a10_SceneShadow_viewUBO" },
    { 0x02b21260u, hle_game_02b21260, "game_02b21260_ScenePostFx_calcView" },
    { 0x02b20fe0u, hle_game_02b20fe0, "game_02b20fe0_ScenePostFx_calcPre" },
    { 0x02b09500u, hle_game_02b09500, "game_02b09500_SceneMask_calcViewMask" },
    { 0x02a6cb50u, hle_game_02a6cb50, "game_02a6cb50_OccQuery_updateView" },
    { 0x02a6c9c0u, hle_game_02a6c9c0, "game_02a6c9c0_OccQuery_calc" },
    { 0x02af0340u, hle_game_02af0340, "game_02af0340_ModelScene_buildPassMask" },
    { 0x02af05a0u, hle_game_02af05a0, "game_02af05a0_ModelScene_updateViewCtx" },
    { 0x02af0ac0u, hle_game_02af0ac0, "game_02af0ac0_ModelScene_calcEnvProbe" },
    { 0x02aefb70u, hle_game_02aefb70, "game_02aefb70_ModelScene_globalTask" },
    { 0x02af1220u, hle_game_02af1220, "game_02af1220_ModelScene_viewPostTask" },
    { 0x02aefda0u, hle_game_02aefda0, "game_02aefda0_ModelScene_viewTask" },
    { 0x02af3540u, hle_game_02af3540, "game_02af3540_job2_dispatch" },

    // Section 6: Job #3 (11 functions)
    { 0x02a250d0u, hle_game_02a250d0, "game_02a250d0_Layer_updateMaxCmdSize" },
    { 0x02a2b710u, hle_game_02a2b710, "game_02a2b710_RenderInfo_ctor" },
    { 0x029c3350u, hle_game_029c3350, "game_029c3350_DrawContext_ctor" },
    { 0x029c33f0u, hle_game_029c33f0, "game_029c33f0_DrawContext_dtor" },
    { 0x02a286d0u, hle_game_02a286d0, "game_02a286d0_RenderDisplay_onEndDraw" },
    { 0x02a27d40u, hle_game_02a27d40, "game_02a27d40_RenderDisplay_pushDL" },
    { 0x02a29b80u, hle_game_02a29b80, "game_02a29b80_RenderDLMgr_beginDL" },
    { 0x02a29d10u, hle_game_02a29d10, "game_02a29d10_RenderDLMgr_endDL" },
    { 0x02a28650u, hle_game_02a28650, "game_02a28650_RenderDisplay_drawDebug" },
    { 0x02a28730u, hle_game_02a28730, "game_02a28730_RenderDisplay_calcGPU" },
    { 0x02a29050u, hle_game_02a29050, "game_02a29050_job3_draw_layer" },

    // Section 7: Job #4 (5 functions)
    { 0x02b4f1a0u, hle_game_02b4f1a0, "game_02b4f1a0_job4_thunk" },
    { 0x02a2a7f0u, hle_game_02a2a7f0, "game_02a2a7f0_lyr_Renderer_calc" },
    { 0x02ad0630u, hle_game_02ad0630, "game_02ad0630_ModelMgr_calcSceneList" },
    { 0x02ad0b70u, hle_game_02ad0b70, "game_02ad0b70_ModelMgr_calcActive" },
    { 0x02b48ea0u, hle_game_02b48ea0, "game_02b48ea0_SystemTask_calcDebugMdl" },

    // Section 8: Job #5 (9 functions)
    { 0x01029090u, hle_game_01029090, "game_01029090_Actor_calcPostUpdate" },
    { 0x0104ac30u, hle_game_0104ac30, "game_0104ac30_ActorMgr_postUpdateJob" },
    { 0x0156b470u, hle_game_0156b470, "game_0156b470_FieldDirtyQ_flush" },
    { 0x0152aad0u, hle_game_0152aad0, "game_0152aad0_FieldScanner_step" },
    { 0x01565530u, hle_game_01565530, "game_01565530_FieldMgr_calcAsyncJob" },
    { 0x02b8f130u, hle_game_02b8f130, "game_02b8f130_aal_System_updateAudio" },
    { 0x02c98df0u, hle_game_02c98df0, "game_02c98df0_SoundSys_calcPreUpdate" },
    { 0x02c99170u, hle_game_02c99170, "game_02c99170_SoundSys_calcAsyncJob" },
    { 0x02c6fea0u, hle_game_02c6fea0, "game_02c6fea0_job5_delegate_thunk" },

    // Section 8B: Wave J Eng 3 — Job #2 Cold main_p7 & Callee HLEs (3 PCs)
    { 0x029e70d0u, hle_game_029e70d0, "game_029e70d0_LightObj_calcGlobal" },
    { 0x02b24a80u, hle_game_02b24a80, "game_02b24a80_ModelSceneShadow_calcCascades" },
    { 0x02b24c40u, hle_game_02b24c40, "game_02b24c40_ModelSceneShadow_calcStaticBounds" },
};

const uint32_t g_game_hot_hle_t36_jq_nngfx_count =
    (uint32_t)(sizeof(g_game_hot_hle_t36_jq_nngfx_table) /
               sizeof(g_game_hot_hle_t36_jq_nngfx_table[0]));

const GameHotHleEntry *game_hot_hle_t36_jq_nngfx_entries(uint32_t *out_count) {
    if (out_count) *out_count = g_game_hot_hle_t36_jq_nngfx_count;
    return g_game_hot_hle_t36_jq_nngfx_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t36_jq_nngfx_register(void) {
#define T36_CACHE_NVN(name) \
    s_fn_##name     = nvn_lookup_proc(#name); \
    s_va_##name     = (s_fn_##name != NULL) ? (uint32_t)hle_register(#name, s_fn_##name) : 0u; \
    s_slot_##name   = 0u; \
    s_direct_##name = 0u;
    T36_NVN_PROCS(T36_CACHE_NVN)
#undef T36_CACHE_NVN
#ifdef __WIIU__
    s_t36_begin_dl_fast_ok = 0u;
    s_t36_dlmgr_got_slot   = 0u;
#endif

    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t36_jq_nngfx_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif

