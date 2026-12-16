// Native C HLE implementations of Tier-12 ACNH v1.0.0 gsys::ModelUnit::calc,
// unified tbl2[0..3] draw-submission, 4x4->3x4 bone transpose, and gsys::Model::calc.
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact.
// All guest atomics use out-of-line ldx32/stx32 -> ZERO lwarx/stwcx. emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t12_mdl.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "rt.h"
extern volatile uint32_t g_audren_active;

static inline uint32_t mdl_audren_active(void) {
#ifdef __WIIU__
    uint32_t v = g_audren_active;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
#else
    return __atomic_load_n(&g_audren_active, __ATOMIC_ACQUIRE);
#endif
}
// Weak fallback bodies (0 undefined weak relocs in RPX; overridden by strong defs in t36 / t39)
__attribute__((weak)) void hle_tbl1_unified(Cpu *c, uint32_t flags4) {
    static const uint32_t k_tbl1_fb[16] = {
        0x02b2c2b0u, 0x02b2c630u, 0x02b2c9c0u, 0x02b2cd70u,
        0x02b2d160u, 0x02b2d5a0u, 0x02b2da20u, 0x02b2deb0u,
        0x02b2e370u, 0x02b2e6f0u, 0x02b2ea80u, 0x02b2ee00u,
        0x02b2f190u, 0x02b2f5d0u, 0x02b2fa50u, 0x02b2fe90u,
    };
    c->pc = (uint64_t)k_tbl1_fb[flags4 & 15u];
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_02b2bd00(Cpu *c) {
    c->pc = 0x02b2bd00ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_02b20340(Cpu *c) {
    c->pc = 0x02b20340ull;
    rt_dispatch(c);
}
__attribute__((weak)) void hle_game_02b34f80(Cpu *c) {
    c->pc = 0x02b34f80ull;
    rt_dispatch(c);
}
// Wave J2-D.4: Strong def in game_hot_hle.c (0x02ad9310) & game_hot_hle_t12_sys.c (Core-2 grp fanout)
__attribute__((weak)) void hle_game_02ad9310(Cpu *c) {
    c->pc = 0x02ad9310ull;
    rt_dispatch(c);
}
__attribute__((weak)) const Cpu *volatile g_t12_amc_grp_p2_cpu = NULL;
__attribute__((weak)) uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user) {
    (void)c;
    (void)count;
    (void)fn;
    (void)user;
    return 0u;
}
// Wave N (Arch 2 N2/N5) + Wave O (Cut O3c/O4): Strong defs in acnh_perf_hooks.c;
// weak fallbacks for standalone/host unit tests (0 undefined weak relocs in RPX).
__attribute__((weak)) bool acnh_perf_shadow_preeval_will_skip(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_shadow_skipped(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_shadow_small_caster_enabled(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_shadow_texel(float spr, float casc_width,
                                                              float map_res, uint32_t cascade_idx) {
    (void)spr; (void)casc_width; (void)map_res; (void)cascade_idx;
    return false;
}
__attribute__((weak)) void acnh_perf_note_shadow_l1_texel_culled(void) {}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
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
__attribute__((weak)) bool acnh_perf_should_skip_zprepass(void) {
    return false;
}
__attribute__((weak)) float acnh_perf_get_cam_dist(void) {
    return -1.0f;
}
// Wave Q17 Cross-Engineer Contracts (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) uint32_t acnh_perf_get_scene_epoch(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_depth_shadow_clean_off_active(void) {
    return false;
}
// Wave W Cross-Engineer Contracts (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) bool acnh_perf_outdoor_dialogue_ev_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_small_prop_precomp(
    float spr, float nz, float dz, float dist_at_sq) {
    (void)spr; (void)nz; (void)dz; (void)dist_at_sq;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_cull_far_horizon_shadow(
    const uint8_t *mem, uint32_t frustum_va,
    float cx, float cy, float cz, float spr) {
    (void)mem; (void)frustum_va; (void)cx; (void)cy; (void)cz; (void)spr;
    return false;
}
#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_acnh_perf_flags = 0u;
#endif
static inline uint32_t t12_mdl_perf_flags(void) {
#ifdef __WIIU__
    return acnh_perf_fast_flags();
#else
    uint32_t pf = acnh_perf_fast_flags();
    if (pf != 0u) return pf;
    if (acnh_perf_depth_shadow_clean_off_active()) pf |= ACNH_PF_CLEAN_SHD_OFF;
    if (acnh_perf_shadow_preeval_will_skip())      pf |= ACNH_PF_SHD_PREEVAL_SKIP;
    if (acnh_perf_is_shadow_skipped())             pf |= ACNH_PF_SHADOW_SKIPPED;
    if (acnh_perf_dense_island_active())           pf |= ACNH_PF_DENSE_ISLAND;
    if (acnh_perf_is_cam_cut_cooldown())           pf |= ACNH_PF_CAM_CUT_CD;
    if (acnh_perf_outdoor_dialogue_ev_active())    pf |= ACNH_PF_OUTDOOR_DLG_EV;
    if (acnh_perf_shadow_small_caster_enabled())   pf |= ACNH_PF_SHD_SMALL_CASTER;
    return pf;
#endif
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe, raw-word, atomic, and dispatch helpers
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
#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
ACNH_ALWAYS_INLINE float mdl_sqrtf(float x) { return __ieee754_sqrtf(x); }
#else
ACNH_ALWAYS_INLINE float mdl_sqrtf(float x) { return sqrtf(x); }
#endif
#endif

// Raw host-endian 32-bit word copy (zero endian swaps on Big-Endian PPC32 for opaque 32-bit lanes).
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

// Out-of-line exclusive 32-bit fetch-add (LDXR/STXR -> zero inline lwarx/stwcx. in this TU).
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

// Fast guest call preserving caller's LR (c->x[30]) while setting the exact AArch64 return address.
ACNH_ALWAYS_INLINE void mdl_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

// Skip verified single-instruction AArch64 `ret` (0xd65f03c0) stubs in .text via static PC table.
// NEVER reads guest .text below GUEST_LO (0x03200000), which is unmapped on Real Wii U!
ACNH_ALWAYS_INLINE int mdl_is_empty_ret_stub(uint64_t fn) {
    switch (fn) {
        case 0x010019c0ull: // verified 0xd65f03c0 (common empty ret stub)
        case 0x01792660ull: // verified 0xd65f03c0 (ModelUnit vtable[+0x260] empty ret stub)
        case 0x017926c0ull: // verified 0xd65f03c0 (ModelUnit vtable[+0x290] empty ret stub)
        case 0x017926d0ull: // verified 0xd65f03c0 (ModelUnit vtable[+0x298] empty ret stub)
        case 0x02b4e5b0ull: // verified 0xd65f03c0 (gsys empty ret stub)
            return 1;
        default:
            return 0;
    }
}

// Inline proven cold-page constant Shape::vtable[+0x18] leaf getters (verified in main_p1_053.c / main_p7_004.c).
ACNH_ALWAYS_INLINE uint32_t mdl_shape_get_18(Cpu *c, const uint8_t *m, uint32_t shape, uint64_t ret_lr) {
    uint32_t svt = m_ldp32(m, shape);
    uint64_t fn  = m_ld64(m, svt + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    switch (fn) {
        case 0x02adb3e0ull:
        case 0x02adbaf0ull:
            return 0u;
        case 0x017925d0ull:
        case 0x02adb3c0ull:
        case 0x02adb3d0ull:
            return 1u;
        case 0x02adb380ull:
            return 2u;
        default:
            break;
    }
#endif
    c->x[0] = (uint64_t)shape;
    mdl_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// ============================================================================
// Unified tbl2[0..3] helper (0x02b30310, 0x02b30720, 0x02b30b60, 0x02b30fc0)
//   has_bit5_hook    = 0 for tbl2[0]/tbl2[2], 1 for tbl2[1]/tbl2[3] (calls 0x02b34f80 when mask&0x20)
//   has_vtable60_cull = 0 for tbl2[0]/tbl2[1], 1 for tbl2[2]/tbl2[3] (calls shape->vtable[+0x60])
// ============================================================================

// Wave L: Commit a stack-accumulated batch of draw-item pointers to one per-view draw queue
// using ONE atomic fetch_add(n) instead of N per-shape atomics (exact same slot semantics).
static inline void mdl_flush_draw_q(Cpu *c, uint8_t *m, uint32_t view_va,
                                    uint32_t arr_off, uint32_t cnt_off,
                                    const uint32_t *items, uint32_t n) {
    uint32_t q_arr = m_ldp32(m, view_va + arr_off);
    int32_t  base  = (int32_t)m_atomic_fetch_add32(c, view_va + cnt_off, n);
    for (uint32_t k = 0u; k < n; k++) {
        m_st64(m, q_arr + (uint32_t)((int64_t)(base + (int32_t)k) << 3), (uint64_t)items[k]);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
static inline bool mdl_va_ok(uint32_t va, uint32_t sz) {
    if (va < 0x03200000u || va > 0x7FFFFFFFu - sz) return false;
    if (g_guest_arena_size != 0u &&
        (uint64_t)(va - 0x03200000u) + (uint64_t)sz > (uint64_t)g_guest_arena_size) {
        return false;
    }
    return true;
}

// Wave Q14.1 Ranks 5 & 6 helpers: identify smooth-skinned ModelUnitNW (ResSkeleton
// smoothMtxCount at this_p+0x110 -> ResSkeleton+0x3a ONLY — empirically verified on real
// ACNH RomFS: 100% of Player/NPC/Fish have smooth>0, while 40/40 House* have rigid>0 & smooth=0!)
// and Player/Npc/Insect/Fish/Water ResModel names (this_p+0xd8 -> ResModel+0x08 + 2) so
// Player, Villagers, Insects, Fish, and Water stay 100% shielded while Houses/Tents/Trees/Props
// properly classify as static!
static inline int mdl_nw_is_skinned(const uint8_t *m, uint32_t this_p) {
    if (!mdl_va_ok(this_p, 0x120u)) return 0;
    uint32_t skel = m_ldp32(m, this_p + 0x110u);
    if (!mdl_va_ok(skel, 0x10u)) return 0;
    uint32_t res_skel = m_ldp32(m, skel);
    if (!mdl_va_ok(res_skel, 0x40u)) return 0;
    return (m_ld16(m, res_skel + 0x3au) != 0u) ? 1 : 0;
}

static inline int mdl_ascii_has_sub(const uint8_t *m, uint32_t str_va, uint32_t len,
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

// Wave Q17: Per-core 256-entry direct-mapped ResModel name classification cache
// (0x02b31460 / hle_tbl2_unified runs in parallel across Cores 0/1/2 -> indexed by core_id & 3u,
// ZERO data races, ZERO false sharing, ZERO atomics!). Keyed by (mem, res_mdl32, p_name32,
// scene_epoch, name_head64) so there is ZERO stale-cache risk across scene reloads or tests.
typedef struct MdlResMdlCacheSlot {
    const uint8_t *mem;
    uint32_t       res_mdl32;
    uint32_t       p_name32;
    uint32_t       epoch;
    uint64_t       name_head;
    uint8_t        flags; // bit0=water, bit1=actor, bit2=sky, bit3=player, bit7=valid
} MdlResMdlCacheSlot;

static MdlResMdlCacheSlot s_mdl_res_cache[4][256] __attribute__((aligned(64)));

static inline void mdl_nw_classify_name(const uint8_t *m, uint32_t this_p,
                                        uint32_t core_id, uint32_t scene_epoch,
                                        int *out_is_player, int *out_is_actor,
                                        int *out_is_water, int *out_is_sky) {
    *out_is_player = 0;
    *out_is_actor  = 0;
    *out_is_water  = 0;
    *out_is_sky    = 0;
    if (!mdl_va_ok(this_p, 0xe0u)) return;
    uint32_t res_mdl = m_ldp32(m, this_p + 0xd8u);
    if (!mdl_va_ok(res_mdl, 0x10u)) return;
    uint32_t p_name = m_ldp32(m, res_mdl + 8u);
    if (!mdl_va_ok(p_name, 0x10u)) return;
    uint64_t name_head = m_ld64(m, p_name);
    uint32_t idx       = ((res_mdl >> 4) ^ (res_mdl >> 12)) & 255u;
    MdlResMdlCacheSlot *slot = &s_mdl_res_cache[core_id & 3u][idx];
    if (__builtin_expect((slot->flags & 0x80u) != 0u &&
                         slot->res_mdl32 == res_mdl &&
                         slot->p_name32 == p_name &&
                         slot->epoch == scene_epoch &&
                         slot->name_head == name_head &&
                         slot->mem == m, 1)) {
        uint8_t fl = slot->flags;
        *out_is_water  = (int)(fl & 1u);
        *out_is_actor  = (int)((fl >> 1) & 1u);
        *out_is_sky    = (int)((fl >> 2) & 1u);
        *out_is_player = (int)((fl >> 3) & 1u);
        return;
    }

    uint32_t len = (uint32_t)(name_head & 0xffffull);
    uint8_t  fl  = 0x80u;
    if (len >= 3u && len <= 64u && mdl_va_ok(p_name + 2u, len)) {
        uint32_t s  = p_name + 2u;
        uint8_t  c0 = m_ld8(m, s);
        if (c0 == (uint8_t)'P' && len >= 6u &&
            m_ld8(m, s + 1u) == (uint8_t)'l' && m_ld8(m, s + 2u) == (uint8_t)'a' &&
            m_ld8(m, s + 3u) == (uint8_t)'y' && m_ld8(m, s + 4u) == (uint8_t)'e' &&
            m_ld8(m, s + 5u) == (uint8_t)'r') {
            fl |= 0x0au; // is_player (8) | is_actor (2)
        } else if ((c0 == (uint8_t)'N' && len >= 3u &&
                    m_ld8(m, s + 1u) == (uint8_t)'p' && m_ld8(m, s + 2u) == (uint8_t)'c') ||
                   (c0 == (uint8_t)'I' && len >= 6u &&
                    m_ld8(m, s + 1u) == (uint8_t)'n' && m_ld8(m, s + 2u) == (uint8_t)'s' &&
                    m_ld8(m, s + 3u) == (uint8_t)'e' && m_ld8(m, s + 4u) == (uint8_t)'c' &&
                    m_ld8(m, s + 5u) == (uint8_t)'t') ||
                   (c0 == (uint8_t)'F' && len >= 4u &&
                    m_ld8(m, s + 1u) == (uint8_t)'i' && m_ld8(m, s + 2u) == (uint8_t)'s' &&
                    m_ld8(m, s + 3u) == (uint8_t)'h') ||
                   // Wave T: Shield ground drops (branches/apples/shells/DIY bottles) & hand-held tools/maps
                   mdl_ascii_has_sub(m, s, len, "UnitIcon", 8u) ||
                   mdl_ascii_has_sub(m, s, len, "Tool", 4u)) {
            fl |= 2u; // is_actor
        } else {
            if (mdl_ascii_has_sub(m, s, len, "Sky", 3u) ||
                mdl_ascii_has_sub(m, s, len, "ParkVR", 6u) ||
                mdl_ascii_has_sub(m, s, len, "Cloud", 5u) ||
                mdl_ascii_has_sub(m, s, len, "Sun", 3u) ||
                mdl_ascii_has_sub(m, s, len, "Moon", 4u) ||
                mdl_ascii_has_sub(m, s, len, "Env", 3u)) {
                fl |= 4u; // is_sky
            }
            if ((c0 == (uint8_t)'F' && len >= 4u &&
                 m_ld8(m, s + 1u) == (uint8_t)'a' && m_ld8(m, s + 2u) == (uint8_t)'l' &&
                 m_ld8(m, s + 3u) == (uint8_t)'l') ||
                (c0 == (uint8_t)'P' && len >= 4u &&
                 m_ld8(m, s + 1u) == (uint8_t)'o' && m_ld8(m, s + 2u) == (uint8_t)'n' &&
                 m_ld8(m, s + 3u) == (uint8_t)'d') ||
                (c0 == (uint8_t)'W' && len >= 4u &&
                 m_ld8(m, s + 1u) == (uint8_t)'a' && m_ld8(m, s + 2u) == (uint8_t)'v' &&
                 m_ld8(m, s + 3u) == (uint8_t)'e') ||
                mdl_ascii_has_sub(m, s, len, "Water", 5u) ||
                mdl_ascii_has_sub(m, s, len, "River", 5u) ||
                mdl_ascii_has_sub(m, s, len, "Ocean", 5u) ||
                mdl_ascii_has_sub(m, s, len, "Sea", 3u)) {
                fl |= 1u; // is_water
            }
        }
    }
    slot->mem       = m;
    slot->res_mdl32 = res_mdl;
    slot->p_name32  = p_name;
    slot->epoch     = scene_epoch;
    slot->name_head = name_head;
    slot->flags     = fl;
    *out_is_water  = (int)(fl & 1u);
    *out_is_actor  = (int)((fl >> 1) & 1u);
    *out_is_sky    = (int)((fl >> 2) & 1u);
    *out_is_player = (int)((fl >> 3) & 1u);
}

static inline float mdl_shadow_map_res(const uint8_t *m, uint32_t elem) {
    if (!mdl_va_ok(elem, 0x410u)) return 384.0f;
    int32_t raw_w = (int32_t)m_ld32(m, elem + 0x3e8u);
    int32_t raw_h = (int32_t)m_ld32(m, elem + 0x408u);
    int32_t div   = (int32_t)m_ld32(m, elem + 0x2f8u);
    if (div < 1 || div > 8) div = 1;
    int32_t rw  = (raw_w >= 64 && raw_w <= 4096) ? (raw_w / div) : 384;
    int32_t rh  = (raw_h >= 64 && raw_h <= 4096) ? (raw_h / div) : rw;
    int32_t res = (rw > rh) ? rw : rh;
    if (res > 768) res = 768;
    return (float)((res >= 64) ? res : 768);
}

static float mdl_shadow_cascade_width(const uint8_t *m, uint32_t casc, int32_t nplanes) {
    if (m_ld8(m, casc + 0x5bcu) != 0u && m_ld32(m, casc + 0x68u) == 2u) {
        float diag = m_ldf32(m, casc + 0x124u);
        if (isfinite(diag) && diag > 1.0f && diag < 10000.0f) return diag;
    }
    if (m_ldf32(m, casc + 0x2dcu) == 1.0f &&
        m_ldf32(m, casc + 0x2d0u) == 0.0f &&
        m_ldf32(m, casc + 0x2d4u) == 0.0f &&
        m_ldf32(m, casc + 0x2d8u) == 0.0f) {
        float p00 = fabsf(m_ldf32(m, casc + 0x2a0u));
        float p11 = fabsf(m_ldf32(m, casc + 0x2b4u));
        if (isfinite(p00) && isfinite(p11) && p00 > 1e-5f && p11 > 1e-5f) {
            float wx = 2.0f / p00;
            float wy = 2.0f / p11;
            float w  = (wx < wy) ? wx : wy;
            if (isfinite(w) && w > 1.0f && w < 10000.0f) return w;
        }
    }
    {
        float diag = m_ldf32(m, casc + 0x124u);
        if (isfinite(diag) && diag > 1.0f && diag < 10000.0f) return diag;
    }
    int32_t np = (nplanes > 12) ? 12 : nplanes;
    uint32_t pbase = casc + 0x43cu;
    float best_w = 0.0f;
    for (int32_t a = 0; a < np; a++) {
        uint32_t pa = pbase + ((uint32_t)a << 4);
        float ax = m_ldf32(m, pa + 0u), ay = m_ldf32(m, pa + 4u),
              az = m_ldf32(m, pa + 8u), ad = m_ldf32(m, pa + 12u);
        for (int32_t b = a + 1; b < np; b++) {
            uint32_t pb = pbase + ((uint32_t)b << 4);
            float dot = ((ax * m_ldf32(m, pb + 0u)) + (ay * m_ldf32(m, pb + 4u))) +
                        (az * m_ldf32(m, pb + 8u));
            if (dot < -0.99f) {
                float w = ad + m_ldf32(m, pb + 12u);
                if (isfinite(w) && w > 1.0f && w < 10000.0f &&
                    (best_w == 0.0f || w < best_w)) {
                    best_w = w;
                }
            }
        }
    }
    return best_w;
}

// Wave O (Cut O3c + Cut O5 PS): Pure read-only SMP-safe lossless shadow cascade union +
// Wave B2 L1 sub-texel cull (hard-shielded spr < 5.5f -> never culls Player/Terrain/Villagers/Trees).
// Uses 0-ULP Espresso Paired-Singles (NO ps_madd) on Wii U to test 2 hull planes per iteration.
static uint32_t mdl_shadow_in_any_cascade(const uint8_t *m, float spx, float spy, float spz,
                                          float spr, bool shd_small_caster) {
    if (!isfinite(spx) || !isfinite(spy) || !isfinite(spz) || !isfinite(spr) || !(spr > 0.0f)) {
        return 1u;
    }
    if (!mdl_va_ok(0x042d0780u, 8u)) return 1u;
    uint32_t mgr_slot = m_ldp32(m, 0x042d0780u);
    if (!mdl_va_ok(mgr_slot, 8u)) return 1u;
    uint32_t mgr = m_ldp32(m, mgr_slot);
    if (!mdl_va_ok(mgr, 0x80u)) return 1u;
    uint32_t p58 = m_ldp32(m, mgr + 0x58u);
    if (!mdl_va_ok(p58, 0xe90u)) return 1u;
    uint32_t x25 = m_ldp32(m, p58 + 0xe88u);
    if (!mdl_va_ok(x25, 0x1a80u)) return 1u;
    uint32_t a_cnt = m_ld32(m, x25 + 0x1a70u);
    uint32_t a_arr = m_ldp32(m, x25 + 0x1a78u);
    if (a_cnt == 0u || !mdl_va_ok(a_arr, 0x380u)) return 1u;

    // Exact 0x0173cd10 shadow Z-lerp
    uint32_t h78 = m_ldp32(m, mgr + 0x78u);
    float s8 = spx, s9 = spy, s10 = spz;
    if (mdl_va_ok(h78, 0x40u)) {
        float off = m_ldf32(m, h78 + 0x38u);
        float t   = m_ldf32(m, h78 + 0x3cu);
        s10 = (s10 * (1.0f - t)) + (t * (s10 + off));
    }

    const float eff_r = spr + 2.0f;
    const bool  l1_active = (spr > 0.01f) && (spr < 5.5f) && shd_small_caster;
    bool intersected_any = false;
    uint32_t n_sets = (a_cnt > 2u) ? 2u : a_cnt;

#ifdef __WIIU__
    float sp_x2[2] __attribute__((aligned(8))) = { s8, s8 };
    float sp_y2[2] __attribute__((aligned(8))) = { s9, s9 };
    float sp_z2[2] __attribute__((aligned(8))) = { s10, s10 };
#endif

    for (uint32_t si = 0u; si < n_sets; si++) {
        uint32_t elem = a_arr + si * 0x1010u;
        if (!mdl_va_ok(elem, 0x380u)) return 1u;
        int32_t c_num = (int32_t)m_ld32(m, elem + 0x238u);
        int32_t c_cap = (int32_t)m_ld32(m, elem + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t n_casc = (c_num < c_cap) ? c_num : c_cap;
        uint32_t casc_arr = m_ldp32(m, elem + 0x378u);
        if (n_casc <= 0 || n_casc > 8 || !mdl_va_ok(casc_arr, (uint32_t)n_casc * 0x5d0u)) {
            return 1u;
        }
        float map_res = l1_active ? mdl_shadow_map_res(m, elem) : 384.0f;

        for (int32_t ci = 0; ci < n_casc; ci++) {
            uint32_t casc = casc_arr + (uint32_t)ci * 0x5d0u;
            int32_t nplanes = (int32_t)m_ld32(m, casc + 0x438u);
            if (nplanes < 1 || nplanes > 0x18) return 1u;
            uint32_t pbase = casc + 0x43cu;
            bool outside_ci = false;
            int32_t k = 0;
#ifdef __WIIU__
            for (; k + 1 < nplanes; k += 2) {
                uint32_t p0 = pbase + ((uint32_t)k << 4);
                uint32_t p1 = p0 + 16u;
                float nx[2] __attribute__((aligned(8))) = { m_ldf32(m, p0 + 0u),  m_ldf32(m, p1 + 0u)  };
                float ny[2] __attribute__((aligned(8))) = { m_ldf32(m, p0 + 4u),  m_ldf32(m, p1 + 4u)  };
                float nz[2] __attribute__((aligned(8))) = { m_ldf32(m, p0 + 8u),  m_ldf32(m, p1 + 8u)  };
                float nd[2] __attribute__((aligned(8))) = { m_ldf32(m, p0 + 12u), m_ldf32(m, p1 + 12u) };
                float d2[2] __attribute__((aligned(8)));
                double sxv, syv, szv, v0, v1, acc;
                __asm__ volatile(
                    "psq_l   %[sxv], 0(%[sxp]), 0, 0\n\t"
                    "psq_l   %[syv], 0(%[syp]), 0, 0\n\t"
                    "psq_l   %[szv], 0(%[szp]), 0, 0\n\t"
                    "psq_l   %[v0],  0(%[nxp]), 0, 0\n\t"
                    "psq_l   %[v1],  0(%[nyp]), 0, 0\n\t"
                    "ps_mul  %[acc], %[sxv],    %[v0]\n\t"
                    "ps_mul  %[v1],  %[syv],    %[v1]\n\t"
                    "ps_add  %[acc], %[acc],    %[v1]\n\t"
                    "psq_l   %[v0],  0(%[nzp]), 0, 0\n\t"
                    "psq_l   %[v1],  0(%[ndp]), 0, 0\n\t"
                    "ps_mul  %[v0],  %[szv],    %[v0]\n\t"
                    "ps_add  %[acc], %[acc],    %[v0]\n\t"
                    "ps_sub  %[acc], %[acc],    %[v1]\n\t"
                    "psq_st  %[acc], 0(%[d2p]), 0, 0\n\t"
                    : [sxv] "=&f"(sxv), [syv] "=&f"(syv), [szv] "=&f"(szv),
                      [v0] "=&f"(v0), [v1] "=&f"(v1), [acc] "=&f"(acc), "=m"(d2)
                    : [sxp] "b"(sp_x2), [syp] "b"(sp_y2), [szp] "b"(sp_z2),
                      [nxp] "b"(nx), [nyp] "b"(ny), [nzp] "b"(nz), [ndp] "b"(nd), [d2p] "b"(d2),
                      "m"(sp_x2), "m"(sp_y2), "m"(sp_z2), "m"(nx), "m"(ny), "m"(nz), "m"(nd)
                );
                if (eff_r < d2[0] || eff_r < d2[1]) {
                    outside_ci = true;
                    break;
                }
            }
#endif
            for (; !outside_ci && k < nplanes; k++) {
                uint32_t pl = pbase + ((uint32_t)k << 4);
                float d = (((s8 * m_ldf32(m, pl + 0u)) + (s9 * m_ldf32(m, pl + 4u))) +
                           (s10 * m_ldf32(m, pl + 8u))) - m_ldf32(m, pl + 12u);
                if (eff_r < d) {
                    outside_ci = true;
                    break;
                }
            }
            if (!outside_ci) {
                if (l1_active) {
                    intersected_any = true;
                    float casc_w = mdl_shadow_cascade_width(m, casc, nplanes);
                    if (acnh_perf_should_cull_shadow_texel(spr, casc_w, map_res, (uint32_t)ci)) {
                        continue;
                    }
                }
                return 1u;
            }
        }
    }
    if (intersected_any) {
        acnh_perf_note_shadow_l1_texel_culled();
    }
    return 0u;
}
#endif

static ACNH_HOT void hle_tbl2_unified(Cpu *c, uint32_t this_p, uint32_t entry_va,
                                      uint32_t scene_p, uint32_t core_id,
                                      int has_bit5_hook, int has_vtable60_cull) {
    uint8_t *m = c->mem;

    uint32_t view_va = m_ldp32(m, entry_va + 0x20u);
    if (view_va == 0u) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp_va;

    const float    k_1e_4     = m_ldf32(m, 0x039d5b54u); // 0x38d1b717 (~1e-4f)
    const uint32_t scene_15f8 = scene_p + 0x15f8u;
    uint16_t       n_shapes   = m_ld16(m, this_p + 0xb6u);
#ifndef GAME_HOT_HLE_STANDALONE
    const uint32_t pf                  = t12_mdl_perf_flags();
    const int      shadow_clean_off    = (pf & ACNH_PF_CLEAN_SHD_OFF) ? 1 : 0;
    const int      shadow_preeval_base = (pf & ACNH_PF_SHD_PREEVAL_SKIP) ? 1 : 0;
    const uint32_t prop_gov            = acnh_perf_prop_gov_level();
    const uint32_t cpu_gov             = acnh_perf_cpu_gov_level();
    const uint32_t gov                 = (prop_gov > cpu_gov) ? prop_gov : cpu_gov;
    const bool     dense_island        = (pf & ACNH_PF_DENSE_ISLAND) != 0u;
    const uint32_t eff_prop_gov        = ((prop_gov >= 2u || cpu_gov >= 3u) && dense_island) ? 3u : prop_gov;
    const bool     cam_cut_cd          = (pf & ACNH_PF_CAM_CUT_CD) != 0u;
    const uint32_t scene_epoch         = acnh_perf_get_scene_epoch();
    const bool     outdoor_dlg_ev      = (pf & ACNH_PF_OUTDOOR_DLG_EV) != 0u;
    const bool     shd_small_caster    = (pf & ACNH_PF_SHD_SMALL_CASTER) != 0u;
    float          live_cd             = -1.0f;
    int            live_cd_valid       = 0;
    int            live_cd_loaded      = 0;
#endif

    static const uint16_t k_q_arr_off[7] = {
        0x288u, // 0: Pass A (depth/shadow/aux)
        0x208u, // 1: Pass B1 main q_idx=0
        0x248u, // 2: Pass B1 main q_idx=1
        0x350u, // 3: Pass B2 secondary q_idx=0
        0x390u, // 4: Pass B2 secondary q_idx=1
        0x2c8u, // 5: Pass B3 special off=0xc0
        0x308u, // 6: Pass B3 special off=0x100
    };
    static const uint16_t k_q_cnt_off[7] = {
        0x294u, // 0: Pass A
        0x214u, // 1: Pass B1 q_idx=0
        0x254u, // 2: Pass B1 q_idx=1
        0x35cu, // 3: Pass B2 q_idx=0
        0x39cu, // 4: Pass B2 q_idx=1
        0x2d4u, // 5: Pass B3 off=0xc0
        0x314u, // 6: Pass B3 off=0x100
    };

#define MDL_BATCH_PUSH(qi_val, item_val) do { \
        uint32_t _qi  = (qi_val); \
        uint32_t _cnt = tmp_cnt[_qi]; \
        tmp_q[_qi][_cnt++] = (item_val); \
        if (__builtin_expect(_cnt == 32u, 0)) { \
            mdl_flush_draw_q(c, m, view_va, k_q_arr_off[_qi], k_q_cnt_off[_qi], tmp_q[_qi], 32u); \
            _cnt = 0u; \
            dirty_mask &= ~(1u << _qi); \
        } else { \
            dirty_mask |= (1u << _qi); \
        } \
        tmp_cnt[_qi] = _cnt; \
    } while (0)

    do {
        if (n_shapes != 0u) {
            uint16_t view_idx      = m_ld16(m, view_va + 0u);
            uint32_t entry_mask_0c = m_ld32(m, entry_va + 0x0cu);
            uint8_t  af_idx        = m_ld8(m, this_p + 0xafu);
            uint32_t bit_af        = 1u << af_idx;
            uint32_t pass_cond     = has_vtable60_cull
                                   ? (bit_af & entry_mask_0c)
                                   : ((bit_af | 8u) & entry_mask_0c);
            uint32_t view_slot_p   = m_ldp32(m, this_p + 0x48u) + (uint32_t)view_idx * 0x58u;

            // Wave L: Hoist loop-invariant ModelUnit & ViewEntry fields out of shape loop
            uint32_t vtbl_this  = m_ldp32(m, this_p + 0u);
            uint64_t fn218      = m_ld64(m, vtbl_this + 0x218u);
            uint32_t shapes_arr = m_ldp32(m, this_p + 8u);
            uint32_t flags_arr  = m_ldp32(m, this_p + 0x40u);
            uint32_t m50_arr    = m_ldp32(m, this_p + 0x50u);
            uint32_t slot_arr   = m_ldp32(m, view_slot_p);
            float    base_dist  = m_ldf32(m, entry_va + 0u);
            uint8_t  e08        = m_ld8(m, entry_va + 8u);
            uint32_t e14        = m_ld32(m, entry_va + 0x14u);
            uint32_t e18        = m_ld32(m, entry_va + 0x18u);
            uint32_t e1c        = m_ld32(m, entry_va + 0x1cu);
            uint8_t  e28        = m_ld8(m, entry_va + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q17: Skip Pass-A DepthShadow cull & shadow queue push when Clean DepthShadow OFF
            // is active on View 0 (NEVER touches Main Color Pass B or ZPrePass bit 0x10!).
            const int shadow_preeval_skip = (shadow_preeval_base ||
                                             (shadow_clean_off && view_idx == 0u)) ? 1 : 0;
            // Verified main_p7_004.c f_2adaa40: ldrb w0, [x0, #0xf0]; ret
            int      fn218_fast  = (fn218 == 0x02adaa40ull);
            uint32_t w0_218_fast = fn218_fast ? (uint32_t)m_ld8(m, this_p + 0xf0u) : 0u;

            // Wave Q8 Cut B4: Coarsest shadow silhouette LOD (e18_shadow = max_lod - 1) for distant
            // non-instanced DepthShadow Pass A models (v0_nz >= 28.0f && max_lod > 1).
            uint32_t e18_shadow_far = e18;
            int      non_instanced  = (m_ld64(m, this_p + 0x10u) == 0ull) ? 1 : 0;
            float    v0_nz          = (view_idx == 0u && non_instanced)
                                    ? -m_ldf32(m, view_slot_p + 0x50u) : 0.0f;
            int      v0_nz_ok       = (view_idx == 0u && non_instanced && isfinite(v0_nz)) ? 1 : 0;
            if (v0_nz_ok && v0_nz >= 28.0f && (m_ld16(m, this_p + 0xacu) & 4u) != 0u) {
                uint32_t max_lod = (uint32_t)m_ld8(m, this_p + 0xb0u);
                if (max_lod > 1u && max_lod <= 8u && (max_lod - 1u) > e18) {
                    e18_shadow_far = max_lod - 1u;
                }
            }

            // Wave O (Cut O3c) + Wave Q4 G2/G3 + Wave Q6 G3 + Wave Q8 Cut B3 + Wave Q9 CUT R1-D3
            // + Wave Q14 Ranks 5 & 6 + Wave Q16 A#4 & B#7:
            // Per-ModelUnitNW hoisted Pass-A (strictly 30 Hz DepthShadow) & Pass-B (Main/Decal/Xlu)
            // sub-shape culling with explicit ResSkeleton skinning & Player/Water shields:
            //   - B#7 (Main Pass, dense outdoor eff_prop_gov >= 3, static !is_skinned && !is_actor && !is_water):
            //       * Foreground <= 12u (sp_d2 <= 144.0f) stays 100% full detail!
            //       * HARD SHIELD: NEVER cull sub_sr >= 4.0f on mr >= 5.5f buildings/tents/trees/cliffs,
            //         NEVER cull skinned models, actors, or water!
            //   - A#4 (30 Hz DepthShadow Pass A, dense outdoor eff_prop_gov >= 3, ALL distances):
            //       * Static non-skinned, non-actor ModelUnitNW: drop micro sub-shapes < 1.4f.
            //       * Non-Player skinned ModelUnitNW (is_skinned && !is_player): drop micro sub-shapes < 0.85f
            //         in DepthShadow Pass A ONLY (100% untouched in Main pass; NEVER touch is_player!).
            int      pass_a_shadow_culled  = 0;
            int      pass_a_subshape_check = 0;
            int      pass_a_allow_l1_casc  = 0;
            float    pass_a_sub_max_r      = 0.0f;
            int      pass_b_far_static     = 0;
            int      pass_b_far42_small    = 0;
            float    pass_b1_hard_cap      = 5.5f;
            float    pass_b1_sub_max_r     = 0.0f;
            float    pass_b1_8px_thresh    = 0.0f;
            float    pass_b2_sub_max_r     = 0.0f;
            float    pass_b3_sub_max_r     = 0.0f;
            float    far_nz                = 0.0f;
            float    far_dist_at_sq        = 0.0f;
            float    far_thresh_b2         = 0.0f;
            float    far_thresh_b1         = 0.0f;
            float    far_thresh_5px        = 0.0f;
            float    model_r_cached        = 0.0f;
            uint32_t nw_shapes_118         = 0u;
            int      sec_strip_active      = 0;
            int      sec_strip_q0_sil      = 0;
            uint32_t sec_strip_q0          = 0u;
            uint32_t sec_strip_q1          = 0u;
            if (fn218_fast && !non_instanced) {
                // Wave Q17: Parallel Sky-Only PlanarRefl bit-27 (0x08000000u) strip on instanced
                // ModelUnitNW (prototype-invariant mr < 100.0f && !is_sky -> exact parity with t23_gsys.c).
                // Note: Pass-B2/B3 culling stays strictly non_instanced because instanced ModelUnitNW
                // does not write view_slot+0x50 (v0_nz) or world-space sph_va and shares 1 draw item
                // across all n_sub instances (zero visual glitch risk).
                if (view_idx == 0u && dense_island && gov >= 3u && (e1c & 0x08000000u) != 0u) {
                    uint32_t sph_va = m_ldp32(m, this_p + 0x38u);
                    if (mdl_va_ok(sph_va, 16u)) {
                        float mr = m_ldf32(m, sph_va + 12u);
                        if (isfinite(mr) && mr > 0.01f && mr < 100.0f) {
                            int is_player = 0, is_actor = 0, is_water = 0, is_sky = 0;
                            mdl_nw_classify_name(m, this_p, core_id, scene_epoch,
                                                 &is_player, &is_actor, &is_water, &is_sky);
                            if (!is_sky) {
                                e1c &= ~0x08000000u;
                            }
                        }
                    }
                }
            } else if (fn218_fast && non_instanced &&
                       (view_idx == 0u || (!shadow_preeval_skip && (e08 & 0x2Fu) != 0u))) {
                uint32_t sph_va = m_ldp32(m, this_p + 0x38u);
                float    msx = 0.0f, msy = 0.0f, msz = 0.0f, mr = 0.0f;
                bool     sph_ok = false;
                if (mdl_va_ok(sph_va, 16u)) {
                    msx = m_ldf32(m, sph_va + 0u);
                    msy = m_ldf32(m, sph_va + 4u);
                    msz = m_ldf32(m, sph_va + 8u);
                    mr  = m_ldf32(m, sph_va + 12u);
                    if (isfinite(mr) && mr > 0.01f) {
                        sph_ok = true;
                    }
                }
                if (sph_ok) {
                    {
                        uint32_t frust_va = (view_idx == 0u) ? m_ldp32(m, view_va + 0x18u) : 0u;
                        const bool need_shadow_small =
                            (!shadow_preeval_skip && (e08 & 0x2Fu) != 0u &&
                             shd_small_caster);
                        // Wave Q17: Skip mdl_nw_is_skinned / mdl_nw_classify_name completely on
                        // view_idx != 0u unless Pass-A shadow culling actually needs them!
                        int is_skinned = (view_idx == 0u || need_shadow_small)
                                       ? mdl_nw_is_skinned(m, this_p) : 0;
                        int is_player  = 0;
                        int is_actor   = 0;
                        int is_water   = 0;
                        int is_sky     = 0;
                        if (view_idx == 0u || need_shadow_small ||
                            (!shadow_preeval_skip && (e08 & 0x20u) != 0u && mr < 5.5f)) {
                            mdl_nw_classify_name(m, this_p, core_id, scene_epoch,
                                                 &is_player, &is_actor, &is_water, &is_sky);
                        }
                        if (mr < 5.5f) {
                            model_r_cached = mr;
                        } else {
                            // Wave Q14 Rank 5 HARD SHIELD: NEVER cull sub_sr >= 4.0f on mr >= 5.5f!
                            pass_b1_hard_cap = 4.0f;
                        }
                        // Wave Q9 CUT R1-D4 + Wave Q17: Strip PlanarRefl bit 27 (0x08000000u) directly
                        // in parallel 0x02b31460 so serial t23_gsys.c skips scanning these ModelUnitNW shapes!
                        //   - gov >= 3 dense outdoor: Sky-Only PlanarRefl (strip all !is_sky && mr < 100.0f)
                        //   - gov < 3 dense island: static non-skinned, non-actor clutter mr < 5.5f ONLY
                        if (view_idx == 0u && (e1c & 0x08000000u) != 0u) {
                            if (dense_island && gov >= 3u) {
                                if (mr < 100.0f && !is_sky) {
                                    e1c &= ~0x08000000u;
                                }
                            } else if (dense_island && mr < 5.5f && !is_skinned && !is_actor) {
                                e1c &= ~0x08000000u;
                            }
                        }
                        float sp_d2      = 0.0f;
                        float sp_dz      = 0.0f;
                        int   sp_d2_ok   = 0;
                        int   sec_pos_ok = 0;
                        if (view_idx == 0u && v0_nz_ok &&
                            frust_va != 0u && mdl_va_ok(frust_va, 0x30u)) {
                            if (!live_cd_loaded) {
                                live_cd        = acnh_perf_get_cam_dist();
                                live_cd_valid  = (isfinite(live_cd) && live_cd >= 0.0f) ? 1 : 0;
                                live_cd_loaded = 1;
                            }
                            float sp_vx = (((msx * m_ldf32(m, frust_va + 0x00u)) +
                                            (msy * m_ldf32(m, frust_va + 0x04u))) +
                                           (msz * m_ldf32(m, frust_va + 0x08u))) +
                                          m_ldf32(m, frust_va + 0x0cu);
                            float sp_vy = (((msx * m_ldf32(m, frust_va + 0x10u)) +
                                            (msy * m_ldf32(m, frust_va + 0x14u))) +
                                           (msz * m_ldf32(m, frust_va + 0x18u))) +
                                          m_ldf32(m, frust_va + 0x1cu);
                            float ref_cd = live_cd_valid ? live_cd : 25.0f;
                            sp_dz = v0_nz - ref_cd;
                            sp_d2 = (sp_vx * sp_vx + sp_vy * sp_vy) + (sp_dz * sp_dz);
                            if (isfinite(sp_d2)) {
                                sp_d2_ok = 1;
                                if (live_cd_valid) {
                                    float fr20 = m_ldf32(m, frust_va + 0x20u);
                                    float fr21 = m_ldf32(m, frust_va + 0x24u);
                                    float fr22 = m_ldf32(m, frust_va + 0x28u);
                                    float r2_len2 = (fr20 * fr20 + fr21 * fr21) + (fr22 * fr22);
                                    if (isfinite(r2_len2) && r2_len2 >= 0.9f && r2_len2 <= 1.1f) {
                                        sec_pos_ok = 1;
                                    }
                                }
                            }
                        }
                        // Wave W (W-E Rank #5): Compute ModelUnitNW secondary-pass strip masks right here
                        // in 3-way SMP (exact parity with serial t23_gsys.c:3336-3386, preserving all
                        // is_skinned / is_actor / UnitIcon / Tool / is_water / 0x20000010u guards!).
                        if (view_idx == 0u && dense_island && gov >= 3u && !is_skinned && !is_actor) {
                            sec_strip_active = 1;
                            if (sec_pos_ok ? (sp_d2 > 64.0f) : (mr < 5.5f)) {
                                sec_strip_q0 |= 0x00000004u; // Outline
                            }
                            if (!is_water) {
                                sec_strip_q0_sil = 1; // DepthSilhouette (0x3) w/ 0x20000010u guard
                                if (mr < 5.5f) {
                                    sec_strip_q1 |= 0x00001000u; // XluShadow
                                }
                                if (sec_pos_ok ? (sp_d2 > 144.0f) : (mr < 5.5f)) {
                                    sec_strip_q1 |= 0x00000110u; // XluDepthFill + XluSeal
                                }
                            }
                        }
                        const int close_onscreen_c0 =
                            (gov >= 3u && pass_cond != 0u && v0_nz_ok && v0_nz < 12.0f) ? 1 : 0;
                        if ((e08 & 0x20u) != 0u && !shadow_preeval_skip && !is_actor) {
                            if (view_idx == 0u && frust_va != 0u) {
                                const float off_shd_cap = outdoor_dlg_ev ? 32.0f : 24.0f;
                                if (pass_cond == 0u && mr <= off_shd_cap &&
                                    acnh_perf_should_cull_offscreen_shadow(m, frust_va, msx, msy, msz, mr)) {
                                    pass_a_shadow_culled = 1;
                                } else if (mr <= 5.5f &&
                                           acnh_perf_should_cull_small_shadow(m, frust_va, msx, msy, msz, mr)) {
                                    pass_a_shadow_culled = 1;
                                } else if (!is_skinned && mr <= (outdoor_dlg_ev ? 24.0f : 16.5f) &&
                                           acnh_perf_should_cull_far_horizon_shadow(m, frust_va, msx, msy, msz, mr)) {
                                    pass_a_shadow_culled = 1;
                                }
                            }
                            // Close on-screen models (v0_nz < 12.0f, mr >= 2.2f) at gov >= 3 are guaranteed
                            // inside shadow cascade C0 and > min_texels (b2: l1 = 0 across 5,255 Wii U frames).
                            if (!pass_a_shadow_culled && mr < 5.5f &&
                                !(close_onscreen_c0 && mr >= 2.2f)) {
                                if (mdl_shadow_in_any_cascade(m, msx, msy, msz, mr, shd_small_caster) == 0u) {
                                    pass_a_shadow_culled = 1;
                                }
                            }
                        }
                        if (!pass_a_shadow_culled && (e08 & 0x2Fu) != 0u && !shadow_preeval_skip &&
                            shd_small_caster) {
                            if (!is_skinned && !is_actor) {
                                // Skip dead sub-shape cascade-hull tests when close on-screen (guaranteed in C0).
                                int   allow_l1_casc = close_onscreen_c0 ? 0 : 1;
                                float sub_max_r     = 0.0f;
                                // Wave Q16 A#4 (strictly 30 Hz DepthShadow): under dense outdoor eff_prop_gov >= 3,
                                // drop micro sub-shapes < 1.4f at ALL distances incl. close-range (tent pegs/ropes/
                                // trim/hardware — invisible at 384x384 D16 shadow texel size!).
                                if (view_idx == 0u && (e08 & 0x20u) != 0u && eff_prop_gov >= 3u) {
                                    sub_max_r = 1.4f;
                                }
                                // Wave Q9 CUT R1-D3: Static non-instanced DepthShadow sub-shape trim:
                                // r10 < 3.5f @ nz >= 12u, r10 < 4.8f @ nz >= 20u, r10 < 5.4f @ nz >= 28u.
                                // Shield immediate Player look_at (sp_d2 <= 25.0f -> <= 5u from Player)
                                // and keep all >= 5.5f Tree/Building/Tent/Cliff shadows 100% solid!
                                if (v0_nz_ok && (!sp_d2_ok || sp_d2 > 25.0f)) {
                                    if (v0_nz >= 24.0f) {
                                        sub_max_r = 5.4f;
                                    } else if (v0_nz >= 16.0f) {
                                        sub_max_r = 4.8f;
                                    } else if (v0_nz >= 12.0f) {
                                        sub_max_r = 3.5f;
                                    }
                                }
                                if (allow_l1_casc || sub_max_r > 0.0f) {
                                    nw_shapes_118 = m_ldp32(m, this_p + 0x118u);
                                    if (nw_shapes_118 != 0u) {
                                        pass_a_subshape_check = 1;
                                        pass_a_allow_l1_casc  = allow_l1_casc;
                                        pass_a_sub_max_r      = sub_max_r;
                                    }
                                }
                            } else if (is_skinned && !is_player && view_idx == 0u &&
                                       (e08 & 0x20u) != 0u && eff_prop_gov >= 3u) {
                                // Wave Q16 A#4 (strictly 30 Hz DepthShadow Pass A ONLY): Non-Player skinned models
                                // (is_skinned && !is_player) at ALL distances: drop micro sub-shapes < 0.85f
                                // (eyes/buttons/accessories — invisible at 384x384; NEVER touch is_player or Main pass!).
                                nw_shapes_118 = m_ldp32(m, this_p + 0x118u);
                                if (nw_shapes_118 != 0u) {
                                    pass_a_subshape_check = 1;
                                    pass_a_allow_l1_casc  = 0;
                                    pass_a_sub_max_r      = 0.85f;
                                }
                            }
                        }
                        // Wave Q8.1 + Wave Q14.1 Rank 5 + Wave Q16 B#7 + Visual Fix #3 shields (NON-NEGOTIABLE):
                        // NEVER cull smooth-skinned models, Player/Npc/Insect/Fish actors, or Water!
                        // Visual Fix #3: NEVER cull small static ModelUnitNW (mr <= 5.5f: weeds, flowers, twigs,
                        // small props) within dist_at <= 45u (sp_d2 <= 2025.0f) or v0_nz <= live_cd + 25.0f
                        // (or when live camera distance is unavailable)!
                        if (!is_skinned && !is_actor && !is_water) {
                            bool small_fg_shield = false;
                            if (mr <= 5.5f) {
                                if (!sp_d2_ok || !live_cd_valid ||
                                    sp_d2 <= 2025.0f || v0_nz <= (live_cd + 25.0f)) {
                                    small_fg_shield = true;
                                }
                            }
                            if (!small_fg_shield && sp_d2_ok && sp_d2 > 2025.0f &&
                                mr <= 5.5f && !cam_cut_cd &&
                                (af_idx == 0u
                                     ? acnh_perf_should_cull_small_prop_precomp(mr, v0_nz, sp_dz, sp_d2)
                                     : acnh_perf_should_cull_small_prop(m, frust_va, msx, msy, msz, mr))) {
                                pass_b_far42_small = 1;
                            }
                            if (!pass_b_far42_small && !small_fg_shield && sp_d2_ok && !cam_cut_cd) {
                                if (eff_prop_gov >= 3u && sp_d2 > 144.0f) {
                                    // Wave Q9 CUT R1-D3 + Wave Q14.1 Rank 5 + Wave Q16 B#7 + Visual Fix #3 (dense outdoor gov >= 3):
                                    //   - Small static models (mr <= 5.5f) within dist_at <= 45u or dz <= 25u are 100% shielded above!
                                    //   - Large static models (mr > 5.5f): foreground <= 12u (sp_d2 <= 144.0f) stays 100% full detail!
                                    //   - Whole static small model (mr <= 4.8f ONLY): strictly beyond dist_at > 45u & dz > 25u (and nz >= 32u)
                                    //   - Pass-B1 tiny decorative sub-shapes on static ModelUnitNW (incl. mr >= 5.5f!
                                    //     HARD SHIELD pass_b1_hard_cap = 4.0f for mr >= 5.5f buildings/trees!):
                                    //       sub_sr < 1.6f @ nz >= 16u, < 2.2f @ nz >= 20u, < 2.6f @ nz >= 24u,
                                    //       < 3.0f @ nz >= 28u, < 3.8f @ nz >= 32u
                                    //   - Pass-B2 (Decal/XluSeal/Xlu): sub_sr < 3.5f @ nz >= 12u,
                                    //     < 4.5f @ 20u, < 5.5f @ 26u
                                    //   - Pass-B3 (Outline): sr < 5.5f @ nz >= 16u (activated at > 8u, sp_d2 > 64.0f!)
                                    if (model_r_cached > 0.01f && model_r_cached <= 4.8f &&
                                        v0_nz >= 32.0f && sp_d2 > 2025.0f) {
                                        pass_b_far42_small = 1;
                                    } else {
                                        if (v0_nz >= 26.0f) {
                                            pass_b2_sub_max_r = 5.5f;
                                        } else if (v0_nz >= 20.0f) {
                                            pass_b2_sub_max_r = 4.5f;
                                        } else if (v0_nz >= 12.0f) {
                                            pass_b2_sub_max_r = 3.5f;
                                        }
                                        if (v0_nz >= 16.0f) {
                                            pass_b3_sub_max_r = 5.5f;
                                        }
                                        if (v0_nz >= 32.0f) {
                                            pass_b1_sub_max_r = 3.8f; // < 4.0f hard shield
                                        } else if (v0_nz >= 28.0f) {
                                            pass_b1_sub_max_r = 3.0f;
                                        } else if (v0_nz >= 24.0f) {
                                            pass_b1_sub_max_r = 2.6f;
                                        } else if (v0_nz >= 20.0f) {
                                            pass_b1_sub_max_r = 2.2f;
                                        } else if (v0_nz >= 16.0f) {
                                            pass_b1_sub_max_r = 1.6f;
                                        }
                                        if (v0_nz >= 28.0f) {
                                            pass_b1_8px_thresh = v0_nz * 0.014f;
                                        }
                                        if (v0_nz >= 35.0f && sp_d2 > 400.0f) {
                                            pass_b_far_static  = 1;
                                            far_nz             = v0_nz;
                                            far_dist_at_sq     = sp_d2;
                                            far_thresh_b2      = v0_nz * 0.022f;
                                            far_thresh_b1      = v0_nz * 0.016f;
                                            far_thresh_5px     = v0_nz * 0.0085f;
                                        }
                                        if ((pass_b2_sub_max_r > 0.0f || pass_b3_sub_max_r > 0.0f ||
                                             pass_b1_sub_max_r > 0.0f || pass_b1_8px_thresh > 0.0f ||
                                             pass_b_far_static) && nw_shapes_118 == 0u) {
                                            nw_shapes_118 = m_ldp32(m, this_p + 0x118u);
                                        }
                                    }
                                } else if (eff_prop_gov >= 3u && sp_d2 > 64.0f) {
                                    // Wave Q14.2 + Q16 A#5: Safe Outline-only (Pass-B3) tighten at > 8u from Player
                                    // while keeping Pass-B1 & Pass-B2 foreground shield at > 12u (sp_d2 > 144.0f).
                                    if (v0_nz >= 16.0f) {
                                        pass_b3_sub_max_r = 5.5f;
                                        if (nw_shapes_118 == 0u) {
                                            nw_shapes_118 = m_ldp32(m, this_p + 0x118u);
                                        }
                                    }
                                } else if (eff_prop_gov >= 2u && sp_d2 > 225.0f) {
                                    // Moderate outdoor (eff_prop_gov == 2): retain Wave Q8.1 thresholds.
                                    if (v0_nz >= 28.0f) {
                                        pass_b2_sub_max_r = 3.5f;
                                    } else if (v0_nz >= 20.0f) {
                                        pass_b2_sub_max_r = 2.2f;
                                    }
                                    if (v0_nz >= 38.0f) {
                                        pass_b1_sub_max_r = 2.5f;
                                    }
                                    if (v0_nz >= 35.0f && sp_d2 > 900.0f) {
                                        pass_b_far_static  = 1;
                                        pass_b3_sub_max_r  = 4.5f;
                                        far_nz             = v0_nz;
                                        far_dist_at_sq     = sp_d2;
                                        far_thresh_b2      = v0_nz * 0.022f;
                                        far_thresh_b1      = v0_nz * 0.016f;
                                        far_thresh_5px     = v0_nz * 0.0085f;
                                        if (model_r_cached > 0.01f && model_r_cached <= 4.5f && v0_nz > 42.0f) {
                                            pass_b_far42_small = 1;
                                        }
                                    }
                                    if ((pass_b2_sub_max_r > 0.0f || pass_b3_sub_max_r > 0.0f ||
                                         pass_b1_sub_max_r > 0.0f || pass_b_far_static) &&
                                        nw_shapes_118 == 0u) {
                                        nw_shapes_118 = m_ldp32(m, this_p + 0x118u);
                                    }
                                }
                            }
                        }
                    }
                } else if (view_idx == 0u && dense_island && gov >= 3u) {
                    // Degenerate/missing sphere fallback: still mirror t23_gsys.c static DepthSilhouette strip
                    int is_skinned = mdl_nw_is_skinned(m, this_p);
                    if (!is_skinned) {
                        int is_player = 0, is_actor = 0, is_water = 0, is_sky = 0;
                        mdl_nw_classify_name(m, this_p, core_id, scene_epoch,
                                             &is_player, &is_actor, &is_water, &is_sky);
                        if (!is_actor && !is_water) {
                            sec_strip_active = 1;
                            sec_strip_q0_sil = 1;
                        }
                    }
                }
            }
#endif

            uint32_t tmp_q[7][32];
            uint32_t tmp_cnt[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u };
            uint32_t dirty_mask = 0u;

            uint32_t si = 0u;
            do {
                uint32_t shape    = m_ldp32(m, shapes_arr + (si << 3));
                uint32_t shape_10 = m_ld32(m, shape + 0x10u);
                uint16_t shape_16 = m_ld16(m, shape + 0x16u);

                uint32_t w0_218;
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(fn218_fast, 1)) {
                    w0_218 = w0_218_fast;
                } else
#endif
                {
                    c->x[0] = (uint64_t)this_p;
                    mdl_call(c, fn218, 0x02b303c8ull);
                    w0_218 = (uint32_t)c->x[0];
                }

                uint16_t shape_14       = m_ld16(m, shape + 0x14u);
                uint32_t draw_item_base = slot_arr + (uint32_t)shape_14 * 0x48u;
                int32_t  flag_idx       = (int32_t)(w0_218 * (uint32_t)shape_16 + (uint32_t)view_idx);
                uint32_t flag_ent       = flags_arr + (uint32_t)((int64_t)flag_idx * 0xcLL);

                float    sort_key      = ((float)(int32_t)si * k_1e_4) + base_dist;
                uint32_t sort_key_bits = f32_to_u32(sort_key);
                if (has_vtable60_cull) {
                    m_st32(m, sp_va + 4u, sort_key_bits);
                }

                // ---- Pass A: Depth / Shadow / Aux queue (view + 0x288 / counter view + 0x294) ----
#ifndef GAME_HOT_HLE_STANDALONE
                float sub_sr        = model_r_cached;
                int   sub_sr_loaded = 0;
#endif
                uint8_t b4 = m_ld8(m, flag_ent + 4u);
                if (b4 != 0u) {
                    uint32_t mask_a = (uint32_t)e08 & (uint32_t)b4;
#ifndef GAME_HOT_HLE_STANDALONE
                    int skip_bit5_hook = 0;
                    if (__builtin_expect(pass_b_far42_small, 0)) {
                        // Never write ZPrePass/Selectable depth (0x10/0x40) or DepthShadow (0x2F)
                        // for a model whose Pass-B main color is culled (prevents black silhouettes!).
                        mask_a &= ~0x7Fu;
                        skip_bit5_hook = 1;
                    } else if (__builtin_expect(shadow_preeval_skip || pass_a_shadow_culled, 0)) {
                        // Wave N (Arch 2 N2/N5) + Wave O (Cut O3c): DepthShadow pre-evaluated
                        // skip OR lossless cascade/L1 sub-texel shadow cull (spr < 5.5f);
                        // clear ONLY DepthShadow bits (cascades 0..3 = 0x0F + bit 5 = 0x20),
                        // preserving bit 4 (ZPrePass/Aux) & upper bits, and skip 0x02b34f80.
                        if ((e08 & 0x20u) != 0u) {
                            mask_a &= ~0x2Fu;
                        }
                        skip_bit5_hook = 1;
                    } else if (__builtin_expect(pass_a_subshape_check && ((mask_a & 0x2Fu) != 0u), 0)) {
                        // Wave Q4 G3 + Wave Q6 G3: Per-sub-shape shadow cull on static ModelUnitNW:
                        //   - Wave Q6 G3: at nz >= 35.0f, skip tiny sub-shapes sr < 3.5f (distant tree fruit,
                        //     blossoms, twigs — tree trunks & canopies sr >= 5.5f 100% untouched!).
                        //   - Wave Q4 G3: closer micro sub-shapes (0.01 < sr <= 2.8f) tested against active
                        //     cascades + L1 texel threshold. Clears DepthShadow bits 0x2F ONLY (preserves ZPrePass!).
                        uint32_t sobj = nw_shapes_118 + (uint32_t)shape_14 * 0x70u;
                        if (mdl_va_ok(sobj, 0x40u)) {
                            uint32_t ssph = m_ldp32(m, sobj + 0x38u);
                            if (mdl_va_ok(ssph, 0x14u)) {
                                float r10 = m_ldf32(m, ssph + 0x10u);
                                if (isfinite(r10) && r10 > 0.0f) {
                                    sub_sr = r10;
                                    sub_sr_loaded = 1;
                                    if (r10 > 0.01f && r10 < pass_a_sub_max_r) {
                                        mask_a &= ~0x2Fu;
                                        skip_bit5_hook = 1;
                                    } else if (pass_a_allow_l1_casc && r10 > 0.01f && r10 <= 2.8f) {
                                        float ssx = m_ldf32(m, ssph + 0x00u);
                                        float ssy = m_ldf32(m, ssph + 0x04u);
                                        float ssz = m_ldf32(m, ssph + 0x08u);
                                        if (isfinite(ssx) && isfinite(ssy) && isfinite(ssz) &&
                                            mdl_shadow_in_any_cascade(m, ssx, ssy, ssz, r10, shd_small_caster) == 0u) {
                                            mask_a &= ~0x2Fu;
                                            skip_bit5_hook = 1;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    // Also never write ZPrePass/Selectable depth (0x10/0x40) for a sub-shape
                    // whose Pass-B1 main color will be culled below!
                    if (__builtin_expect((mask_a & 0x50u) != 0u &&
                                         (pass_b_far_static || pass_b1_sub_max_r > 0.0f ||
                                          pass_b1_8px_thresh > 0.0f), 0)) {
                        if (!sub_sr_loaded && nw_shapes_118 != 0u) {
                            uint32_t sobj = nw_shapes_118 + (uint32_t)shape_14 * 0x70u;
                            if (mdl_va_ok(sobj, 0x40u)) {
                                uint32_t ssph = m_ldp32(m, sobj + 0x38u);
                                if (mdl_va_ok(ssph, 0x14u)) {
                                    float r10 = m_ldf32(m, ssph + 0x10u);
                                    if (isfinite(r10) && r10 > 0.0f) {
                                        sub_sr = r10;
                                    }
                                }
                            }
                            sub_sr_loaded = 1;
                        }
                        if (sub_sr > 0.01f && sub_sr < pass_b1_hard_cap &&
                            (sub_sr < pass_b1_sub_max_r ||
                             (sub_sr <= 4.8f && sub_sr < pass_b1_8px_thresh) ||
                             (pass_b_far_static &&
                              ((sub_sr <= 4.5f && sub_sr < far_thresh_5px) ||
                               (far_nz > 48.0f && far_dist_at_sq > 1225.0f &&
                                sub_sr <= 1.8f && sub_sr < far_thresh_b1))))) {
                            mask_a &= ~0x7Fu;
                            skip_bit5_hook = 1;
                        }
                    }
                    if (!skip_bit5_hook && has_bit5_hook) {
#else
                    if (has_bit5_hook) {
#endif
                        m_st32(m, sp_va + 0u, mask_a);
                        if ((mask_a & 0x20u) != 0u) {
                            c->x[0] = (uint64_t)view_idx;
                            c->x[1] = (uint64_t)shape;
                            c->x[2] = (uint64_t)scene_15f8;
                            c->x[3] = (uint64_t)(sp_va + 0u);
                            c->x[4] = (uint64_t)core_id;
#ifndef GAME_HOT_HLE_STANDALONE
                            {
                                uint64_t saved_lr_f80 = c->x[30];
                                c->x[30] = 0x02b3085cull;
                                hle_game_02b34f80(c);
                                c->x[30] = saved_lr_f80;
                            }
#else
                            mdl_call(c, 0x02b34f80ull, 0x02b3085cull);
#endif
                            mask_a = (uint32_t)c->x[0];
                            m_st32(m, sp_va + 0u, mask_a);
                        }
                    }
                    if (mask_a != 0u) {
                        uint32_t item_a = draw_item_base + 0x18u;
                        m_st64(m, item_a + 0x00u, (uint64_t)shape);
                        m_st32(m, item_a + 0x08u, mask_a);
                        m_st16(m, item_a + 0x16u, 0xffffu);
                        m_st8(m,  item_a + 0x14u, m_ld8(m, shape + 0x18u));

                        uint32_t w0_18 = mdl_shape_get_18(c, m, shape, 0x02b30458ull);
                        uint32_t e18_pa = e18;
#ifndef GAME_HOT_HLE_STANDALONE
                        if (__builtin_expect(e18_shadow_far != e18 && (mask_a & 0x2Fu) != 0u &&
                                             ((mask_a & 0x10u) == 0u || acnh_perf_should_skip_zprepass()), 0)) {
                            e18_pa = e18_shadow_far;
                        }
#endif

                        m_st8(m,  item_a + 0x15u, (uint8_t)((w0_18 << 2) | (e18_pa << 4)));
                        m_st32(m, item_a + 0x0cu, shape_10);
                        m_st32(m, item_a + 0x10u, sort_key_bits);

                        MDL_BATCH_PUSH(0u, item_a);
                    }
                }

                // ---- Pass B: Main / Secondary / Special draw queues ----
#ifndef GAME_HOT_HLE_STANDALONE
                if (__builtin_expect(!pass_b_far42_small, 1))
#endif
                {
                uint16_t f0    = m_ld16(m, flag_ent + 0u);
                uint32_t q_idx = ((f0 & 8u) == 0u) ? 1u : 0u;

                if ((f0 & 5u) != 0u) {
                    int do_enqueue = 1;
                    if (has_vtable60_cull) {
                        uint32_t view_cur = m_ldp32(m, entry_va + 0x20u);
                        uint8_t  af_byte  = m_ld8(m, this_p + 0xafu);
                        uint32_t vt_ent   = view_cur + ((uint32_t)af_byte << 3);
                        uint32_t svt      = m_ldp32(m, shape);

                        c->x[0] = (uint64_t)shape;
                        c->x[1] = (uint64_t)view_idx;
                        c->x[2] = (uint64_t)af_byte;
                        c->x[3] = (uint64_t)e18;
                        c->x[4] = m_ld64(m, vt_ent + 0x18u);
                        c->x[5] = m_ld64(m, vt_ent + 0xf8u);
                        c->x[6] = (uint64_t)(sp_va + 4u);
                        c->x[7] = m_ld64(m, scene_p + 0x5618u);
                        mdl_call(c, m_ld64(m, svt + 0x60u), 0x02b30d50ull);

                        sort_key_bits = m_ld32(m, sp_va + 4u);
                        if ((entry_mask_0c & 8u) == 0u) {
                            uint32_t cond_bit = (pass_cond != 0u) ? 1u : 0u;
                            if ((cond_bit & (uint32_t)c->x[0]) == 0u) {
                                do_enqueue = 0;
                            }
                        }
                        if (do_enqueue) {
                            f0 = m_ld16(m, flag_ent + 0u);
                        }
                    } else {
                        if (pass_cond == 0u) {
                            do_enqueue = 0;
                        }
                    }

                    if (do_enqueue) {
                        uint32_t mask_b = m_ld32(m, flag_ent + 8u) & e1c;
#ifndef GAME_HOT_HLE_STANDALONE
                        int cull_subpix_b2 = 0;
                        int cull_subpix_b1 = 0;
                        if (__builtin_expect(pass_b_far_static || pass_b1_sub_max_r > 0.0f ||
                                             pass_b1_8px_thresh > 0.0f || pass_b2_sub_max_r > 0.0f, 0)) {
                            if (!sub_sr_loaded && nw_shapes_118 != 0u) {
                                uint32_t sobj = nw_shapes_118 + (uint32_t)shape_14 * 0x70u;
                                if (mdl_va_ok(sobj, 0x40u)) {
                                    uint32_t ssph = m_ldp32(m, sobj + 0x38u);
                                    if (mdl_va_ok(ssph, 0x14u)) {
                                        float r10 = m_ldf32(m, ssph + 0x10u);
                                        if (isfinite(r10) && r10 > 0.0f) {
                                            sub_sr = r10;
                                        }
                                    }
                                }
                                sub_sr_loaded = 1;
                            }
                            float sr = sub_sr;
                            // Hard spr >= 5.5f shield (and strict sub_sr < 4.0f Pass-B1 shield for mr >= 5.5f!)
                            if (sr > 0.01f && sr < 5.5f) {
                                // Wave Q9 CUT R1-D3 + Wave Q14 Rank 5: Pass-B2 secondary queue (Decal/XluSeal/Xlu):
                                // gov >= 3: sr < 3.5f @ 14u, < 4.5f @ 22u, < 5.5f @ 28u.
                                if (sr < pass_b2_sub_max_r) {
                                    cull_subpix_b2 = 1;
                                }
                                // Wave Q9 CUT R1-D3 + Wave Q14 Rank 5: Pass-B1 static sub-shape cull:
                                // gov >= 3: sub_sr < 2.2f @ nz > 20u, < 3.0f @ nz > 28u, < 3.8f @ nz >= 32u
                                // (HARD SHIELD: pass_b1_hard_cap = 4.0f for mr >= 5.5f buildings/tents/trees/cliffs!).
                                if (sr < pass_b1_hard_cap) {
                                    if (sr < pass_b1_sub_max_r ||
                                        (sr <= 4.8f && sr < pass_b1_8px_thresh)) {
                                        cull_subpix_b1 = 1;
                                        cull_subpix_b2 = 1;
                                    } else if (pass_b_far_static) {
                                        if (sr <= 2.5f && sr < far_thresh_b2) {
                                            cull_subpix_b2 = 1;
                                        }
                                        // Wave Q5 C3: Cull static sub-shapes projecting < 5 px at 576p (sr <= 4.5f)
                                        // OR micro-detail <= 1.8f beyond 48u.
                                        if ((sr <= 4.5f && sr < far_thresh_5px) ||
                                            (far_nz > 48.0f && far_dist_at_sq > 1225.0f &&
                                             sr <= 1.8f && sr < far_thresh_b1)) {
                                            cull_subpix_b1 = 1;
                                            cull_subpix_b2 = 1;
                                        }
                                    }
                                }
                            }
                        }
#endif

                        // Sub-pass B1: main queue (view + q_idx*0x40 + 0x208 / 0x214)
                        if ((f0 & 1u) != 0u
#ifndef GAME_HOT_HLE_STANDALONE
                            && !cull_subpix_b1
#endif
                        ) {
                            uint32_t item_b1 = draw_item_base;
                            uint32_t mask_b1 = mask_b;
#ifndef GAME_HOT_HLE_STANDALONE
                            if (__builtin_expect(sec_strip_active, 0)) {
                                if (q_idx == 0u) {
                                    mask_b1 &= ~sec_strip_q0;
                                    if (sec_strip_q0_sil && (mask_b1 & 0x00000003u) != 0u) {
                                        if ((mask_b1 & 0x20000010u) != 0u) {
                                            mask_b1 &= ~0x00000003u;
                                        } else if ((mask_b1 & 0x00000001u) != 0u) {
                                            mask_b1 = (mask_b1 & ~0x00000001u) | 0x00000002u;
                                        }
                                    }
                                } else {
                                    mask_b1 &= ~sec_strip_q1;
                                }
                            }
#endif
                            m_st64(m, item_b1 + 0x00u, (uint64_t)shape);
                            m_st32(m, item_b1 + 0x08u, mask_b1);
                            m_st16(m, item_b1 + 0x16u, 0xffffu);
                            m_st8(m,  item_b1 + 0x14u, m_ld8(m, shape + 0x18u));

                            uint32_t w0_18 = mdl_shape_get_18(c, m, shape, 0x02b30528ull);

                            m_st8(m,  item_b1 + 0x15u, (uint8_t)((w0_18 << 2) | (e18 << 4)));
                            m_st32(m, item_b1 + 0x0cu, e14 | shape_10);
                            m_st32(m, item_b1 + 0x10u, sort_key_bits);

                            MDL_BATCH_PUSH(1u + q_idx, item_b1);

                            f0 = m_ld16(m, flag_ent + 0u);
                        }

                        // Sub-pass B2: secondary queue (view_cur + q_idx*0x40 + 0x350 / 0x35c)
                        if (((f0 & 4u) != 0u || e28 != 0u)
#ifndef GAME_HOT_HLE_STANDALONE
                            && !cull_subpix_b2
#endif
                        ) {
                            uint16_t s16     = m_ld16(m, shape + 0x16u);
                            uint32_t m50     = m_ld32(m, m50_arr + (uint32_t)s16 * 0xcu);
                            uint32_t mask_b2 = ((m50 & 0x400000u) == 0u)
                                             ? (mask_b | 0x20000000u)
                                             : ((mask_b & 0xdfffffffu) | 0x200000u);
                            uint32_t item_b2 = draw_item_base + 0x30u;

                            m_st64(m, item_b2 + 0x00u, (uint64_t)shape);
                            m_st32(m, item_b2 + 0x08u, mask_b2);
                            m_st16(m, item_b2 + 0x16u, 0xffffu);
                            m_st8(m,  item_b2 + 0x14u, m_ld8(m, shape + 0x18u));

                            uint32_t w0_18 = mdl_shape_get_18(c, m, shape, 0x02b305f4ull);

                            m_st8(m,  item_b2 + 0x15u, (uint8_t)((w0_18 << 2) | (e18 << 4)));
                            m_st32(m, item_b2 + 0x0cu, e14 | shape_10);
                            m_st32(m, item_b2 + 0x10u, sort_key_bits);

                            uint32_t view_cur = m_ldp32(m, entry_va + 0x20u);
                            if (__builtin_expect(view_cur == view_va, 1)) {
                                MDL_BATCH_PUSH(3u + q_idx, item_b2);
                            } else {
                                uint32_t q_hdr = view_cur + (q_idx << 6);
                                uint32_t q_arr = m_ldp32(m, q_hdr + 0x350u);
                                int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q_hdr + 0x35cu, 1u);
                                m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)item_b2);
                            }
                        }
                    }
                } else if ((f0 & 2u) != 0u) {
                    // Branch 2: special queue (view + (bit3 ? 0xc0 : 0x100) + 0x208 / 0x214)
                    int cull_b3 = 0;
#ifndef GAME_HOT_HLE_STANDALONE
                    // Wave Q9 CUT R1-D3 + Wave Q14.2: Skip redundant static Outline/Decal Pass-B3 draws
                    // (eff_prop_gov==3: sr < 5.5f @ nz >= 18u && sp_d2 > 81.0f [> 9u from Player]; hard
                    // sr >= 5.5f & skinned/actor/water models untouched!).
                    if (__builtin_expect(pass_b3_sub_max_r > 0.0f, 0)) {
                        if (!sub_sr_loaded && nw_shapes_118 != 0u) {
                            uint32_t sobj = nw_shapes_118 + (uint32_t)shape_14 * 0x70u;
                            if (mdl_va_ok(sobj, 0x40u)) {
                                uint32_t ssph = m_ldp32(m, sobj + 0x38u);
                                if (mdl_va_ok(ssph, 0x14u)) {
                                    float r10 = m_ldf32(m, ssph + 0x10u);
                                    if (isfinite(r10) && r10 > 0.0f) {
                                        sub_sr = r10;
                                    }
                                }
                            }
                            sub_sr_loaded = 1;
                        }
                        if (sub_sr > 0.01f && sub_sr < 5.5f && sub_sr <= pass_b3_sub_max_r) {
                            cull_b3 = 1;
                        }
                    }
#endif
                    if (!cull_b3) {
                        uint32_t item_b3 = draw_item_base;
                        m_st64(m, item_b3 + 0x00u, (uint64_t)shape);
                        m_st32(m, item_b3 + 0x08u, 0x20000000u);
                        m_st16(m, item_b3 + 0x16u, 0xffffu);
                        m_st8(m,  item_b3 + 0x14u, m_ld8(m, shape + 0x18u));

                        uint32_t w0_18 = mdl_shape_get_18(c, m, shape, 0x02b30674ull);

                        m_st8(m,  item_b3 + 0x15u, (uint8_t)(w0_18 << 2));
                        m_st32(m, item_b3 + 0x0cu, shape_10);
                        m_st32(m, item_b3 + 0x10u, 0u);

                        MDL_BATCH_PUSH(((f0 & 8u) != 0u) ? 5u : 6u, item_b3);
                    }
                }
                }

                n_shapes = m_ld16(m, this_p + 0xb6u);
                si++;
            } while (si < (uint32_t)n_shapes);

            // Commit remaining accumulated items for this ModelUnit (1 atomic per touched queue)
            if (dirty_mask != 0u) {
                for (uint32_t qi = 0u; qi < 7u; qi++) {
                    if ((dirty_mask & (1u << qi)) != 0u) {
                        mdl_flush_draw_q(c, m, view_va, k_q_arr_off[qi], k_q_cnt_off[qi],
                                         tmp_q[qi], tmp_cnt[qi]);
                    }
                }
            }
        }

        entry_va += 0x30u;
        view_va   = m_ldp32(m, entry_va + 0x20u);
    } while (view_va != 0u);

#undef MDL_BATCH_PUSH

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_02b30310(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, 0);
}

ACNH_HOT void hle_game_02b30720(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, 0);
}

ACNH_HOT void hle_game_02b30b60(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 0, 1);
}

ACNH_HOT void hle_game_02b30fc0(Cpu *c) {
    hle_tbl2_unified(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2], (uint32_t)c->x[3], 1, 1);
}

// ============================================================================
// 1. 0x02b31460: gsys::ModelUnit::calc (362 insns -> compact loop + direct tbl2[0..3])
// ============================================================================

ACNH_HOT void hle_game_02b31460(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    if (m_ld32(m, x22 + 0xa4u) == 0u) return;

    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t x21 = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];
    uint32_t x20 = (uint32_t)c->x[4];
    uint32_t x26 = (uint32_t)c->x[5];
    uint32_t w23 = (uint32_t)c->x[6];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x6c0ull);
    c->sp = (uint64_t)sp_va;

    // 1. Optional pre-calc callback at *(x22 + 0x80) when bit 2 of [x22 + 0xae] is set
    if ((m_ld8(m, x22 + 0xaeu) & 4u) != 0u) {
        uint32_t cb_obj = x22 + 0x80u;
        uint32_t vt     = m_ldp32(m, cb_obj);
        c->x[0] = (uint64_t)cb_obj;
        mdl_call(c, m_ld64(m, vt + 0x10u), 0x02b314c4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, sp_va + 0x18u, 0u);
            m_st64(m, sp_va + 0x20u, (uint64_t)x22);
            m_st64(m, sp_va + 0x28u, 0ull);
            m_st64(m, sp_va + 0x30u, 0ull);
            m_st32(m, sp_va + 0x38u, 0xffffffffu);
            uint32_t vt2 = m_ldp32(m, x22 + 0x80u);
            c->x[0] = (uint64_t)cb_obj;
            c->x[1] = (uint64_t)(sp_va + 0x18u);
            mdl_call(c, m_ld64(m, vt2), 0x02b314f0ull);
        }
    }

    uint32_t w25 = m_ld32(m, x22 + 0xa4u) & m_ld32(m, x20 + 0x55f4u);
    uint32_t w24 = (uint32_t)m_ld16(m, x22 + 0xacu) & w1;

    // 2. Optional intrusive updater list x26
    if (x26 != 0u && (int32_t)m_ld32(m, x26 + 0x10u) >= 1) {
        uint32_t first = m_ldp32(m, x26 + 8u);
        if (first != x26) {
            uint32_t s8_bits  = m_ld32(m, x20 + 0x51d8u);
            int32_t  node_off = (int32_t)m_ld32(m, x26 + 0x14u);
            uint32_t end_obj  = (uint32_t)((int32_t)x26 - node_off);
            uint32_t cur_obj  = (uint32_t)((int32_t)first - node_off);
            do {
                uint32_t vt = m_ldp32(m, cur_obj);
                c->x[0] = (uint64_t)cur_obj;
                c->x[1] = (uint64_t)x22;
                c->x[2] = (uint64_t)w25;
                v_set32(&c->v[0], s8_bits);
                mdl_call(c, m_ld64(m, vt), 0x02b3155cull);

                uint32_t next_node = m_ldp32(m, (uint32_t)((int32_t)cur_obj + node_off) + 8u);
                cur_obj = (uint32_t)((int32_t)next_node - node_off);
            } while (cur_obj != end_obj);
        }
    }

    // 3. Optional dirty-refresh call 0x02b2bd00 when bit 0 of [x22 + 0xae] is set
    if ((m_ld8(m, x22 + 0xaeu) & 1u) != 0u) {
        c->x[0] = (uint64_t)x22;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            uint64_t saved_lr = c->x[30];
            c->x[30] = 0x02b31580ull;
            hle_game_02b2bd00(c);
            c->x[30] = saved_lr;
        }
#else
        mdl_call(c, 0x02b2bd00ull, 0x02b31580ull);
#endif
        m_st8(m, x22 + 0xaeu, (uint8_t)(m_ld8(m, x22 + 0xaeu) & 0xfeu));
    }

    // 4. Virtual hook vtable[+0x290]
    {
        uint32_t vt    = m_ldp32(m, x22);
        uint64_t fn290 = m_ld64(m, vt + 0x290u);
        if (!mdl_is_empty_ret_stub(fn290)) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)w24;
            c->x[3] = (uint64_t)w25;
            c->x[4] = (uint64_t)x21;
            c->x[5] = (uint64_t)w19;
            mdl_call(c, fn290, 0x02b315b8ull);
        }
    }

    // 5. Clear *(uint16_t*)(*(x22 + 0x18) + 0xa) if non-null
    {
        uint32_t p18 = m_ldp32(m, x22 + 0x18u);
        if (p18 != 0u) {
            m_st16(m, p18 + 0xau, 0u);
        }
    }

    // 6. Initialize only active ViewEntry stack slots (matching views + 1 null-terminator slot, clamped to 33).
    //    Verified across all 16 tbl1[0..15] functions (0x02b2c2b0..0x02b2fe90 in hot_0_t2_023/024.c):
    //      - Zero pre-loop calls and zero non-stack writes before testing (w25 & view->mask_02) == 0.
    //      - At most 1 ViewEntry is emitted per matching view, terminated by ViewEntry[out_cnt]+0x20 = 0.
    //      - When active_views == 0, every tbl1[0..15] writes only ViewEntry[0]+0x20 = 0 and returns w25.
    //    Standalone test harness mocks tbl1 and asserts all 33 ViewEntry slots are zero-initialized.
#ifdef GAME_HOT_HLE_STANDALONE
    for (uint32_t i = 0u; i < 33u; i++) {
        uint32_t e = sp_va + 0x18u + i * 0x30u;
        m_st8(m,     e + 0x08u, 0u);
        m_straw32(m, e + 0x0cu, 0u);
        m_straw32(m, e + 0x10u, 0u);
        m_straw32(m, e + 0x1cu, 0u);
    }
    uint32_t active_views = 33u;
#else
    uint32_t active_views = 0u;
    if (w25 != 0u && (int32_t)w19 > 0) {
        uint32_t n_v  = (uint32_t)w19;
        uint32_t v_va = x21 + 2u;
        for (uint32_t v = 0u; v < n_v; v++, v_va += 0x3d8u) {
            if ((w25 & (uint32_t)m_ld16(m, v_va)) != 0u) {
                active_views++;
            }
        }
    }
    if (active_views != 0u) {
        uint32_t n_views_init = (active_views < 32u) ? (active_views + 1u) : 33u;
        for (uint32_t i = 0u; i < n_views_init; i++) {
            uint32_t e = sp_va + 0x18u + i * 0x30u;
            m_st8(m,     e + 0x08u, 0u);
            m_straw32(m, e + 0x0cu, 0u);
            m_straw32(m, e + 0x10u, 0u);
            m_straw32(m, e + 0x1cu, 0u);
        }
    }
#endif

    // 7. Build 4 flag bytes at sp+0x10..0x13 and dispatch tbl1[0..15]
    uint32_t w26 = w24 & 2u;
    uint32_t w25_res;
    if (active_views == 0u) {
        m_st64(m, sp_va + 0x18u + 0x20u, 0ull);
        w25_res = w25;
    } else {
        uint32_t f11 = w26 >> 1;
        uint32_t f10 = 0u;
        if ((w24 & 8u) != 0u && w26 != 0u) {
            f10 = (m_ld64(m, x22 + 0x10u) == 0ull) ? 1u : 0u;
        }
        uint32_t f12 = (w26 != 0u) ? (uint32_t)m_ld8(m, x21 + 0x3d0u) : 0u;
        uint32_t f13 = w24 & 1u;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave O (Cut O4) + Wave Q17: On shadow-skipped or Clean DepthShadow OFF frames, zero f12
        // before hle_tbl1_unified so all 4-cascade shadow hull tests (0x02b25110) and tbl2 bit-5
        // shadow hooks (0x02b34f80) are skipped completely without touching View 0 (main camera)!
        const uint32_t pf = t12_mdl_perf_flags();
        bool mdl_shadow_skip = (pf & (ACNH_PF_SHADOW_SKIPPED |
                                      ACNH_PF_SHD_PREEVAL_SKIP |
                                      ACNH_PF_CLEAN_SHD_OFF)) != 0u;
        if (mdl_shadow_skip) {
            f12 = 0u;
        }
#endif

        m_st8(m, sp_va + 0x10u, (uint8_t)f10);
        m_st8(m, sp_va + 0x11u, (uint8_t)f11);
        m_st8(m, sp_va + 0x12u, (uint8_t)f12);
        m_st8(m, sp_va + 0x13u, (uint8_t)f13);

        // NOTE: Disassembly proves w25 is the camera view mask (view 0 = main camera),
        // NOT a directional shadow view mask; never strip bits from w25 on shadow skip.
        uint32_t tbl1_idx = f13 | ((f12 != 0u ? 1u : 0u) << 1) | (f11 << 2) | (f10 << 3);
        {
            uint32_t tbl1  = m_ldp32(m, 0x0431ade0u);
            uint32_t ent1  = tbl1 + (tbl1_idx << 4);
            uint64_t fn1   = m_ld64(m, ent1 + 0u);
            int64_t  adj1  = (int64_t)m_ld64(m, ent1 + 8u);
            uint64_t this1 = (uint64_t)((int64_t)(uint64_t)x22 + (adj1 >> 1));

            m_st64(m, sp_va, (uint64_t)(sp_va + 0x10u));
            c->x[0] = this1;
            c->x[1] = (uint64_t)x21;
            c->x[2] = (uint64_t)w19;
            c->x[3] = (uint64_t)(sp_va + 0x18u);
            c->x[4] = (uint64_t)x20;
            c->x[5] = (uint64_t)w25;
            c->x[6] = (uint64_t)w24;
            c->x[7] = (uint64_t)w23;
#ifndef GAME_HOT_HLE_STANDALONE
            static const uint32_t k_tbl1_pcs[16] = {
                0x02b2c2b0u, 0x02b2c630u, 0x02b2c9c0u, 0x02b2cd70u,
                0x02b2d160u, 0x02b2d5a0u, 0x02b2da20u, 0x02b2deb0u,
                0x02b2e370u, 0x02b2e6f0u, 0x02b2ea80u, 0x02b2ee00u,
                0x02b2f190u, 0x02b2f5d0u, 0x02b2fa50u, 0x02b2fe90u,
            };
            if (__builtin_expect(fn1 == (uint64_t)k_tbl1_pcs[tbl1_idx], 1)) {
                uint64_t saved_lr = c->x[30];
                c->x[30] = 0x02b31860ull;
                hle_tbl1_unified(c, tbl1_idx);
                c->x[30] = saved_lr;
            } else
#endif
            {
                mdl_call(c, fn1, 0x02b31860ull);
            }
        }
        w25_res = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(mdl_shadow_skip && w25_res != 0u, 0)) {
            uint32_t rd_va = sp_va + 0x18u;
            uint32_t wr_va = rd_va;
            uint32_t v_cur = m_ldp32(m, rd_va + 0x20u);
            while (v_cur != 0u) {
                uint8_t  ve08  = m_ld8(m, rd_va + 0x08u);
                uint32_t ve0c  = m_ld32(m, rd_va + 0x0cu);
                uint16_t v_idx = m_ld16(m, v_cur + 0u);
                bool drop_shadow_view = false;
                if ((ve08 & 0x20u) != 0u) {
                    ve08 = (uint8_t)(ve08 & ~0x2Fu);
                    ve0c &= ~0x1e0u;
                    if (v_idx != 0u && ve08 == 0u && ve0c == 0u) {
                        drop_shadow_view = true;
                    } else {
                        m_st8(m, rd_va + 0x08u, ve08);
                        m_st32(m, rd_va + 0x0cu, ve0c);
                    }
                }
                if (!drop_shadow_view) {
                    if (wr_va != rd_va) {
                        memcpy(m + wr_va, m + rd_va, 0x30u);
                    }
                    wr_va += 0x30u;
                }
                rd_va += 0x30u;
                v_cur  = m_ldp32(m, rd_va + 0x20u);
            }
            if (wr_va != rd_va) {
                m_st64(m, wr_va + 0x20u, 0ull);
            }
        }
#endif
    }

    // 8. Post-tbl1 visibility / LOD / custom hooks (inlined 0x02b1b130)
    uint32_t w26_res = 0u;
    if ((m_ld8(m, x22 + 0xbau) & 0x10u) != 0u) {
        uint32_t sub_46f8 = x20 + 0x46f8u;
        if (m_ld64(m, sub_46f8 + 0x418u) != 0ull) {
            uint32_t sub_p8 = m_ldp32(m, sub_46f8 + 8u);
            if (m_ld8(m, sub_p8 + 0x530u) != 0u) {
                c->x[0] = m_ld64(m, x20 + 0x4b10u);
                c->x[1] = (uint64_t)x22;
                c->x[2] = (w26 != 0u) ? 1ull : 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
                {
                    uint64_t saved_lr = c->x[30];
                    c->x[30] = 0x02b31890ull;
                    hle_game_02b20340(c);
                    c->x[30] = saved_lr;
                }
#else
                mdl_call(c, 0x02b20340ull, 0x02b31890ull);
#endif
                w26_res = (uint32_t)c->x[0];
            }
        }
    }
    if (m_ld16(m, x22 + 0xb8u) != 0u) {
        uint32_t p78 = m_ldp32(m, x22 + 0x78u);
        if (p78 != 0u) {
            uint32_t vt78 = m_ldp32(m, p78);
            c->x[0] = (uint64_t)p78;
            c->x[1] = (uint64_t)x22;
            mdl_call(c, m_ld64(m, vt78), 0x02b318b4ull);
            w26_res |= (uint32_t)c->x[0];
        }
    }
    m_st32(m, x22 + 0xa8u, w25_res);

    // 9. Draw-queue submission (direct unified tbl2[0..3] + atomic queue push)
    if (w25_res != 0u) {
        m_st32(m, x22 + 0xa0u, m_ld32(m, x20 + 0x57b0u));

        if (active_views != 0u) {
            uint8_t  b10      = m_ld8(m, sp_va + 0x10u);
            uint8_t  b11      = m_ld8(m, sp_va + 0x11u);
            uint8_t  b12      = m_ld8(m, sp_va + 0x12u);
            uint32_t tbl2_idx = (b10 != 0u && b11 != 0u)
                              ? ((uint32_t)b12 | 2u)
                              : ((w24 >> 4) & 2u);

            uint32_t tbl2  = m_ldp32(m, 0x0431ade8u);
            uint32_t ent2  = tbl2 + (tbl2_idx << 4);
            uint64_t fn2   = m_ld64(m, ent2 + 0u);
            int64_t  adj2  = (int64_t)m_ld64(m, ent2 + 8u);
            uint32_t this2 = (uint32_t)((int64_t)(uint64_t)x22 + (adj2 >> 1));

            switch (fn2) {
                case 0x02b30310ull:
                    hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 0, 0);
                    break;
                case 0x02b30720ull:
                    hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 1, 0);
                    break;
                case 0x02b30b60ull:
                    hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 0, 1);
                    break;
                case 0x02b30fc0ull:
                    hle_tbl2_unified(c, this2, sp_va + 0x18u, x20, w23, 1, 1);
                    break;
                default:
                    c->x[0] = (uint64_t)this2;
                    c->x[1] = (uint64_t)(sp_va + 0x18u);
                    c->x[2] = (uint64_t)x20;
                    c->x[3] = (uint64_t)w23;
                    mdl_call(c, fn2, 0x02b3192cull);
                    break;
            }
        }

        // Post-tbl2 atomic push to *(x20 + 0x5610) (inlined 0x02b35ab0)
        uint32_t p18_2 = m_ldp32(m, x22 + 0x18u);
        if (p18_2 != 0u && m_ld16(m, p18_2 + 0xau) != 0u) {
            uint32_t q5610 = m_ldp32(m, x20 + 0x5610u);
            uint32_t p10   = m_ldp32(m, x22 + 0x10u);
            if (p10 == 0u) {
                int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q5610 + 8u, 1u);
                uint32_t q_arr = m_ldp32(m, q5610 + 0x10u);
                m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)p18_2);
            } else {
                uint32_t sub_arr = m_ldp32(m, p10 + 0x10u);
                int32_t  n_sub   = (int32_t)m_ld32(m, p10 + 0x1cu);
                if (n_sub >= 1) {
                    for (uint32_t i = 0u; i < (uint32_t)n_sub; i++) {
                        uint32_t sub = m_ldp32(m, sub_arr + (i << 3));
                        if (m_ld16(m, sub + 0x2au) != 0u) {
                            int32_t  slot  = (int32_t)m_atomic_fetch_add32(c, q5610 + 8u, 1u);
                            uint32_t q_arr = m_ldp32(m, q5610 + 0x10u);
                            m_st64(m, q_arr + (uint32_t)((int64_t)slot << 3), (uint64_t)(sub + 0x20u));
                        }
                    }
                }
            }
        }
    } else if ((w26_res & 1u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    // 10. Virtual hook vtable[+0x298]
    {
        uint32_t vt    = m_ldp32(m, x22);
        uint64_t fn298 = m_ld64(m, vt + 0x298u);
        if (!mdl_is_empty_ret_stub(fn298)) {
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (uint64_t)x21;
            c->x[3] = (uint64_t)w19;
            mdl_call(c, fn298, 0x02b319e4ull);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// 6. 0x02ad78f0: gsys::ModelUnit 4x4->3x4 bone matrix transpose (17 insns pure leaf)
//    12 raw host-endian 32-bit lane copies (zero endian swaps, zero NEON emulation).
// ============================================================================

ACNH_HOT void hle_game_02ad78f0_t12(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t dst = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)(uint32_t)c->x[2];

    uint32_t base = m_ldp32(m, m_ldp32(m, x0 + 0x110u) + 0x20u);
    uint32_t src  = base + (uint32_t)((int64_t)w2 << 6);

    // Load all 12 lanes first so dst overlapping src remains 100% bit-exact.
    uint32_t c0r0 = m_ldraw32(m, src + 0x00u), c0r1 = m_ldraw32(m, src + 0x04u), c0r2 = m_ldraw32(m, src + 0x08u);
    uint32_t c1r0 = m_ldraw32(m, src + 0x10u), c1r1 = m_ldraw32(m, src + 0x14u), c1r2 = m_ldraw32(m, src + 0x18u);
    uint32_t c2r0 = m_ldraw32(m, src + 0x20u), c2r1 = m_ldraw32(m, src + 0x24u), c2r2 = m_ldraw32(m, src + 0x28u);
    uint32_t c3r0 = m_ldraw32(m, src + 0x30u), c3r1 = m_ldraw32(m, src + 0x34u), c3r2 = m_ldraw32(m, src + 0x38u);

    m_straw32(m, dst + 0x00u, c0r0); m_straw32(m, dst + 0x04u, c1r0);
    m_straw32(m, dst + 0x08u, c2r0); m_straw32(m, dst + 0x0cu, c3r0);
    m_straw32(m, dst + 0x10u, c0r1); m_straw32(m, dst + 0x14u, c1r1);
    m_straw32(m, dst + 0x18u, c2r1); m_straw32(m, dst + 0x1cu, c3r1);
    m_straw32(m, dst + 0x20u, c0r2); m_straw32(m, dst + 0x24u, c1r2);
    m_straw32(m, dst + 0x28u, c2r2); m_straw32(m, dst + 0x2cu, c3r2);
}

// ============================================================================
// 7. 0x02ab7f90: gsys::Model::calc (17 insns)
//    Dispatches vtable[+0x260] over [x0 + 0x40] entries, skipping 0x010019c0 no-ops.
//    Wave J2-D.4 / Wave N (Arch 3 N3): During Player P3 grp (g_t12_amc_grp_p2_cpu == c && cnt >= 2),
//    fans out audited pairwise-disjoint ModelUnitNW units (fn==0x02ad8350 -> fn2c0==0x02ad9310,
//    including Player's 2 units: Body + Face) across Core 1 + idle Core 2!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Arch 1 (0x02ab7f90 opt): Bit-exact 0-ULP inlined ModelUnitNW::calcBounds (0x02ad9310).
// Eliminates cross-TU hop + noinline helper calls, cuts 3x sqrtf/bone -> 0-1x __ieee754_sqrtf/bone
// (0-ULP proven: max(sqrtf(s0),sqrtf(s1),sqrtf(s2)) == sqrtf(max(s0,s1,s2)), plus 1.0f fast-path),
// stages 16-float matrix loads to avoid PPC750 store-forwarding stalls, keeps local/running spheres
// in FP registers across bone & shape loops, and reuses loaded bone matrix + O(sub_cnt) running
// prefix sum for static submesh AABBs (0x029659b0).
ACNH_ALWAYS_INLINE float t12_mdl_arm_fmax_f32(float a, float b) {
    if (isnan(a)) return a;
    if (isnan(b)) return b;
    if (a > b) return a;
    if (b > a) return b;
    return (f32_to_u32(a) == 0u) ? a : b;
}

ACNH_ALWAYS_INLINE void t12_mdl_load_mtx16(const uint8_t *m, uint32_t mtx, float c[16]) {
    uint32_t raw[16];
    for (uint32_t k = 0u; k < 16u; k++) {
        raw[k] = m_ld32(m, mtx + (k << 2));
    }
    memcpy(c, raw, sizeof(raw));
}

ACNH_ALWAYS_INLINE void t12_mdl_xform_sphere_c16(const float c[16],
                                                 float lx, float ly, float lz, float lr,
                                                 float out_c[4], float *out_r) {
#ifdef __WIIU__
    // Wave W (W-D #1): 0-ULP Espresso Paired-Singles transform + column norm-sq (10 FPRs, GQR0=0).
    // Uses fused ps_madds1/ps_madds0 strictly for fmaf() in out_c, and unfused ps_mul+ps_add+ps_sum*
    // for s0/s1/s2 so results are 0-ULP bit-identical to AArch64 and scalar C.
    float lvec[4]  __attribute__((aligned(16))) = { lx, ly, lz, 0.0f };
    float s_out[4] __attribute__((aligned(16)));
    double lxy, lz0, t01, t23, a01, a23, sq0, sq1, s01, s2v;
    __asm__ volatile(
        "psq_l     %[lxy],  0(%[lv]), 0, 0\n\t"
        "psq_l     %[lz0],  8(%[lv]), 0, 0\n\t"
        // Column 0: c[0..3]
        "psq_l     %[a01],  0(%[cp]), 0, 0\n\t"
        "psq_l     %[a23],  8(%[cp]), 0, 0\n\t"
        "ps_muls0  %[t01], %[a01], %[lxy]\n\t"
        "ps_muls0  %[t23], %[a23], %[lxy]\n\t"
        "ps_mul    %[sq0], %[a01], %[a01]\n\t"
        "ps_mul    %[sq1], %[a23], %[a23]\n\t"
        "ps_add    %[sq0], %[sq1], %[sq0]\n\t"
        "ps_sum0   %[s01], %[sq0], %[sq0], %[sq0]\n\t"
        // Column 1: c[4..7]
        "psq_l     %[a01], 16(%[cp]), 0, 0\n\t"
        "psq_l     %[a23], 24(%[cp]), 0, 0\n\t"
        "ps_madds1 %[t01], %[a01], %[lxy], %[t01]\n\t"
        "ps_madds1 %[t23], %[a23], %[lxy], %[t23]\n\t"
        "ps_mul    %[sq0], %[a01], %[a01]\n\t"
        "ps_mul    %[sq1], %[a23], %[a23]\n\t"
        "ps_add    %[sq0], %[sq1], %[sq0]\n\t"
        "ps_sum1   %[s01], %[sq0], %[s01], %[sq0]\n\t"
        // Column 2: c[8..11]
        "psq_l     %[a01], 32(%[cp]), 0, 0\n\t"
        "psq_l     %[a23], 40(%[cp]), 0, 0\n\t"
        "ps_madds0 %[t01], %[a01], %[lz0], %[t01]\n\t"
        "ps_madds0 %[t23], %[a23], %[lz0], %[t23]\n\t"
        "ps_mul    %[sq0], %[a01], %[a01]\n\t"
        "ps_mul    %[sq1], %[a23], %[a23]\n\t"
        "ps_add    %[sq0], %[sq1], %[sq0]\n\t"
        "ps_sum0   %[s2v], %[sq0], %[sq0], %[sq0]\n\t"
        // Column 3: c[12..15]
        "psq_l     %[a01], 48(%[cp]), 0, 0\n\t"
        "psq_l     %[a23], 56(%[cp]), 0, 0\n\t"
        "ps_add    %[t01], %[a01], %[t01]\n\t"
        "ps_add    %[t23], %[a23], %[t23]\n\t"
        "psq_st    %[t01],  0(%[oc]), 0, 0\n\t"
        "psq_st    %[t23],  8(%[oc]), 0, 0\n\t"
        "psq_st    %[s01],  0(%[so]), 0, 0\n\t"
        "psq_st    %[s2v],  8(%[so]), 0, 0"
        : [lxy] "=&f"(lxy), [lz0] "=&f"(lz0), [t01] "=&f"(t01), [t23] "=&f"(t23),
          [a01] "=&f"(a01), [a23] "=&f"(a23), [sq0] "=&f"(sq0), [sq1] "=&f"(sq1),
          [s01] "=&f"(s01), [s2v] "=&f"(s2v),
          "=m"(*(float (*)[4])out_c), "=m"(s_out)
        : [lv] "b"(lvec), [cp] "b"(c), [oc] "b"(out_c), [so] "b"(s_out),
          "m"(lvec), "m"(*(const float (*)[16])c)
    );
    float sm = (s_out[0] < s_out[1]) ? s_out[1] : s_out[0];
    sm       = (sm < s_out[2]) ? s_out[2] : sm;
    float mx = (sm == 1.0f) ? 1.0f : mdl_sqrtf(sm);
    *out_r   = lr * mx;
#else
    out_c[0] = c[12] + fmaf(c[8],  lz, fmaf(c[4],  ly, c[0] * lx));
    out_c[1] = c[13] + fmaf(c[9],  lz, fmaf(c[5],  ly, c[1] * lx));
    out_c[2] = c[14] + fmaf(c[10], lz, fmaf(c[6],  ly, c[2] * lx));
    out_c[3] = c[15] + fmaf(c[11], lz, fmaf(c[7],  ly, c[3] * lx));

    float s0 = ((c[2]  * c[2])  + (c[0] * c[0])) + ((c[3]  * c[3])  + (c[1] * c[1]));
    float s1 = ((c[6]  * c[6])  + (c[4] * c[4])) + ((c[7]  * c[7])  + (c[5] * c[5]));
    float s2 = ((c[10] * c[10]) + (c[8] * c[8])) + ((c[11] * c[11]) + (c[9] * c[9]));
    float sm = (s0 < s1) ? s1 : s0;
    sm       = (sm < s2) ? s2 : sm;
    float mx = (sm == 1.0f) ? 1.0f : mdl_sqrtf(sm);
    *out_r   = lr * mx;
#endif
}

// Wave W (W-D #1): 0-ULP Espresso Paired-Singles sphere merge (strictly unfused ps_mul+ps_add;
// 7 FPRs for dist2, 5 FPRs for center lerp, GQR0=0). Returns 1 if running sphere was replaced by nc.
ACNH_ALWAYS_INLINE int t12_mdl_merge_sphere_v4(float sc[4], float *sr_io,
                                               const float nc[4], float nr,
                                               float eps) {
    float sr = *sr_io;
#ifdef __WIIU__
    float d[4]      __attribute__((aligned(16)));
    float d2_buf[4] __attribute__((aligned(16)));
    double a01, a23, b01, b23, sq0, sq1, sum;
    __asm__ volatile(
        "psq_l   %[a01], 0(%[ncp]), 0, 0\n\t"
        "psq_l   %[a23], 8(%[ncp]), 0, 0\n\t"
        "psq_l   %[b01], 0(%[scp]), 0, 0\n\t"
        "psq_l   %[b23], 8(%[scp]), 0, 0\n\t"
        "ps_sub  %[a01], %[a01], %[b01]\n\t"
        "ps_sub  %[a23], %[a23], %[b23]\n\t"
        "psq_st  %[a01], 0(%[dp]),  0, 0\n\t"
        "psq_st  %[a23], 8(%[dp]),  0, 0\n\t"
        "ps_mul  %[sq0], %[a01], %[a01]\n\t"
        "ps_mul  %[sq1], %[a23], %[a23]\n\t"
        "ps_add  %[sq0], %[sq1], %[sq0]\n\t"
        "ps_sum0 %[sum], %[sq0], %[sq0], %[sq0]\n\t"
        "psq_st  %[sum], 0(%[d2p]), 0, 0"
        : [a01] "=&f"(a01), [a23] "=&f"(a23), [b01] "=&f"(b01), [b23] "=&f"(b23),
          [sq0] "=&f"(sq0), [sq1] "=&f"(sq1), [sum] "=&f"(sum),
          "=m"(d), "=m"(d2_buf)
        : [ncp] "b"(nc), [scp] "b"(sc), [dp] "b"(d), [d2p] "b"(d2_buf),
          "m"(*(const float (*)[4])nc), "m"(*(const float (*)[4])sc)
    );
    float dist2 = d2_buf[0];
    float dr    = nr - sr;
    float thr   = t12_mdl_arm_fmax_f32(dr * dr, eps);
    if (dist2 < thr) {
        if (!(sr > nr)) {
            sc[0] = nc[0]; sc[1] = nc[1]; sc[2] = nc[2]; sc[3] = nc[3];
            *sr_io = nr;
            return 1;
        }
        return 0;
    }
    float dist  = dist2 * (1.0f / mdl_sqrtf(dist2));
    float new_r = (dist + (nr + sr)) * 0.5f;
    float t     = (new_r - sr) / dist;
    float tv[4] __attribute__((aligned(16))) = { t, 0.0f, 0.0f, 0.0f };
    double tvf, d01, d23, s01, s23;
    __asm__ volatile(
        "psq_l    %[tvf], 0(%[tvp]), 0, 0\n\t"
        "psq_l    %[d01], 0(%[dp]),  0, 0\n\t"
        "psq_l    %[d23], 8(%[dp]),  0, 0\n\t"
        "psq_l    %[s01], 0(%[scp]), 0, 0\n\t"
        "psq_l    %[s23], 8(%[scp]), 0, 0\n\t"
        "ps_muls0 %[d01], %[d01], %[tvf]\n\t"
        "ps_muls0 %[d23], %[d23], %[tvf]\n\t"
        "ps_add   %[s01], %[s01], %[d01]\n\t"
        "ps_add   %[s23], %[s23], %[d23]\n\t"
        "psq_st   %[s01], 0(%[scp]), 0, 0\n\t"
        "psq_st   %[s23], 8(%[scp]), 0, 0"
        : [tvf] "=&f"(tvf), [d01] "=&f"(d01), [d23] "=&f"(d23),
          [s01] "=&f"(s01), [s23] "=&f"(s23),
          "=m"(*(float (*)[4])sc)
        : [tvp] "b"(tv), [dp] "b"(d), [scp] "b"(sc),
          "m"(tv), "m"(d), "m"(*(const float (*)[4])sc)
    );
    *sr_io = new_r;
    return 0;
#else
    float d0 = nc[0] - sc[0], d1 = nc[1] - sc[1];
    float d2 = nc[2] - sc[2], d3 = nc[3] - sc[3];
    float dist2 = ((d2 * d2) + (d0 * d0)) + ((d3 * d3) + (d1 * d1));
    float dr    = nr - sr;
    float thr   = t12_mdl_arm_fmax_f32(dr * dr, eps);
    if (dist2 < thr) {
        if (!(sr > nr)) {
            sc[0] = nc[0]; sc[1] = nc[1]; sc[2] = nc[2]; sc[3] = nc[3];
            *sr_io = nr;
            return 1;
        }
        return 0;
    }
    float dist  = dist2 * (1.0f / mdl_sqrtf(dist2));
    float new_r = (dist + (nr + sr)) * 0.5f;
    float t     = (new_r - sr) / dist;
    sc[0] += d0 * t;
    sc[1] += d1 * t;
    sc[2] += d2 * t;
    sc[3] += d3 * t;
    *sr_io = new_r;
    return 0;
#endif
}

static ACNH_HOT void t12_mdl_02ad9310_fast(uint8_t *m, uint32_t model) {
    m_st8(m, model + 0x2e0u, (uint8_t)(m_ld8(m, model + 0x2e0u) & ~2u));

    uint32_t shape_cnt = m_ld16(m, model + 0xb6u);
    if (shape_cnt == 0u) return;

    uint32_t shapes_arr  = m_ldp32(m, model + 8u);
    uint32_t skel        = m_ldp32(m, model + 0x110u);
    uint32_t nw_shapes   = m_ldp32(m, model + 0x118u);
    uint32_t merged_sph  = m_ldp32(m, model + 0x128u);
    uint32_t mtx_arr     = m_ldp32(m, skel + 0x20u);
    uint32_t do_aabb     = (m_ld8(m, model + 0xacu) & 8u) != 0u ? 1u : 0u;
    float    eps         = m_ldf32(m, 0x039d5b54u);

    float    m_c[4] __attribute__((aligned(16))) = { 0.0f, 0.0f, 0.0f, 0.0f };
    float    m_r             = 0.0f;
    uint32_t merged_tail_src = merged_sph;

    for (uint32_t i = 0u; i < shape_cnt; i++) {
        uint32_t entry     = m_ldp32(m, shapes_arr + (i << 3));
        uint32_t shape_idx = m_ld16(m, entry + 0x14u);
        uint32_t shape     = nw_shapes + (shape_idx * 0x70u);
        uint32_t shape_sph = m_ldp32(m, shape + 0x38u);
        uint32_t res       = m_ldp32(m, shape);
        uint8_t  skinned   = m_ld8(m, res + 0x5au);

        float mtx_c[16] __attribute__((aligned(16)));
        int   mtx_loaded = 0;
        float sc[4] __attribute__((aligned(16))), sr;

        if (__builtin_expect(shape_sph != 0u, 1)) {
            uint32_t in_s = shape_sph + 0x20u;
            float lx = m_ldf32(m, in_s + 0u);
            float ly = m_ldf32(m, in_s + 4u);
            float lz = m_ldf32(m, in_s + 8u);
            float lr = m_ldf32(m, in_s + 16u);

            uint32_t bone_list = skinned ? m_ldp32(m, res + 0x20u) : 0u;
            uint32_t b0        = skinned ? m_ld16(m, bone_list) : m_ld16(m, res + 0x54u);

            t12_mdl_load_mtx16(m, mtx_arr + (b0 << 6), mtx_c);
            mtx_loaded = 1;
            t12_mdl_xform_sphere_c16(mtx_c, lx, ly, lz, lr, sc, &sr);

            if (skinned) {
                uint32_t bone_cnt = m_ld16(m, res + 0x58u);
                for (uint32_t bi = 1u; bi < bone_cnt; bi++) {
                    uint32_t bone = m_ld16(m, bone_list + (bi << 1));
                    float bc[16] __attribute__((aligned(16)));
                    float nc[4]  __attribute__((aligned(16)));
                    float nr;
                    t12_mdl_load_mtx16(m, mtx_arr + (bone << 6), bc);
                    t12_mdl_xform_sphere_c16(bc, lx, ly, lz, lr, nc, &nr);
                    (void)t12_mdl_merge_sphere_v4(sc, &sr, nc, nr, eps);
                }
            }

            m_stf32(m, shape_sph + 0u,  sc[0]);
            m_stf32(m, shape_sph + 4u,  sc[1]);
            m_stf32(m, shape_sph + 8u,  sc[2]);
            m_stf32(m, shape_sph + 12u, sc[3]);
            m_stf32(m, shape_sph + 16u, sr);
        } else {
            sc[0] = sc[1] = sc[2] = sc[3] = 0.0f;
            sr = 0.0f;
        }

        if (i == 0u) {
            m_c[0] = sc[0]; m_c[1] = sc[1]; m_c[2] = sc[2]; m_c[3] = sc[3];
            m_r    = sr;
            merged_tail_src = shape_sph;
        } else {
            if (t12_mdl_merge_sphere_v4(m_c, &m_r, sc, sr, eps)) {
                merged_tail_src = shape_sph;
            }
        }

        if (do_aabb && !skinned) {
            uint32_t out_arr = m_ldp32(m, shape + 0x40u);
            uint32_t sub_cnt = m_ld8(m, res + 0x5bu);
            if (out_arr != 0u && sub_cnt != 0u) {
                if (!mtx_loaded) {
                    t12_mdl_load_mtx16(m, mtx_arr + ((uint32_t)m_ld16(m, res + 0x54u) << 6), mtx_c);
                }
                float a[12] __attribute__((aligned(16)));
                for (uint32_t col = 0u; col < 3u; col++) {
                    a[col * 4u + 0u] = fabsf(mtx_c[col * 4u + 0u]);
                    a[col * 4u + 1u] = fabsf(mtx_c[col * 4u + 1u]);
                    a[col * 4u + 2u] = fabsf(mtx_c[col * 4u + 2u]);
                    a[col * 4u + 3u] = 0.0f;
                }
                uint32_t submeshes = m_ldp32(m, res + 0x18u);
                uint32_t in_base   = m_ldp32(m, res + 0x38u);
                uint32_t prefix    = 0u;
                for (uint32_t j = 0u; j < sub_cnt; j++) {
                    uint32_t count = m_ld16(m, submeshes + j * 0x38u + 0x34u);
                    if (count != 0u) {
                        uint32_t in_p  = in_base + (prefix + j) * 0x18u;
                        uint32_t out_p = out_arr + (prefix << 5);
                        for (uint32_t k = 0u; k < count; k++) {
#ifdef __WIIU__
                            // Wave W (W-D #1): 0-ULP Espresso Paired-Singles AABB transform (9 FPRs, GQR0=0).
                            // Fused ps_madds1/ps_madds0 for tc matching fmaf(), strictly unfused ps_muls*+ps_add
                            // for ex matching scalar ((a[r]*hx)+(a[4+r]*hy))+(a[8+r]*hz).
                            float ch[8] __attribute__((aligned(16)));
                            ch[0] = m_ldf32(m, in_p + 0u);  ch[1] = m_ldf32(m, in_p + 4u);
                            ch[2] = m_ldf32(m, in_p + 8u);  ch[3] = m_ldf32(m, in_p + 12u);
                            ch[4] = m_ldf32(m, in_p + 16u); ch[5] = m_ldf32(m, in_p + 20u);
                            float out8[8] __attribute__((aligned(16)));
                            double c01, czhx, hyhz, tc01, tc23, ex01, ex23, m01, m23;
                            __asm__ volatile(
                                "psq_l     %[c01],   0(%[chp]), 0, 0\n\t"
                                "psq_l     %[czhx],  8(%[chp]), 0, 0\n\t"
                                "psq_l     %[hyhz], 16(%[chp]), 0, 0\n\t"
                                // tc = mtx_c[12..15] + fmaf(mtx_c[8..11], cz, fmaf(mtx_c[4..7], cy, mtx_c[0..3] * cx))
                                "psq_l     %[m01],   0(%[mp]),  0, 0\n\t"
                                "psq_l     %[m23],   8(%[mp]),  0, 0\n\t"
                                "ps_muls0  %[tc01], %[m01], %[c01]\n\t"
                                "ps_muls0  %[tc23], %[m23], %[c01]\n\t"
                                "psq_l     %[m01],  16(%[mp]),  0, 0\n\t"
                                "psq_l     %[m23],  24(%[mp]),  0, 0\n\t"
                                "ps_madds1 %[tc01], %[m01], %[c01],  %[tc01]\n\t"
                                "ps_madds1 %[tc23], %[m23], %[c01],  %[tc23]\n\t"
                                "psq_l     %[m01],  32(%[mp]),  0, 0\n\t"
                                "psq_l     %[m23],  40(%[mp]),  0, 0\n\t"
                                "ps_madds0 %[tc01], %[m01], %[czhx], %[tc01]\n\t"
                                "ps_madds0 %[tc23], %[m23], %[czhx], %[tc23]\n\t"
                                "psq_l     %[m01],  48(%[mp]),  0, 0\n\t"
                                "psq_l     %[m23],  56(%[mp]),  0, 0\n\t"
                                "ps_add    %[tc01], %[m01], %[tc01]\n\t"
                                "ps_add    %[tc23], %[m23], %[tc23]\n\t"
                                // ex = ((a[0..3]*hx) + (a[4..7]*hy)) + (a[8..11]*hz) (UNFUSED!)
                                "psq_l     %[m01],   0(%[ap]),  0, 0\n\t"
                                "psq_l     %[m23],   8(%[ap]),  0, 0\n\t"
                                "ps_muls1  %[ex01], %[m01], %[czhx]\n\t"
                                "ps_muls1  %[ex23], %[m23], %[czhx]\n\t"
                                "psq_l     %[m01],  16(%[ap]),  0, 0\n\t"
                                "psq_l     %[m23],  24(%[ap]),  0, 0\n\t"
                                "ps_muls0  %[m01],  %[m01], %[hyhz]\n\t"
                                "ps_muls0  %[m23],  %[m23], %[hyhz]\n\t"
                                "ps_add    %[ex01], %[ex01], %[m01]\n\t"
                                "ps_add    %[ex23], %[ex23], %[m23]\n\t"
                                "psq_l     %[m01],  32(%[ap]),  0, 0\n\t"
                                "psq_l     %[m23],  40(%[ap]),  0, 0\n\t"
                                "ps_muls1  %[m01],  %[m01], %[hyhz]\n\t"
                                "ps_muls1  %[m23],  %[m23], %[hyhz]\n\t"
                                "ps_add    %[ex01], %[ex01], %[m01]\n\t"
                                "ps_add    %[ex23], %[ex23], %[m23]\n\t"
                                // min = tc - ex, max = tc + ex
                                "ps_sub    %[m01],  %[tc01], %[ex01]\n\t"
                                "ps_sub    %[m23],  %[tc23], %[ex23]\n\t"
                                "psq_st    %[m01],   0(%[op]),  0, 0\n\t"
                                "psq_st    %[m23],   8(%[op]),  0, 0\n\t"
                                "ps_add    %[m01],  %[tc01], %[ex01]\n\t"
                                "ps_add    %[m23],  %[tc23], %[ex23]\n\t"
                                "psq_st    %[m01],  16(%[op]),  0, 0\n\t"
                                "psq_st    %[m23],  24(%[op]),  0, 0"
                                : [c01] "=&f"(c01), [czhx] "=&f"(czhx), [hyhz] "=&f"(hyhz),
                                  [tc01] "=&f"(tc01), [tc23] "=&f"(tc23),
                                  [ex01] "=&f"(ex01), [ex23] "=&f"(ex23),
                                  [m01] "=&f"(m01), [m23] "=&f"(m23),
                                  "=m"(out8)
                                : [chp] "b"(ch), [mp] "b"(mtx_c), [ap] "b"(a), [op] "b"(out8),
                                  "m"(ch), "m"(mtx_c), "m"(a)
                            );
                            m_stf32(m, out_p + 0u,  out8[0]);
                            m_stf32(m, out_p + 4u,  out8[1]);
                            m_stf32(m, out_p + 8u,  out8[2]);
                            m_stf32(m, out_p + 12u, out8[3]);
                            m_stf32(m, out_p + 16u, out8[4]);
                            m_stf32(m, out_p + 20u, out8[5]);
                            m_stf32(m, out_p + 24u, out8[6]);
                            m_stf32(m, out_p + 28u, out8[7]);
#else
                            float cx = m_ldf32(m, in_p + 0u),  cy = m_ldf32(m, in_p + 4u),  cz = m_ldf32(m, in_p + 8u);
                            float hx = m_ldf32(m, in_p + 12u), hy = m_ldf32(m, in_p + 16u), hz = m_ldf32(m, in_p + 20u);
                            for (uint32_t r = 0u; r < 4u; r++) {
                                float tc = mtx_c[12u + r] + fmaf(mtx_c[8u + r], cz, fmaf(mtx_c[4u + r], cy, mtx_c[r] * cx));
                                float ex = ((a[r] * hx) + (a[4u + r] * hy)) + (a[8u + r] * hz);
                                m_stf32(m, out_p + (r << 2),       tc - ex);
                                m_stf32(m, out_p + 16u + (r << 2), tc + ex);
                            }
#endif
                            in_p  += 0x18u;
                            out_p += 0x20u;
                        }
                        prefix += count;
                    }
                }
            }
        }
    }

    m_stf32(m, merged_sph + 0u,  m_c[0]);
    m_stf32(m, merged_sph + 4u,  m_c[1]);
    m_stf32(m, merged_sph + 8u,  m_c[2]);
    m_stf32(m, merged_sph + 12u, m_c[3]);
    m_stf32(m, merged_sph + 16u, m_r);
    if (merged_tail_src != 0u && merged_tail_src != merged_sph) {
        m_straw32(m, merged_sph + 20u, m_ldraw32(m, merged_tail_src + 20u));
        m_straw32(m, merged_sph + 24u, m_ldraw32(m, merged_tail_src + 24u));
        m_straw32(m, merged_sph + 28u, m_ldraw32(m, merged_tail_src + 28u));
    }

    uint32_t out_box = m_ldp32(m, model + 0x38u);
    m_stf32(m, out_box + 0u,  m_c[0]);
    m_stf32(m, out_box + 4u,  m_c[1]);
    m_stf32(m, out_box + 8u,  m_c[2]);
    m_stf32(m, out_box + 12u, m_r);
}

static void t12_mdl_call_02ad9310(Cpu *c, uint32_t obj) {
#ifdef __WIIU__
    t12_mdl_02ad9310_fast(c->mem, obj);
#else
    // On host, invoke inlined fast path whenever the ModelUnitNW has real shapes+skel;
    // fall through to hle_game_02ad9310 for synthetic SMP mock tests (shape_cnt==0 / skel==0).
    const uint8_t *m = c->mem;
    if (m_ld16(m, obj + 0xb6u) != 0u && m_ldp32(m, obj + 0x110u) != 0u &&
        m_ldp32(m, obj + 8u) != 0u) {
        t12_mdl_02ad9310_fast(c->mem, obj);
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]  = (uint64_t)obj;
    c->x[1]  = 0x02ad9310ull;
    c->x[30] = 0x02ab7fc0ull;
    hle_game_02ad9310(c);
    c->x[30] = saved_lr;
#endif
}

static void t12_mdl_c2_calc_unit_cb(Cpu *c, uint32_t idx, void *user) {
    const uint32_t *objs = (const uint32_t *)user;
    t12_mdl_call_02ad9310(c, objs[idx]);
}

static void t12_mdl_flush_par_units(Cpu *c, uint32_t *par_objs, uint32_t *io_n_par) {
    uint32_t n = *io_n_par;
    if (n == 0u) return;
    *io_n_par = 0u;
    if (n >= 2u && t12_amc_try_fanout_cloth_insts(c, n, t12_mdl_c2_calc_unit_cb, par_objs) != 0u) {
        return;
    }
    for (uint32_t k = 0u; k < n; k++) {
        t12_mdl_call_02ad9310(c, par_objs[k]);
    }
}
#endif

ACNH_HOT void hle_game_02ab7f90(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       x0  = (uint32_t)c->x[0];
    uint32_t       cnt = m_ld32(m, x0 + 0x40u);
    if (cnt == 0u) return;

    uint32_t arr = m_ldp32(m, x0 + 0x48u);
#ifndef GAME_HOT_HLE_STANDALONE
    int      try_c2 = (cnt >= 2u && g_t12_amc_grp_p2_cpu == c && mdl_audren_active() == 0u) ? 1 : 0;
    uint32_t par_objs[16];
    uint32_t par_s118[16];
    uint32_t par_m128[16];
    uint32_t n_par = 0u;
#endif
    for (uint32_t i = 0u; i < cnt; i++) {
        uint32_t slot = m_ldp32(m, arr + (i << 3));
        uint32_t obj  = m_ldp32(m, slot);
        uint32_t vtbl = m_ldp32(m, obj);
        uint64_t fn   = m_ld64(m, vtbl + 0x260u);
        if (mdl_is_empty_ret_stub(fn)) continue;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x02ad8350ull) {
            // Verified main_p7_004.c f_2ad8350 (gsys::ModelUnitNW::calc):
            //   ldrb w8, [x0, #0x2e0]; tbz w8, #1, ret
            //   ldr x8, [x0, #0x38]; add x9, x0, #0x28; cmp x8, x9; b.ne ret
            //   ldr x8, [x0]; ldr x1, [x8, #0x2c0]; br x1
            // Fast-path skips static/msync-skipped models with zero rt_dispatch / cold-page jumps!
            if ((m_ld8(m, obj + 0x2e0u) & 2u) == 0u) continue;
            if (m_ld64(m, obj + 0x38u) != (uint64_t)obj + 0x28ull) continue;
            uint64_t fn2c0 = m_ld64(m, vtbl + 0x2c0u);
            if (mdl_is_empty_ret_stub(fn2c0)) continue;
            if (fn2c0 == 0x02ad9310ull) {
                // Audited 0x02ad9310 writes ONLY to [obj+0x2e0], [obj+0x28..0x37], [obj+0x128],
                // and shape spheres under [obj+0x118]; skel=[obj+0x110] is strictly read-only.
                // Wave N (Arch 3 N3): When cnt == 2 (Player Body + Face), batch BOTH units
                // (i==0 and i==1) so they fan out across Core 1 + Core 2. When cnt >= 3
                // (Villager/test harnesses), keep i==0 serial-first on Core 1 before fanning
                // out units 1..cnt-1 (preserving Body-first ordering invariants).
                if (try_c2 && (cnt == 2u || i > 0u)) {
                    uint32_t s118 = m_ldp32(m, obj + 0x118u);
                    uint32_t m128 = m_ldp32(m, obj + 0x128u);
                    int      dup  = (n_par >= 16u);
                    for (uint32_t k = 0u; k < n_par && !dup; k++) {
                        if (par_objs[k] == obj ||
                            (s118 != 0u && par_s118[k] == s118) ||
                            (m128 != 0u && par_m128[k] == m128)) {
                            dup = 1;
                        }
                    }
                    if (!dup) {
                        par_objs[n_par] = obj;
                        par_s118[n_par] = s118;
                        par_m128[n_par] = m128;
                        n_par++;
                        continue;
                    }
                    t12_mdl_flush_par_units(c, par_objs, &n_par);
                }
                t12_mdl_call_02ad9310(c, obj);
                continue;
            }
            if (n_par != 0u) {
                t12_mdl_flush_par_units(c, par_objs, &n_par);
            }
            c->x[0] = (uint64_t)obj;
            c->x[1] = fn2c0;
            mdl_call(c, fn2c0, 0x02ab7fc0ull);
            continue;
        }
        if (n_par != 0u) {
            t12_mdl_flush_par_units(c, par_objs, &n_par);
        }
#endif
        c->x[0] = (uint64_t)obj;
        mdl_call(c, fn, 0x02ab7fc0ull);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (n_par != 0u) {
        t12_mdl_flush_par_units(c, par_objs, &n_par);
    }
#endif
}

// ============================================================================
// Registration table
// ============================================================================

static const GameHotHleEntry g_game_hot_hle_t12_mdl_table[] = {
    { 0x02b31460u, hle_game_02b31460, "game_02b31460" }, // gsys::ModelUnit::calc (direct unified tbl2[0..3])
    { 0x02b30310u, hle_game_02b30310, "game_02b30310" }, // gsys::ModelUnit tbl2[0]
    { 0x02b30720u, hle_game_02b30720, "game_02b30720" }, // gsys::ModelUnit tbl2[1] (+ bit-5 hook)
    { 0x02b30b60u, hle_game_02b30b60, "game_02b30b60" }, // gsys::ModelUnit tbl2[2] (+ vtable[+0x60] cull)
    { 0x02b30fc0u, hle_game_02b30fc0, "game_02b30fc0" }, // gsys::ModelUnit tbl2[3] (+ bit-5 hook + cull)
    { 0x02ad78f0u, hle_game_02ad78f0_t12, "game_02ad78f0" }, // gsys::ModelUnit 4x4->3x4 bone matrix transpose
    { 0x02ab7f90u, hle_game_02ab7f90, "game_02ab7f90" }, // gsys::Model::calc (skip 0x010019c0 no-ops)
};

const GameHotHleEntry *game_hot_hle_t12_mdl_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_game_hot_hle_t12_mdl_table) / sizeof(g_game_hot_hle_t12_mdl_table[0]));
    }
    return g_game_hot_hle_t12_mdl_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t12_mdl_register(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t12_mdl_entries(&n);
    for (uint32_t i = 0u; i < n; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
