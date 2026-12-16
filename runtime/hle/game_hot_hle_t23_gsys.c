// Native C HLE implementations of Tier-23 ACNH v1.0.0 gsys::Model & ModelScene
// Hotspots (strictly complementary to loader.c and t1..t22 — ZERO duplicate
// symbols and ZERO duplicate guest PCs across all runtime/):
//
//   1. 0x02ab78e0: gsys::Model::calcMtxUnitOnly (43 insns; direct-calls hle_game_02ab7990)
//   2. 0x02ab7990: gsys::Model::calcMtxUnit_ (175 insns; inner loop body of 02ab78e0 & 02ab7c60)
//   3. 0x02ab7c60: gsys::Model::calcMtx (201 insns; direct-calls hle_game_02abd050 & hle_game_02ab7990)
//   4. 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep (248 insns;
//                  inlines 0x02a20f60 & 0x02b3c880, fast-paths profiler 0x02b44a80/0x02b44b00)
//   5. 0x02af2670: gsys::ModelScene::drawModelMaterialPrep (224 insns; inlines 0x02b009d0)
//   6. 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep (496 insns;
//                  inlines 0x02af9a70, 0x02a25050, 0x02a25090, 0x02ade850, 0x02b1b130,
//                  0x02b1ac00, 0x02b27be0; direct-calls hle_game_02ab8640)
//   7. 0x02af1670: gsys::ModelScene::drawViewPasses (712 insns;
//                  inlines 0x02b08c60, 0x02b1d4b0, 0x02b26e90, 0x02adcf00;
//                  direct-calls hle_game_02adea80, hle_game_02b52cd0)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or 64-bit atomics or __thread TLS emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "acnh_perf_hooks.h"
#include "rt.h"
extern void hle_game_02ab8640(Cpu *c);
extern void hle_game_02abd050(Cpu *c);
extern void hle_game_02adea80(Cpu *c);
extern void hle_game_02b52cd0(Cpu *c);

// Sibling HLE weak fallback bodies (0 undefined weak relocs in RPX; overridden by strong defs at link time)
#define T23_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T23_WEAK_FALLBACK(hle_game_02affd70, 0x02affd70ull)
T23_WEAK_FALLBACK(hle_game_02abdb20, 0x02abdb20ull)
T23_WEAK_FALLBACK(hle_game_02abd760, 0x02abd760ull)
T23_WEAK_FALLBACK(hle_game_02a2a7f0, 0x02a2a7f0ull)
T23_WEAK_FALLBACK(hle_game_02ad0630, 0x02ad0630ull)
T23_WEAK_FALLBACK(hle_game_02ad0b70, 0x02ad0b70ull)
T23_WEAK_FALLBACK(hle_game_02b48ea0, 0x02b48ea0ull)
// Wave H Eng 4 (t40_render_jq.c) Layer3D + Stage-0 direct weak call fallbacks
T23_WEAK_FALLBACK(hle_game_02af2580, 0x02af2580ull)
T23_WEAK_FALLBACK(hle_game_02b00000, 0x02b00000ull)
T23_WEAK_FALLBACK(hle_game_02a43d50, 0x02a43d50ull)
T23_WEAK_FALLBACK(hle_game_029ca8a0, 0x029ca8a0ull)
T23_WEAK_FALLBACK(hle_game_02b51fe0, 0x02b51fe0ull)
T23_WEAK_FALLBACK(hle_game_02b52450, 0x02b52450ull)
T23_WEAK_FALLBACK(hle_game_02b52450_core0, 0x02b52450ull)
// Wave I (R4) hot leaf direct weak call fallbacks
T23_WEAK_FALLBACK(hle_game_029a9960, 0x029a9960ull)
T23_WEAK_FALLBACK(hle_game_02abd160, 0x02abd160ull)
T23_WEAK_FALLBACK(hle_game_02b001d0, 0x02b001d0ull)
// Wave M (t52_wave_m_render.c) direct weak call fallbacks
T23_WEAK_FALLBACK(hle_game_02b08d40, 0x02b08d40ull)
T23_WEAK_FALLBACK(hle_game_02adf330, 0x02adf330ull)
T23_WEAK_FALLBACK(hle_game_02b265b0, 0x02b265b0ull)
// Wave Q11 direct weak call fallbacks into t40_render_jq.c (0 undef weak relocs!)
T23_WEAK_FALLBACK(hle_game_02ade860, 0x02ade860ull)
T23_WEAK_FALLBACK(hle_game_02b09700, 0x02b09700ull)
T23_WEAK_FALLBACK(hle_game_02af9a90, 0x02af9a90ull)
// Wave Q12 direct weak call fallbacks for gsys::Model::calcMtx leaves (0 undef weak relocs!)
T23_WEAK_FALLBACK(hle_game_02ad8170, 0x02ad8170ull)
T23_WEAK_FALLBACK(hle_game_02ad78f0, 0x02ad78f0ull)
T23_WEAK_FALLBACK(hle_game_02669240, 0x02669240ull)
T23_WEAK_FALLBACK(hle_game_026692a0, 0x026692a0ull)
T23_WEAK_FALLBACK(hle_game_026693b0, 0x026693b0ull)
#undef T23_WEAK_FALLBACK

// Wave Q6: Cross-TU Core-2 / Core-0 worker weak fallbacks (ZERO undefined weak relocs!)
__attribute__((weak)) bool t12_c2_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn; (void)arg0; (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c2_mainscene_join(void) {}
__attribute__((weak)) bool t12_c0_mainscene_submit_bg(
    void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1), uint64_t arg0, uint64_t arg1) {
    (void)fn; (void)arg0; (void)arg1;
    return false;
}
__attribute__((weak)) void t12_c0_mainscene_join(void) {}
// Wave Q9 Cross-Engineer Interface Contract (strong def in t28_world_hot.c; 0 undef weak relocs!)
__attribute__((weak)) void t28_mainscene_c2_join_if_pending(void) {}
// Wave Q10 (Cut Q10-1A): Join async Core-2 DepthShadow before ShadowMask/release (strong def in t22_render_smp.c).
__attribute__((weak)) void t22_join_depth_shadow_c2_if_active(Cpu *c) {
    (void)c;
}
// Wave Q9 + Wave Q13 weak fallbacks (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!)
__attribute__((weak)) uint32_t acnh_perf_prop_gov_level(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
__attribute__((weak)) float acnh_perf_get_cam_dist(void) {
    return -1.0f;
}
__attribute__((weak)) bool acnh_perf_is_refl_cut(void) {
    return false;
}
// Wave Q17: Weak fallback for scene epoch (0 undef weak relocs; overridden if strongly defined).
__attribute__((weak)) uint32_t acnh_perf_get_scene_epoch(void) {
    return 0u;
}
// CharaMake / UI-preview & Player skeleton stagger shield weak fallbacks (strong defs in acnh_perf_hooks.c; 0 undef weak relocs!).
__attribute__((weak)) bool acnh_perf_model_forbids_skel_stagger(
    const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    (void)m; (void)model; (void)mc_hint;
    return false;
}
__attribute__((weak)) void acnh_perf_skel_stagger_inhibit_push(void) {}
__attribute__((weak)) void acnh_perf_skel_stagger_inhibit_pop(void) {}

// Wave Q13 + Wave W (W-C2 Rank #4b) + Wave W5.7: Guard Core-2 Stage-0 offload against active or
// imminent audren ticks (Real Wii U: 285000u [~0.41 ms headroom], safe after W4.9 cut Core-2 AudRen
// DSP CPU by -45%) and guard Core-0 fallback against active GX2 replay / pending FIFO (mirroring t28_world_hot.c!).
__attribute__((weak)) bool              g_gx2_is_real_wiiu = false;
__attribute__((weak)) volatile uint32_t g_gx2_replaying    = 0u;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
__attribute__((weak)) volatile float    g_gx2_last_rep_ms  = 0.0f;
static inline int t23_gx2_replaying(void) {
    // Wave W5.7: Restore Real Wii U rep_cutoff 6.0 -> 24.0 ms (6.0 ms was < 9.5..15.6 ms on 100%
    // of 3D frames, killing Core-0 Stage-0 EffectMgr fallback even when GX2 was idle!), while
    // keeping live (g_gx2_replaying | g_gx2_fifo_pending) != 0u as the instant guard.
    const float rep_cutoff = rt_is_real_wiiu() ? 24.0f : 3.2f;
#ifdef __WIIU__
    uint32_t v = g_gx2_replaying | g_gx2_fifo_pending;
    float    r = g_gx2_last_rep_ms;
    __asm__ __volatile__("lwsync" ::: "memory");
    return (v != 0u || r > rep_cutoff) ? 1 : 0;
#else
    return ((__atomic_load_n(&g_gx2_replaying, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_ACQUIRE)) != 0u ||
            g_gx2_last_rep_ms > rep_cutoff) ? 1 : 0;
#endif
}

#ifdef __WIIU__
extern volatile uint32_t g_audren_active;
extern volatile uint32_t g_audren_last_end_tb32;
static inline int t23_audren_busy_or_near(void) {
    uint32_t act = g_audren_active;
    __asm__ __volatile__("lwsync" ::: "memory");
    if (act != 0u) {
        return 1;
    }
    uint32_t last = g_audren_last_end_tb32;
    __asm__ __volatile__("lwsync" ::: "memory");
    if (last == 0u) {
        return 0;
    }
    uint32_t elapsed_tb = (uint32_t)(wiiu_tb32() - last);
    // Wave W5.7: Restore Real Wii U near_tb 242,000 -> 285,000 (~0.41 ms headroom before prio-8
    // ACNHAudrenC2; safe now that W4.9 cut Core-2 AudRen DSP CPU by -45%).
    uint32_t near_tb    = rt_is_real_wiiu() ? 285000u : 248600u;
    return (elapsed_tb > near_tb && elapsed_tb < 350000u) ? 1 : 0;
}
#else
static inline int t23_audren_busy_or_near(void) {
    return 0;
}
#endif

static inline int t23_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

#ifdef __WIIU__
extern int t22_stage0_run_on_c2(Cpu *c,
                                void (*c2_fn)(Cpu *c2, void *arg), void *c2_arg,
                                void (*c1_fn)(Cpu *c1, void *arg), void *c1_arg);
extern int gx2_clut_is_aliased(void);
extern void t51_join_c2_aal_if_pending(void);
#else
static inline void t51_join_c2_aal_if_pending(void) {}
__attribute__((weak)) int t22_stage0_run_on_c2(Cpu *c,
                                               void (*c2_fn)(Cpu *c2, void *arg), void *c2_arg,
                                               void (*c1_fn)(Cpu *c1, void *arg), void *c1_arg) {
    (void)c; (void)c2_fn; (void)c2_arg; (void)c1_fn; (void)c1_arg;
    return 0;
}
__attribute__((weak)) int gx2_clut_is_aliased(void) {
    return 0;
}
__attribute__((weak)) bool acnh_perf_shadow_frame_skipped_this_frame(void) {
    return false;
}
__attribute__((weak)) void acnh_perf_note_view0_3d_draw(void) {}
__attribute__((weak)) bool acnh_perf_opaque_2d_overlay_active(void) {
    return false;
}
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
static inline bool acnh_perf_model_forbids_skel_stagger(
    const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    (void)m; (void)model; (void)mc_hint;
    return false;
}
static inline void acnh_perf_skel_stagger_inhibit_push(void) {}
static inline void acnh_perf_skel_stagger_inhibit_pop(void) {}
#endif

// ============================================================================
// Common endian-safe memory, float, and dispatch helpers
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

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q14.1 Rank 4 helpers for View-0 draw-list secondary-pass classification:
// 1. ResSkeleton smoothMtxCount at ModelUnitNW+0x110 -> ResSkeleton+0x3a ONLY
//    (empirically verified on real ACNH RomFS: 100% of Player/NPC/Fish have smooth>0,
//    while 40/40 House* have rigid>0 & smooth=0; Insects are shielded by name below!).
static inline int t23_nw_is_skinned(const uint8_t *m, uint32_t mu32) {
    if (!t23_va_ok((uint64_t)mu32, 0x120ull)) return 0;
    uint64_t skel = m_ld64(m, mu32 + 0x110u);
    if (!t23_va_ok(skel, 0x10ull)) return 0;
    uint64_t res_skel = m_ld64(m, (uint32_t)skel);
    if (!t23_va_ok(res_skel, 0x40ull)) return 0;
    uint32_t rs32 = (uint32_t)res_skel;
    return (m_ld16(m, rs32 + 0x3au) != 0u) ? 1 : 0;
}

// 2. ResModel name prefix/substring check at ModelUnitNW+0xd8 -> ResModel+0x08 (+2 ASCII)
//    so Player/Npc/Insect/Fish actors and Water/Sea/River/Ocean/Waterfall models are 100% shielded.
static inline int t23_ascii_has_sub(const uint8_t *m, uint32_t str_va, uint32_t len,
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

// Wave Q17: 256-entry direct-mapped ResModel name classification cache (Core 1 only in 0x02af1670).
// Keyed by (mem, res_mdl32, p_name32, scene_epoch, name_head64) so there is ZERO stale-cache risk
// across scene reloads or host unit tests. Keeps t23_nw_is_skinned exact (per-instance mu+0x110).
typedef struct T23ResMdlCacheSlot {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       res_mdl32;
    uint32_t       p_name32;
    uint32_t       epoch;
    uint64_t       name_head;
    uint8_t        flags; // bit0=water, bit1=actor, bit2=sky, bit7=valid
} T23ResMdlCacheSlot;

typedef struct __attribute__((aligned(64))) T23ResMdlCoreBank {
    T23ResMdlCacheSlot slots[256];
} T23ResMdlCoreBank;

static T23ResMdlCoreBank s_t23_res_cache[3] __attribute__((aligned(64)));

static inline uint32_t t23_gsys_core_idx3(void) {
#ifdef __WIIU__
    uint32_t cid = (uint32_t)wiiu_current_core();
    return (cid < 3u) ? cid : 0u;
#else
    return 0u;
#endif
}

static inline void t23_nw_classify_name(const uint8_t *m, uint32_t mu32,
                                        uint32_t scene_epoch,
                                        int *out_is_water, int *out_is_actor,
                                        int *out_is_sky) {
    *out_is_water = 0;
    *out_is_actor = 0;
    *out_is_sky   = 0;
    if (!t23_va_ok((uint64_t)mu32, 0xe0ull)) return;
    uint64_t res_mdl = m_ld64(m, mu32 + 0xd8u);
    if (!t23_va_ok(res_mdl, 0x10ull)) return;
    uint32_t rm32   = (uint32_t)res_mdl;
    uint64_t p_name = m_ld64(m, rm32 + 8u);
    if (!t23_va_ok(p_name, 0x10ull)) return;
    uint32_t pn32      = (uint32_t)p_name;
    uint64_t name_head = m_ld64(m, pn32);
    uint32_t heap_ep   = rt_heap_destroy_epoch();
    uint32_t idx       = ((rm32 >> 4) ^ (rm32 >> 12)) & 255u;
    T23ResMdlCacheSlot *slot = &s_t23_res_cache[t23_gsys_core_idx3()].slots[idx];
    if (__builtin_expect((slot->flags & 0x80u) != 0u &&
                         slot->heap_epoch == heap_ep &&
                         slot->res_mdl32 == rm32 &&
                         slot->p_name32 == pn32 &&
                         slot->epoch == scene_epoch &&
                         slot->name_head == name_head &&
                         slot->mem == m, 1)) {
        uint8_t fl = slot->flags;
        *out_is_water = (int)(fl & 1u);
        *out_is_actor = (int)((fl >> 1) & 1u);
        *out_is_sky   = (int)((fl >> 2) & 1u);
        return;
    }

    uint32_t len = (uint32_t)(name_head & 0xffffull);
    uint8_t  fl  = 0x80u;
    if (len >= 3u && len <= 64u && t23_va_ok(p_name + 2ull, (uint64_t)len)) {
        uint32_t s  = pn32 + 2u;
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
            t23_ascii_has_sub(m, s, len, "UnitIcon", 8u) ||
            t23_ascii_has_sub(m, s, len, "Tool", 4u)) {
            fl |= 2u; // is_actor
        } else {
            if (t23_ascii_has_sub(m, s, len, "Sky", 3u) ||
                t23_ascii_has_sub(m, s, len, "ParkVR", 6u) ||
                t23_ascii_has_sub(m, s, len, "Cloud", 5u) ||
                t23_ascii_has_sub(m, s, len, "Sun", 3u) ||
                t23_ascii_has_sub(m, s, len, "Moon", 4u) ||
                t23_ascii_has_sub(m, s, len, "Env", 3u)) {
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
                t23_ascii_has_sub(m, s, len, "Water", 5u) ||
                t23_ascii_has_sub(m, s, len, "River", 5u) ||
                t23_ascii_has_sub(m, s, len, "Ocean", 5u) ||
                t23_ascii_has_sub(m, s, len, "Sea", 3u)) {
                fl |= 1u; // is_water
            }
        }
    }
    slot->mem        = m;
    slot->heap_epoch = heap_ep;
    slot->res_mdl32  = rm32;
    slot->p_name32   = pn32;
    slot->epoch      = scene_epoch;
    slot->name_head  = name_head;
    slot->flags      = fl;
    *out_is_water = (int)(fl & 1u);
    *out_is_actor = (int)((fl >> 1) & 1u);
    *out_is_sky   = (int)((fl >> 2) & 1u);
}
#endif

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

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, f32_to_u32(f));
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

static __attribute__((noinline)) void t23_call_slow(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t23_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(target), 0)) {
        if (target == 0x010019c0ull || target == 0x0173b8b0ull || target == 0x02c78c20ull) {
            return;
        }
    }
#endif
    t23_call_slow(c, target, ret_lr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t23_call_weak(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#define T23_CALL_WEAK(c, fn, pc, lr) t23_call_weak((c), (fn), (pc), (lr))

// Wave Q12: 0-ULP bit-exact fast-path dispatchers for gsys::Model::calcMtx / calcMtxUnit_ leaves.
// All PCs and instruction bodies verified from ARM64 NSO disassembly:
//   - 0x02ad97d0 (ModelUnitNW::vt[+0x258]): 6-insn bit-test leaf on [obj+0x2e0] (0x20 if w1==0, 0x10 if w1==1)
//   - 0x01792650 (ModelUnit::vt[+0x258]):   2-insn `mov w0, wzr; ret`
//   - 0x02ad8170 (ModelUnitNW::vt[+0x288]): strong HLE hle_game_02ad8170 in t3.c
//   - 0x017926b0 (ModelUnit::vt[+0x288]):   1-insn `ret` no-op
//   - 0x02ad78f0 (ModelUnitNW::vt[+0x70]):  strong HLE hle_game_02ad78f0 in t3.c
//   - 0x017922c0 (ModelUnit::vt[+0x70]):    1-insn `ret` no-op
//   - 0x02669240 / 0x026692a0 / 0x026693b0: strong HLEs in t38_phive_as.c (asys::ModelCalcCallback)
ACNH_ALWAYS_INLINE void t23_call_unit_fn258(Cpu *c, uint32_t obj, uint32_t mode, uint64_t ret_lr) {
    uint8_t *m     = c->mem;
    uint64_t fn258 = m_ld64(m, m_ldp32(m, obj) + 0x258u);
    if (__builtin_expect(fn258 == 0x02ad97d0ull, 1)) {
        uint8_t fl = m_ld8(m, obj + 0x2e0u);
        c->x[0]    = (mode == 0u) ? ((fl & 0x20u) ? 1ull : 0ull)
                                  : ((mode == 1u) ? ((fl & 0x10u) ? 1ull : 0ull) : 0ull);
        return;
    }
    if (fn258 == 0x01792650ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)mode;
    t23_call(c, fn258, ret_lr);
}

ACNH_ALWAYS_INLINE void t23_call_unit_fn288(Cpu *c, uint32_t obj, uint64_t mtx_va,
                                            uint64_t scale_va, uint64_t ret_lr) {
    uint8_t *m     = c->mem;
    uint64_t fn288 = m_ld64(m, m_ldp32(m, obj) + 0x288u);
    if (__builtin_expect(fn288 == 0x02ad8170ull, 1)) {
        c->x[0] = (uint64_t)obj;
        c->x[1] = mtx_va;
        c->x[2] = scale_va;
        t23_call_weak(c, hle_game_02ad8170, 0x02ad8170ull, ret_lr);
        return;
    }
    if (fn288 == 0x017926b0ull) {
        return;
    }
    c->x[0] = (uint64_t)obj;
    c->x[1] = mtx_va;
    c->x[2] = scale_va;
    t23_call(c, fn288, ret_lr);
}

ACNH_ALWAYS_INLINE void t23_call_unit_fn70(Cpu *c, uint32_t obj, uint64_t dst_va,
                                           uint64_t bone_idx, uint64_t ret_lr) {
    uint8_t *m    = c->mem;
    uint64_t fn70 = m_ld64(m, m_ldp32(m, obj) + 0x70u);
    if (__builtin_expect(fn70 == 0x02ad78f0ull, 1)) {
        c->x[0] = (uint64_t)obj;
        c->x[1] = dst_va;
        c->x[2] = bone_idx;
        t23_call_weak(c, hle_game_02ad78f0, 0x02ad78f0ull, ret_lr);
        return;
    }
    if (fn70 == 0x017922c0ull) {
        return;
    }
    c->x[0] = (uint64_t)obj;
    c->x[1] = dst_va;
    c->x[2] = bone_idx;
    t23_call(c, fn70, ret_lr);
}

ACNH_ALWAYS_INLINE void t23_call_model_cb(Cpu *c, uint32_t cb, uint32_t vt_off,
                                          uint32_t model, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, cb) + vt_off);
    c->x[0] = (uint64_t)cb;
    c->x[1] = (uint64_t)model;
    if (vt_off == 0u && __builtin_expect(fn == 0x02669240ull, 1)) {
        t23_call_weak(c, hle_game_02669240, 0x02669240ull, ret_lr);
        return;
    }
    if (vt_off == 8u && __builtin_expect(fn == 0x026692a0ull, 1)) {
        t23_call_weak(c, hle_game_026692a0, 0x026692a0ull, ret_lr);
        return;
    }
    if (vt_off == 0x10u && __builtin_expect(fn == 0x026693b0ull, 1)) {
        t23_call_weak(c, hle_game_026693b0, 0x026693b0ull, ret_lr);
        return;
    }
    t23_call(c, fn, ret_lr);
}
#else
#define T23_CALL_WEAK(c, fn, pc, lr) t23_call((c), (pc), (lr))
#endif

ACNH_HOT void hle_game_02ab7990(Cpu *c);
ACNH_HOT void hle_game_02afef70(Cpu *c);
ACNH_HOT void hle_game_02aff100(Cpu *c);
ACNH_HOT void hle_game_02aff120(Cpu *c);
ACNH_HOT void hle_game_02aff240(Cpu *c);
ACNH_HOT void hle_game_02aff320(Cpu *c);
ACNH_HOT void hle_game_02aff540(Cpu *c);
ACNH_HOT void hle_game_02aff650(Cpu *c);
ACNH_HOT void hle_game_02aff870(Cpu *c);
ACNH_HOT void hle_game_02aff9b0(Cpu *c);
ACNH_HOT void hle_game_02affa20(Cpu *c);
ACNH_HOT void hle_game_02affb30(Cpu *c);
ACNH_HOT void hle_game_02affbc0(Cpu *c);
ACNH_HOT void hle_game_02affcb0(Cpu *c);
ACNH_HOT void hle_game_02affd10(Cpu *c);
ACNH_HOT void hle_game_02affdd0(Cpu *c);
ACNH_HOT void hle_game_02affe40(Cpu *c);
ACNH_HOT void hle_game_02affec0(Cpu *c);
ACNH_HOT void hle_game_02afff80(Cpu *c);
ACNH_HOT void hle_game_02afffa0(Cpu *c);

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02ab7990(c);
}
ACNH_ALWAYS_INLINE void t23_call_02ab8640(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02ab8640(c);
}
ACNH_ALWAYS_INLINE void t23_call_02abd050(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02abd050(c);
}
ACNH_ALWAYS_INLINE void t23_call_02adea80(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    // Wave I (R2): hle_game_02adea80 itself now owns the t22_try_parallel_model_draw() hook!
    hle_game_02adea80(c);
}
ACNH_ALWAYS_INLINE void t23_call_02b52cd0(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02b52cd0(c);
}
ACNH_ALWAYS_INLINE void t23_call_02affd70(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_game_02affd70(c);
}
#define T23_DIRECT_CALL(c, fn, pc, ret_lr) do { (void)(ret_lr); fn(c); } while (0)
#else
ACNH_ALWAYS_INLINE void t23_call_02ab7990(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02ab7990ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02ab8640(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02ab8640ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02abd050(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02abd050ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02adea80(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02adea80ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02b52cd0(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02b52cd0ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t23_call_02affd70(Cpu *c, uint64_t ret_lr) {
    t23_call(c, 0x02affd70ull, ret_lr);
}
#define T23_DIRECT_CALL(c, fn, pc, ret_lr) t23_call((c), (pc), (ret_lr))
#endif

// ============================================================================
// Inlined tiny pure-leaf gsys helpers (unpatched in Unicorn differential tests)
// ============================================================================

// 0x02a20f60 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02a20f60(uint8_t *m, uint32_t obj) {
    uint8_t b10 = m_ld8(m, obj + 0x10u);
    m_st8(m, obj + 0x12u, 0u);
    if (b10 == 0u && m_ld8(m, obj + 0x11u) == 0u) {
        if (m_ld64(m, obj + 0x648u) != 0ull) {
            m_st64(m, obj + 0x648u, 0ull);
        }
    }
}

// 0x02a25050 (15 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02a25050(const uint8_t *m, uint32_t cam) {
    uint16_t h = m_ld16(m, cam + 0x8au);
    if ((h & 2u) != 0u && (h & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, cam + 0x1f8u);
        if (p != 0ull) {
            return p + 8ull;
        }
    }
    uint64_t f78 = m_ld64(m, cam + 0x78u);
    return (f78 != 0ull) ? f78 : m_ld64(m, 0x0431a0c0u);
}

// 0x02a25090 (15 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02a25090(const uint8_t *m, uint32_t cam) {
    uint16_t h = m_ld16(m, cam + 0x8au);
    if ((h & 2u) != 0u && (h & 0x21u) != 0u) {
        uint64_t p = m_ld64(m, cam + 0x1f8u);
        if (p != 0ull) {
            return m_ld64(m, (uint32_t)p + 0x100u);
        }
    }
    uint64_t f80 = m_ld64(m, cam + 0x80u);
    return (f80 != 0ull) ? f80 : m_ld64(m, 0x0431a0c8u);
}

// 0x02af9a70 (8 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02af9a70(uint8_t *m, uint32_t obj, uint32_t flag) {
    uint32_t v = m_ld32(m, obj + 0xf4u);
    v = ((flag & 1u) != 0u) ? (v | 2u) : (v & ~2u);
    m_st16(m, obj + 0x144u, 0u);
    m_st32(m, obj + 0xf4u, v);
}

// 0x02b1b130 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b1b130(const uint8_t *m, uint32_t obj) {
    if (m_ld64(m, obj + 0x418u) == 0ull) {
        return 0u;
    }
    return (m_ld8(m, m_ldp32(m, obj + 8u) + 0x530u) != 0u) ? 1u : 0u;
}

// 0x02b1d4b0 (9 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b1d4b0(const uint8_t *m, uint32_t obj) {
    if (m_ld64(m, obj + 0x440u) == 0ull) {
        return 0u;
    }
    return (m_ld8(m, m_ldp32(m, obj + 8u) + 0x5d0u) != 0u) ? 1u : 0u;
}

// 0x02b26e90 (14 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b26e90(const uint8_t *m, uint32_t obj) {
    uint32_t p8 = m_ldp32(m, obj + 8u);
    if (m_ld8(m, p8 + 0xa10u) == 0u) {
        return 0u;
    }
    if (m_ld8(m, p8 + 0x4d0u) == 0u) {
        return 0u;
    }
    return (m_ld8(m, p8 + 0x1660u) == 0u) ? 1u : 0u;
}

// 0x02b009d0 (25 insns, 0 BLs)
ACNH_ALWAYS_INLINE uint64_t t23_inline_02b009d0(const uint8_t *m, uint32_t obj, uint32_t vid) {
    uint32_t p248 = m_ldp32(m, obj + 0x248u);
    uint32_t arr  = m_ldp32(m, p248 + 0x10u);
    uint32_t cap  = m_ld32(m, p248 + 8u);
    uint32_t ent  = (cap > vid)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)vid * 0x2558LL)
        : arr;
    if ((m_ld8(m, obj + 0x14c0u) & 8u) == 0u) {
        return (uint64_t)(ent + 0x860u);
    }
    uint32_t flg = m_ld32(m, ent + 8u);
    if ((flg & 0x800u) != 0u) {
        return (uint64_t)(ent + 0x1160u);
    }
    if ((flg & 1u) != 0u) {
        return (uint64_t)(ent + 0x940u);
    }
    return (uint64_t)(ent + (((flg & 0x1000u) != 0u) ? 0x1080u : 0x860u));
}

// 0x02b1ac00 (35 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02b1ac00(uint8_t *m, uint32_t obj, uint32_t flag) {
    uint8_t b = m_ld8(m, obj + 0x324u);
    b = ((flag & 1u) != 0u) ? (uint8_t)(b | 2u) : (uint8_t)(b & ~2u);
    m_st8(m, obj + 0x324u, b);
    if ((b & 7u) != 7u) {
        return;
    }
    uint32_t frame = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x04319b70u)) + 0xcu);
    m_st32(m, obj + 0x320u, frame);
    uint32_t v314 = m_ld32(m, obj + 0x314u);
    uint32_t v310 = m_ld32(m, obj + 0x310u);
    if (v314 < v310) {
        m_st32(m, obj + 0x314u, v310);
    }
    uint32_t cnt = m_ld32(m, obj + 0x248u);
    if (cnt != 0u) {
        uint32_t p    = m_ldp32(m, obj + 0x250u) + 0x80u;
        uint32_t best = m_ld32(m, obj + 0x318u);
        for (uint32_t i = 0u; i < cnt; i++, p += 0x88u) {
            uint32_t cur = m_ld32(m, p);
            if (best < cur) {
                best = cur;
                m_st32(m, obj + 0x318u, best);
            }
        }
    }
    m_st32(m, obj + 0x310u, 0u);
}

// 0x02b27be0 (18 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02b27be0(uint8_t *m, uint32_t obj) {
    memset(m + obj + 0xcu, 0, 0x44u);
}

// 0x02adcf00 (21 insns, 0 BLs)
ACNH_ALWAYS_INLINE void t23_inline_02adcf00(uint8_t *m, uint32_t dst, uint64_t str_ptr,
                                            uint64_t x2_res, uint32_t mask_val,
                                            uint32_t w4, uint32_t w5, uint32_t w6,
                                            uint32_t w7, uint32_t sp0_w8) {
    m_st64(m, dst + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, dst + 0x08u, str_ptr);
    m_st64(m, dst + 0x10u, x2_res);
    m_st32(m, dst + 0x18u, mask_val);
    m_st32(m, dst + 0x1cu, w4);
    m_st32(m, dst + 0x20u, w5);
    m_st32(m, dst + 0x24u, w6);
    m_st32(m, dst + 0x28u, w7);
    m_st32(m, dst + 0x2cu, sp0_w8);
    m_st64(m, dst + 0x30u, 0x000000010000000full);
    m_st64(m, dst + 0x38u, 0xffffffff00000000ull);
    m_st64(m, dst + 0x40u, 0x00000000ffffffffull);
    m_st64(m, dst + 0x48u, m_ld64(m, 0x0431a9e0u) + 0x10ull);
}

// 0x02b08c20 (15 insns, 0 BLs): check if draw-list slot has entries matching mask
ACNH_ALWAYS_INLINE uint32_t t23_inline_02b08c20(const uint8_t *m, uint32_t view,
                                                int32_t idx, uint32_t mask) {
    uint64_t p = m_ld64(m, view + 0x3e8u);
    if (p == 0ull) {
        return 0u;
    }
    uint32_t ent = (uint32_t)((int64_t)p + ((int64_t)idx << 6));
    if ((int32_t)m_ld32(m, ent + 0x3cu) < 1) {
        return 0u;
    }
    return ((m_ld32(m, ent + 0x1cu) & mask) != 0u) ? 1u : 0u;
}

// 0x02b08c60 (4 insns, 0 BLs): get draw-list slot pointer
ACNH_ALWAYS_INLINE uint64_t t23_inline_02b08c60(const uint8_t *m, uint32_t view, int32_t idx) {
    return m_ld64(m, view + 0x3e8u) + (uint64_t)((int64_t)idx << 6);
}

// 0x02ade820 (9 insns, 0 BLs): restore saved texture slot [view + slot*8 + 0x178] -> +0x20
ACNH_ALWAYS_INLINE void t23_inline_02ade820(uint8_t *m, uint32_t view, int32_t slot) {
    uint32_t p   = (uint32_t)((int64_t)view + ((int64_t)slot << 3));
    uint64_t val = m_ld64(m, p + 0x178u);
    if (val != 0ull) {
        m_st64(m, p + 0x20u, val);
        m_st64(m, p + 0x178u, 0ull);
    }
}

// Shared [obj + 0x248] per-view entry lookup (stride 0x2558)
ACNH_ALWAYS_INLINE uint32_t t23_view_ent_2558(const uint8_t *m, uint32_t obj, uint32_t vid) {
    uint32_t p248  = m_ldp32(m, obj + 0x248u);
    uint32_t cap8  = m_ld32(m, p248 + 8u);
    uint32_t arr10 = m_ldp32(m, p248 + 0x10u);
    return (cap8 > vid) ? (arr10 + vid * 0x2558u) : arr10;
}

// Fast-path profiler begin (0x02b44a80) / end (0x02b44b00):
// When prof == 0 || [prof+0x94] == 0 || [prof+0x90] == 0 (retail default), both are no-ops.
ACNH_ALWAYS_INLINE void t23_prof_begin(Cpu *c, uint32_t prof, uint32_t sp32,
                                       uint64_t str_vt, uint64_t str_ptr,
                                       uint64_t ret_lr) {
    uint8_t *m = c->mem;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(prof == 0u ||
                         m_ld8(m, prof + 0x94u) == 0u ||
                         m_ld32(m, prof + 0x90u) == 0u, 1)) {
        return;
    }
#endif
    m_st64(m, sp32, str_vt);
    m_st64(m, sp32 + 8u, str_ptr);
    if (prof != 0u && m_ld8(m, prof + 0x94u) != 0u && m_ld32(m, prof + 0x90u) != 0u) {
        c->x[0] = (uint64_t)prof;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = 3ull;
        t23_call(c, 0x02b44a80ull, ret_lr);
    }
}

ACNH_ALWAYS_INLINE void t23_prof_end(Cpu *c, uint32_t prof, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    if (__builtin_expect(prof != 0u &&
                         m_ld8(m, prof + 0x94u) != 0u &&
                         m_ld32(m, prof + 0x90u) != 0u, 0)) {
        c->x[0] = (uint64_t)prof;
        t23_call(c, 0x02b44b00ull, ret_lr);
    }
}

// Shared helper for the [scene+0x55d8] render-stage callback used in 0x02af1670 & 0x02af2670.
static void t23_cb55d8(Cpu *c, uint32_t scene, uint32_t ctx, uint32_t view,
                       uint32_t vtbl_off, uint32_t stage, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t cb = m_ldp32(m, scene + 0x55d8u);
    if (cb == 0u) {
        return;
    }
    uint32_t vid = (uint32_t)m_ld8(m, view + 8u);
    uint32_t cap = m_ld32(m, scene + 0x108u);
    uint32_t arr = m_ldp32(m, scene + 0x110u);
    uint32_t x4  = (cap > vid) ? (arr + vid * 0x430u) : arr;
    uint64_t fn  = m_ld64(m, m_ldp32(m, cb) + vtbl_off);
    c->x[0] = (uint64_t)cb;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)stage;
    c->x[3] = (uint64_t)scene;
    c->x[4] = (uint64_t)x4;
    t23_call(c, fn, ret_lr);
}

// Shared helper for ModelUnit calcMtx loop (0x02ab7990).
static void t23_run_model_units(Cpu *c, uint32_t model, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t count = m_ld32(m, model + 0x40u);
    if (count == 0u) {
        return;
    }
    uint32_t arr = m_ldp32(m, model + 0x48u);
    for (uint32_t i = 0u; i < count; i++) {
        c->x[0] = (uint64_t)model;
        c->x[1] = m_ld64(m, arr + (i << 3));
        t23_call_02ab7990(c, ret_lr);
    }
}

// ============================================================================
// 1. 0x02ab78e0: gsys::Model::calcMtxUnitOnly (43 insns)
// ============================================================================

ACNH_HOT void hle_game_02ab78e0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t model = (uint32_t)c->x[0];
    uint32_t cb    = m_ldp32(m, model + 0x58u);
    bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, (uint64_t)model, 0ull);
    if (inhibit_stagger) {
        acnh_perf_skel_stagger_inhibit_push();
    }

    if (cb != 0u) {
        uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb) + 8u);
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn_pre, 0x02ab7910ull);

        t23_run_model_units(c, model, 0x02ab792cull);

        uint64_t fn_post = m_ld64(m, m_ldp32(m, cb) + 0x10u);
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn_post, 0x02ab7948ull);
    } else {
        t23_run_model_units(c, model, 0x02ab7968ull);
    }

    if (inhibit_stagger) {
        acnh_perf_skel_stagger_inhibit_pop();
    }

    m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
}

// ============================================================================
// 2. 0x02ab7990: gsys::Model::calcMtxUnit_ (175 insns)
// ============================================================================

ACNH_ALWAYS_INLINE void t23_norm_col(Cpu *c, uint32_t *a_u, uint32_t *b_u, uint32_t *d_u,
                                     uint64_t sqrt_ret_lr) {
    float fa = u32_to_f32(*a_u);
    float fb = u32_to_f32(*b_u);
    float fd = u32_to_f32(*d_u);
    float s0 = fa * fa;
    float s1 = fb * fb;
    s0 = s0 + s1;
    s1 = fd * fd;
    s1 = s0 + s1;
    float len = sqrtf(s1);
    if (__builtin_expect(!(len == len), 0)) {
        v_set_f32_zero_hi(c, 0u, s1);
        t23_call(c, 0x0320e570ull, sqrt_ret_lr);
        len = v_get_f32(c, 0u);
    }
    if (len > 0.0f) {
        float inv = 1.0f / len;
        *a_u = f32_to_u32(inv * fa);
        *b_u = f32_to_u32(inv * fb);
        *d_u = f32_to_u32(inv * fd);
    }
}

#ifdef __WIIU__
// Wave O (Cut O5): 0-ULP exact Espresso Paired-Singles 2-column normalizer (NO ps_madd!).
ACNH_ALWAYS_INLINE void t23_norm_2cols_ps(Cpu *c,
                                          uint32_t *a0_u, uint32_t *b0_u, uint32_t *d0_u, uint64_t lr0,
                                          uint32_t *a1_u, uint32_t *b1_u, uint32_t *d1_u, uint64_t lr1) {
    float a_p[2]  __attribute__((aligned(8))) = { u32_to_f32(*a0_u), u32_to_f32(*a1_u) };
    float b_p[2]  __attribute__((aligned(8))) = { u32_to_f32(*b0_u), u32_to_f32(*b1_u) };
    float d_p[2]  __attribute__((aligned(8))) = { u32_to_f32(*d0_u), u32_to_f32(*d1_u) };
    float s1_p[2] __attribute__((aligned(8)));
    double fa, fb, fd, t0, t1;
    __asm__ volatile(
        "psq_l   %[fa], 0(%[ap]), 0, 0\n\t"
        "psq_l   %[fb], 0(%[bp]), 0, 0\n\t"
        "psq_l   %[fd], 0(%[dp]), 0, 0\n\t"
        "ps_mul  %[t0], %[fa],    %[fa]\n\t"
        "ps_mul  %[t1], %[fb],    %[fb]\n\t"
        "ps_add  %[t0], %[t0],    %[t1]\n\t"
        "ps_mul  %[t1], %[fd],    %[fd]\n\t"
        "ps_add  %[t0], %[t0],    %[t1]\n\t"
        "psq_st  %[t0], 0(%[sp]), 0, 0\n\t"
        : [fa] "=&f"(fa), [fb] "=&f"(fb), [fd] "=&f"(fd), [t0] "=&f"(t0), [t1] "=&f"(t1),
          "=m"(s1_p)
        : [ap] "b"(a_p), [bp] "b"(b_p), [dp] "b"(d_p), [sp] "b"(s1_p),
          "m"(a_p), "m"(b_p), "m"(d_p)
    );
    float len0 = sqrtf(s1_p[0]);
    if (__builtin_expect(!(len0 == len0), 0)) {
        v_set_f32_zero_hi(c, 0u, s1_p[0]);
        t23_call(c, 0x0320e570ull, lr0);
        len0 = v_get_f32(c, 0u);
    }
    float len1 = sqrtf(s1_p[1]);
    if (__builtin_expect(!(len1 == len1), 0)) {
        v_set_f32_zero_hi(c, 0u, s1_p[1]);
        t23_call(c, 0x0320e570ull, lr1);
        len1 = v_get_f32(c, 0u);
    }
    if (__builtin_expect(len0 > 0.0f && len1 > 0.0f, 1)) {
        float inv_p[2] __attribute__((aligned(8))) = { 1.0f / len0, 1.0f / len1 };
        double iv, ra, rb, rd;
        __asm__ volatile(
            "psq_l   %[iv], 0(%[ip]), 0, 0\n\t"
            "psq_l   %[ra], 0(%[ap]), 0, 0\n\t"
            "psq_l   %[rb], 0(%[bp]), 0, 0\n\t"
            "psq_l   %[rd], 0(%[dp]), 0, 0\n\t"
            "ps_mul  %[ra], %[iv],    %[ra]\n\t"
            "ps_mul  %[rb], %[iv],    %[rb]\n\t"
            "ps_mul  %[rd], %[iv],    %[rd]\n\t"
            "psq_st  %[ra], 0(%[ap]), 0, 0\n\t"
            "psq_st  %[rb], 0(%[bp]), 0, 0\n\t"
            "psq_st  %[rd], 0(%[dp]), 0, 0\n\t"
            : [iv] "=&f"(iv), [ra] "=&f"(ra), [rb] "=&f"(rb), [rd] "=&f"(rd),
              "+m"(a_p), "+m"(b_p), "+m"(d_p)
            : [ip] "b"(inv_p), [ap] "b"(a_p), [bp] "b"(b_p), [dp] "b"(d_p),
              "m"(inv_p)
        );
        *a0_u = f32_to_u32(a_p[0]); *b0_u = f32_to_u32(b_p[0]); *d0_u = f32_to_u32(d_p[0]);
        *a1_u = f32_to_u32(a_p[1]); *b1_u = f32_to_u32(b_p[1]); *d1_u = f32_to_u32(d_p[1]);
    } else {
        if (len0 > 0.0f) {
            float inv0 = 1.0f / len0;
            *a0_u = f32_to_u32(inv0 * a_p[0]);
            *b0_u = f32_to_u32(inv0 * b_p[0]);
            *d0_u = f32_to_u32(inv0 * d_p[0]);
        }
        if (len1 > 0.0f) {
            float inv1 = 1.0f / len1;
            *a1_u = f32_to_u32(inv1 * a_p[1]);
            *b1_u = f32_to_u32(inv1 * b_p[1]);
            *d1_u = f32_to_u32(inv1 * d_p[1]);
        }
    }
}
#endif

ACNH_HOT void hle_game_02ab7990(Cpu *c) {
    uint8_t *m     = c->mem;
    uint32_t model = (uint32_t)c->x[0];
    uint32_t unit  = (uint32_t)c->x[1];

    uint32_t idx1c = (uint32_t)m_ld16(m, unit + 0x1cu);
    uint32_t arr38 = m_ldp32(m, model + 0x38u);
    uint32_t slot  = m_ldp32(m, arr38 + (idx1c << 3));
    if ((m_ld8(m, slot + 0x1eu) & 0x10u) == 0u) {
        c->x[0] = (uint64_t)idx1c;
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    int16_t  parent_unit = (int16_t)m_ld16(m, unit + 0x18u);
    uint32_t unit_obj    = m_ldp32(m, unit);
    int16_t  parent_bone = -1;
    if (parent_unit != -1) {
        parent_bone = (int16_t)m_ld16(m, unit + 0x1au);
    }

    if (parent_unit == -1 || parent_bone == -1) {
        if ((m_ld8(m, model + 0x280u) & 1u) == 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            t23_call_unit_fn258(c, unit_obj, 0u, 0x02ab7bd8ull);
#else
            uint64_t fn258 = m_ld64(m, m_ldp32(m, unit_obj) + 0x258u);
            c->x[0] = (uint64_t)unit_obj;
            c->x[1] = 0ull;
            t23_call(c, fn258, 0x02ab7bd8ull);
#endif
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
                c->sp = orig_sp;
                return;
            }
        }
#ifdef __WIIU__
        float p_a[2] __attribute__((aligned(8))) = { m_ldf32(m, model + 0x268u), m_ldf32(m, model + 0x26cu) };
        float p_b[2] __attribute__((aligned(8))) = { m_ldf32(m, model + 0x274u), m_ldf32(m, model + 0x278u) };
        float p_o[2] __attribute__((aligned(8)));
        double va, vb, vo;
        __asm__ volatile(
            "psq_l   %[va], 0(%[pa]), 0, 0\n\t"
            "psq_l   %[vb], 0(%[pb]), 0, 0\n\t"
            "ps_mul  %[vo], %[va],    %[vb]\n\t"
            "psq_st  %[vo], 0(%[po]), 0, 0\n\t"
            : [va] "=&f"(va), [vb] "=&f"(vb), [vo] "=&f"(vo), "=m"(p_o)
            : [pa] "b"(p_a), [pb] "b"(p_b), [po] "b"(p_o), "m"(p_a), "m"(p_b)
        );
        float sx = p_o[0];
        float sy = p_o[1];
        float sz = m_ldf32(m, model + 0x270u) * m_ldf32(m, model + 0x27cu);
#else
        float sx = m_ldf32(m, model + 0x268u) * m_ldf32(m, model + 0x274u);
        float sy = m_ldf32(m, model + 0x26cu) * m_ldf32(m, model + 0x278u);
        float sz = m_ldf32(m, model + 0x270u) * m_ldf32(m, model + 0x27cu);
#endif
        m_stf32(m, sp32 + 0u, sx);
        m_stf32(m, sp32 + 4u, sy);
        m_stf32(m, sp32 + 8u, sz);

#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_unit_fn288(c, unit_obj, (uint64_t)(model + 0x238u), (uint64_t)sp32, 0x02ab7c20ull);
#else
        uint64_t fn288 = m_ld64(m, m_ldp32(m, unit_obj) + 0x288u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = (uint64_t)(model + 0x238u);
        c->x[2] = (uint64_t)sp32;
        t23_call(c, fn288, 0x02ab7c20ull);
#endif
        c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
        c->sp = orig_sp;
        return;
    }

    uint32_t parent_ent = m_ldp32(m, (uint32_t)((int64_t)arr38 + (int64_t)parent_unit * 8LL));
    uint32_t parent_obj = m_ldp32(m, parent_ent);
    {
#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_unit_fn258(c, parent_obj, 1u, 0x02ab7a0cull);
#else
        uint64_t fn258 = m_ld64(m, m_ldp32(m, parent_obj) + 0x258u);
        c->x[0] = (uint64_t)parent_obj;
        c->x[1] = 1ull;
        t23_call(c, fn258, 0x02ab7a0cull);
#endif
    }
    if ((c->x[0] & 1ull) == 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_unit_fn258(c, unit_obj, 0u, 0x02ab7a24ull);
#else
        uint64_t fn258 = m_ld64(m, m_ldp32(m, unit_obj) + 0x258u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = 0ull;
        t23_call(c, fn258, 0x02ab7a24ull);
#endif
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
            c->sp = orig_sp;
            return;
        }
    }

    {
#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_unit_fn70(c, parent_obj, (uint64_t)sp32,
                           (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, unit + 0x1au),
                           0x02ab7a40ull);
#else
        uint64_t fn70 = m_ld64(m, m_ldp32(m, parent_obj) + 0x70u);
        c->x[0] = (uint64_t)parent_obj;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, unit + 0x1au);
        t23_call(c, fn70, 0x02ab7a40ull);
#endif
    }

    if ((m_ld8(m, unit + 0x1eu) & 1u) != 0u) {
        uint32_t w22 = m_ld32(m, sp32 + 0x00u);
        uint32_t w23 = m_ld32(m, sp32 + 0x04u);
        uint32_t w24 = m_ld32(m, sp32 + 0x08u);
        uint32_t w25 = m_ld32(m, sp32 + 0x10u);
        uint32_t w26 = m_ld32(m, sp32 + 0x14u);
        uint32_t w21 = m_ld32(m, sp32 + 0x18u);
        uint32_t w28 = m_ld32(m, sp32 + 0x20u);
        uint32_t w16 = m_ld32(m, sp32 + 0x24u);
        uint32_t w27 = m_ld32(m, sp32 + 0x28u);

#ifdef __WIIU__
        t23_norm_2cols_ps(c, &w22, &w25, &w28, 0x02ab7a98ull,
                             &w23, &w26, &w16, 0x02ab7afcull);
#else
        t23_norm_col(c, &w22, &w25, &w28, 0x02ab7a98ull);
        t23_norm_col(c, &w23, &w26, &w16, 0x02ab7afcull);
#endif
        t23_norm_col(c, &w24, &w21, &w27, 0x02ab7b60ull);

        m_st32(m, sp32 + 0x00u, w22);
        m_st32(m, sp32 + 0x04u, w23);
        m_st32(m, sp32 + 0x08u, w24);
        m_st32(m, sp32 + 0x10u, w25);
        m_st32(m, sp32 + 0x14u, w26);
        m_st32(m, sp32 + 0x18u, w21);
        m_st32(m, sp32 + 0x20u, w28);
        m_st32(m, sp32 + 0x24u, w16);
        m_st32(m, sp32 + 0x28u, w27);
    }

    {
#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_unit_fn288(c, unit_obj, (uint64_t)sp32, m_ld64(m, 0x042d17a8u), 0x02ab7c20ull);
#else
        uint64_t fn288 = m_ld64(m, m_ldp32(m, unit_obj) + 0x288u);
        c->x[0] = (uint64_t)unit_obj;
        c->x[1] = (uint64_t)sp32;
        c->x[2] = m_ld64(m, 0x042d17a8u);
        t23_call(c, fn288, 0x02ab7c20ull);
#endif
    }

    c->x[0] = (uint64_t)m_ld16(m, unit + 0x1cu);
    c->sp = orig_sp;
}

// ============================================================================
// 2. 0x02ab7c60: gsys::Model::calcMtx (201 insns)
// ============================================================================

ACNH_HOT void hle_game_02ab7c60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t model    = (uint32_t)c->x[0];
    uint32_t flags    = (uint32_t)c->x[1];
    uint32_t anim_mgr = m_ldp32(m, model + 0x50u);
    uint32_t cb       = m_ldp32(m, model + 0x58u);
    bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, (uint64_t)model, 0ull);
    if (inhibit_stagger) {
        acnh_perf_skel_stagger_inhibit_push();
    }

    // Path 1: animMgr == NULL
    if (anim_mgr == 0u) {
        if (cb != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            t23_call_model_cb(c, cb, 8u, model, 0x02ab7d18ull);

            t23_run_model_units(c, model, 0x02ab7d34ull);

            t23_call_model_cb(c, cb, 0x10u, model, 0x02ab7d50ull);
#else
            uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb) + 8u);
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_pre, 0x02ab7d18ull);

            t23_run_model_units(c, model, 0x02ab7d34ull);

            uint64_t fn_post = m_ld64(m, m_ldp32(m, cb) + 0x10u);
            c->x[0] = (uint64_t)cb;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_post, 0x02ab7d50ull);
#endif
        } else {
            t23_run_model_units(c, model, 0x02ab7e24ull);
        }
        m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
        if (inhibit_stagger) {
            acnh_perf_skel_stagger_inhibit_pop();
        }
        return;
    }

    // Path 2: animMgr != NULL && cb != NULL
    if (cb != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        t23_call_model_cb(c, cb, 0u, model, 0x02ab7ca4ull);
#else
        uint64_t fn0 = m_ld64(m, m_ldp32(m, cb));
        c->x[0] = (uint64_t)cb;
        c->x[1] = (uint64_t)model;
        t23_call(c, fn0, 0x02ab7ca4ull);
#endif

        if ((flags & 1u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            t23_call_02abd050(c, 0x02ab7db8ull);
        }
        if ((flags & 2u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            T23_CALL_WEAK(c, hle_game_02abdb20, 0x02abdb20ull, 0x02ab7dc8ull);
        }
        if ((flags & 4u) != 0u) {
            c->x[0] = m_ld64(m, model + 0x50u);
            c->x[1] = (uint64_t)model;
            T23_CALL_WEAK(c, hle_game_02abd760, 0x02abd760ull, 0x02ab7dd8ull);
        }

        uint32_t cb2 = m_ldp32(m, model + 0x58u);
        if (cb2 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            t23_call_model_cb(c, cb2, 8u, model, 0x02ab7cccull);

            t23_run_model_units(c, model, 0x02ab7ce8ull);

            t23_call_model_cb(c, cb2, 0x10u, model, 0x02ab7d50ull);
#else
            uint64_t fn_pre = m_ld64(m, m_ldp32(m, cb2) + 8u);
            c->x[0] = (uint64_t)cb2;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_pre, 0x02ab7cccull);

            t23_run_model_units(c, model, 0x02ab7ce8ull);

            uint64_t fn_post = m_ld64(m, m_ldp32(m, cb2) + 0x10u);
            c->x[0] = (uint64_t)cb2;
            c->x[1] = (uint64_t)model;
            t23_call(c, fn_post, 0x02ab7d50ull);
#endif
        } else {
            t23_run_model_units(c, model, 0x02ab7dfcull);
        }
        m_st8(m, model + 0x280u, (uint8_t)(m_ld8(m, model + 0x280u) & 0xfeu));
        if (inhibit_stagger) {
            acnh_perf_skel_stagger_inhibit_pop();
        }
        return;
    }

    // Path 3: animMgr != NULL && cb == NULL (leaves bit 0 of [model+0x280] intact!)
    uint32_t count = m_ld32(m, model + 0x40u);
    if (count != 0u) {
        uint32_t arr       = m_ldp32(m, model + 0x48u);
        uint32_t guard_va  = m_ldp32(m, 0x042e8440u);
        uint32_t rtti_va   = m_ldp32(m, 0x042e8448u);
        uint64_t rtti_vtbl = m_ld64(m, 0x042e8450u) + 0x10ull;

        if ((flags & 1u) == 0u) {
            for (uint32_t i = 0u; i < count; i++) {
                uint32_t unit = m_ldp32(m, arr + (i << 3));
                uint32_t obj  = m_ldp32(m, unit);
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02ab7e60ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02ab7e70ull);
                    }
                }
                if (obj != 0u) {
                    uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj));
#ifndef GAME_HOT_HLE_STANDALONE
                    if (__builtin_expect(rtti_fn != 0x02ad9910ull, 0)) {
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)rtti_va;
                        t23_call(c, rtti_fn, 0x02ab7ea0ull);
                    }
#else
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = (uint64_t)rtti_va;
                    t23_call(c, rtti_fn, 0x02ab7ea0ull);
#endif
                }
                c->x[0] = (uint64_t)model;
                c->x[1] = (uint64_t)unit;
                t23_call_02ab7990(c, 0x02ab7eacull);
            }
        } else {
            for (uint32_t i = 0u; i < count; i++) {
                uint32_t unit = m_ldp32(m, arr + (i << 3));
                uint32_t obj  = m_ldp32(m, unit);
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02ab7ec4ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02ab7ed4ull);
                    }
                }
                if (obj != 0u) {
                    uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj));
#ifndef GAME_HOT_HLE_STANDALONE
                    uint64_t rtti_res;
                    if (__builtin_expect(rtti_fn == 0x02ad9910ull, 1)) {
                        rtti_res = 1ull;
                    } else if (rtti_fn == 0x02b31a50ull &&
                               (m_ld8(m, m_ldp32(m, 0x042e7030u)) & 1u) != 0u &&
                               (uint64_t)rtti_va != m_ld64(m, 0x042e7038u)) {
                        rtti_res = 0ull;
                    } else if (rtti_fn == 0x02adb210ull &&
                               ((m_ld8(m, m_ldp32(m, 0x0431a9a8u)) &
                                 m_ld8(m, m_ldp32(m, 0x042e7030u))) & 1u) != 0u &&
                               (uint64_t)rtti_va != m_ld64(m, 0x0431a9b0u) &&
                               (uint64_t)rtti_va != m_ld64(m, 0x042e7038u)) {
                        rtti_res = 0ull;
                    } else {
                        c->x[0] = (uint64_t)obj;
                        c->x[1] = (uint64_t)rtti_va;
                        t23_call(c, rtti_fn, 0x02ab7f04ull);
                        rtti_res = c->x[0];
                    }
                    if ((rtti_res & 1ull) != 0ull) {
#else
                    c->x[0] = (uint64_t)obj;
                    c->x[1] = (uint64_t)rtti_va;
                    t23_call(c, rtti_fn, 0x02ab7f04ull);
                    if ((c->x[0] & 1ull) != 0ull) {
#endif
                        uint32_t am     = m_ldp32(m, model + 0x50u);
                        uint32_t idx    = (uint32_t)m_ld16(m, unit + 0x1cu);
                        uint32_t am_arr = m_ldp32(m, am + 0x10u);
                        uint32_t am_cap = m_ld32(m, am + 8u);
                        uint32_t ent    = (am_cap > idx) ? (am_arr + idx * 0x18u) : am_arr;
                        if (m_ld16(m, ent + 0x10u) != 0u) {
                            c->x[0] = (uint64_t)am;
                            c->x[1] = (uint64_t)idx;
                            c->x[2] = (uint64_t)obj;
                            T23_CALL_WEAK(c, hle_game_02abd160, 0x02abd160ull, 0x02ab7f34ull);
                        }
                    }
                }
                c->x[0] = (uint64_t)model;
                c->x[1] = (uint64_t)unit;
                t23_call_02ab7990(c, 0x02ab7f40ull);
            }
        }
    }

    if ((flags & 2u) != 0u) {
        c->x[0] = m_ld64(m, model + 0x50u);
        c->x[1] = (uint64_t)model;
        T23_CALL_WEAK(c, hle_game_02abdb20, 0x02abdb20ull, 0x02ab7f5cull);
    }
    if ((flags & 4u) != 0u) {
        c->x[0] = m_ld64(m, model + 0x50u);
        c->x[1] = (uint64_t)model;
        T23_CALL_WEAK(c, hle_game_02abd760, 0x02abd760ull, c->x[30]);
    }
    if (inhibit_stagger) {
        acnh_perf_skel_stagger_inhibit_pop();
    }
}

// ============================================================================
// 3. 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep (248 insns)
//    Wave Q6: Safe Stage-0 2-way SMP — Core 2 (or Core 0 fallback) runs EffectMgr
//             (0x02b51fe0 + 0x02b52450) concurrently with Core 1 Renderer::calc
//             (0x02a2a7f0) + drs, and JOINS STRICTLY BEFORE ModelMgr::calcActiveScenes_
//             (0x02ad0b70)! Zero races on [layer+0x92] or obj_db8+0x4f8!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T23Stage0FxJob {
    uint32_t p_db8;
    uint32_t obj_db8;
    uint32_t fx_a1;
    uint32_t fx_a2;
} T23Stage0FxJob;

static T23Stage0FxJob s_t23_stage0_fx_job;

static void t23_stage0_fx_worker(Cpu *cw, uint64_t arg0, uint64_t arg1) {
    (void)arg0;
    (void)arg1;
    uint8_t *m = cw->mem;
    cw->x[0] = (uint64_t)s_t23_stage0_fx_job.obj_db8;
    cw->x[1] = (uint64_t)s_t23_stage0_fx_job.fx_a1;
    cw->x[2] = (uint64_t)s_t23_stage0_fx_job.fx_a2;
    T23_CALL_WEAK(cw, hle_game_02b51fe0, 0x02b51fe0ull, 0x02b4e958ull);

    // Wave Q13: Use hle_game_02b52450_core0 so [g_ent + 0x53c + core*2] and tick accumulators
    // write exact Main/Core-0 slot 0 even when offloaded to Wii U Core 2!
    cw->x[0] = m_ld64(m, s_t23_stage0_fx_job.p_db8);
    T23_CALL_WEAK(cw, hle_game_02b52450_core0, 0x02b52450ull, 0x02b4e960ull);
}

static inline int t23_02b48ea0_is_empty_noop(const uint8_t *m, uint32_t p_f48) {
    if (m_ld64(m, p_f48 + 0x878u) != 0ull || m_ld64(m, p_f48 + 0x880u) != 0ull) {
        return 0;
    }
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042e8aa0u));
    if (mgr == 0u) return 0;
    int32_t  n12 = (int32_t)m_ld32(m, mgr + 0x10u);
    uint64_t cur = m_ld64(m, p_f48 + 8u);
    if (n12 >= 1) {
        uint32_t arr = m_ldp32(m, mgr + 0x18u);
        int found = 0;
        for (int32_t i = 0; i < n12; i++) {
            if (m_ld64(m, arr + ((uint32_t)i << 3)) == cur) {
                found = 1;
                break;
            }
        }
        if (!found) return 0;
    } else if (cur != 0ull) {
        return 0;
    }
    uint32_t p790 = m_ldp32(m, m_ldp32(m, 0x0431a790u));
    if (p790 != 0u) {
        uint32_t fl798 = m_ldp32(m, 0x0431a798u);
        if (m_ld64(m, p790 + 0x18u) != 0ull &&
            (fl798 == 0u || (m_ld8(m, fl798) & 1u) == 0u)) {
            return 0;
        }
    }
    return 1;
}
#endif

ACNH_HOT void hle_game_02b4e5c0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O (Cut O3d / Cross-TU Hook): Always join Eng 4's Core-2 AAL co-offload
    // (0x0265dd50 + 0x02c4f800) strictly before Stage 0 ModelScene::invokeCalcFrame!
    t51_join_c2_aal_if_pending();
    // Wave Q9-3B defensive join: guarantee MainScene::calc deferred Window A (#19+#20)
    // on AcnhMsC2 has completed strictly before Stage 0 (idempotent with Eng 2 hook!).
    t28_mainscene_c2_join_if_pending();
#endif
    uint8_t *m      = c->mem;
    uint32_t scene  = (uint32_t)c->x[0];
    uint64_t orig_sp = c->sp;
    uint32_t sp32   = (uint32_t)(orig_sp - 0x90ull);
    c->sp = (uint64_t)sp32;

    uint32_t p_prof = m_ldp32(m, 0x0431a6e8u);
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;

    t23_prof_begin(c, m_ldp32(m, p_prof), sp32, str_vt, 0x039d3639ull, 0x02b4e61cull);

    uint32_t renderer = m_ldp32(m, m_ldp32(m, 0x042e8158u));
    uint32_t p_f48    = m_ldp32(m, m_ldp32(m, 0x0431af48u));
    if (p_f48 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(!t23_02b48ea0_is_empty_noop(m, p_f48), 0))
#endif
        {
            c->x[0] = (uint64_t)p_f48;
            c->x[1] = (uint64_t)m_ld8(m, scene + 0x4b8u);
            T23_CALL_WEAK(c, hle_game_02b48ea0, 0x02b48ea0ull, 0x02b4e640ull);
        }
    }

    if ((m_ld8(m, scene + 0x46cu) & 4u) != 0u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x0431a230u));
        T23_CALL_WEAK(c, hle_game_02a43d50, 0x02a43d50ull, 0x02b4e658ull);
    }

    float    s8  = m_ldf32(m, scene + 0x4c8u);
    float    s9  = m_ldf32(m, scene + 0x4ccu);
    uint32_t w24 = m_ld32(m, scene + 0x470u);
    uint32_t w23 = (w24 >> 9) & 1u;
    uint32_t drs = m_ldp32(m, m_ldp32(m, 0x042e8a88u));

    if (drs != 0u) {
        t23_inline_02a20f60(m, drs);
        m_st8(m, drs + 0x388u, (uint8_t)(m_ld8(m, scene + 0x474u) & 1u));
        if (m_ld8(m, drs + 0x10u) != 0u || m_ld8(m, drs + 0x11u) != 0u) {
            float   s10  = 1.0f;
            int32_t mode = (int32_t)m_ld32(m, drs + 0x618u);
            if (mode <= 1) {
                s10 = m_ldf32(m, drs + 0x1cu);
            }
            uint32_t w9 = ((((uint32_t)mode | 1u) != 3u) ? 1u : 0u);
            w23 = ((w9 | ((w24 & 0x200u) >> 9)) != 0u) ? 1u : 0u;
            if (s10 < 1.0f) {
                c->x[0] = m_ld64(m, m_ldp32(m, 0x0430dda0u));
                T23_CALL_WEAK(c, hle_game_029ca8a0, 0x029ca8a0ull, 0x02b4e6e8ull);
            }
            s8 = s8 * s10;
            s9 = s9 * s10;
            w24 = m_ld32(m, scene + 0x470u);
            if ((w24 & 0x100u) == 0u) {
                // 0x02b3c880 is a pure `ret` stub
                w24 = m_ld32(m, scene + 0x470u) | 0x10000u;
                m_st32(m, scene + 0x470u, w24);
            }
        } else {
            w24 = m_ld32(m, scene + 0x470u);
            if ((w24 & 0x10000u) != 0u) {
                m_st32(m, scene + 0x470u, w24 & ~0x10000u);
                // 0x02b3c880 is a pure `ret` stub
                w24 = m_ld32(m, scene + 0x470u);
            }
        }
    }

    int32_t  num_views = (int32_t)m_ld32(m, renderer + 0x10u);
    uint32_t w8_flag   = w23 & (((w24 & 0x100u) == 0u) ? 1u : 0u);
    if (num_views >= 1) {
        uint32_t r_views = m_ldp32(m, renderer + 0x18u);
        int64_t i = 0;
        do {
            uint32_t res_ptr = (i < 8) ? (scene + 0x3a8u + (uint32_t)(i << 3)) : (scene + 0x3a8u);
            uint32_t v_off   = ((uint64_t)i < (uint64_t)(uint32_t)num_views) ? (uint32_t)(i << 3) : 0u;
            float    f0      = s8 * (float)(int32_t)m_ld32(m, res_ptr);
            float    f1      = s9 * (float)(int32_t)m_ld32(m, res_ptr + 4u);
            uint32_t view    = m_ldp32(m, r_views + v_off);
            m_st32(m, view + 0x710u, m_ld32(m, view + 0x710u) | 0x200u);
            m_stf32(m, view + 0x6bcu, f1);
            m_stf32(m, view + 0x6b8u, f0);
            num_views = (int32_t)m_ld32(m, renderer + 0x10u);
            i++;
        } while (i < (int64_t)num_views);
    }

    uint32_t w468 = m_ld32(m, scene + 0x468u);
    uint32_t w474 = m_ld32(m, scene + 0x474u);
    uint8_t  b4b8 = m_ld8(m, scene + 0x4b8u);
    uint32_t w46c = m_ld32(m, scene + 0x46cu);
    uint32_t w1   = ((w468 >> 4) & 1u)
                  | ((w468 >> 6) & 2u)
                  | ((w468 >> 3) & 4u)
                  | (w8_flag ? 8u : 0u)
                  | ((w474 & 1u) << 4)
                  | (b4b8 != 0u ? 0x20u : 0u)
                  | ((w46c & 4u) != 0u ? 0x40u : 0u)
                  | ((w46c & 0x400u) != 0u ? 0x80u : 0u);
    uint32_t p_aa0 = m_ldp32(m, 0x042e8aa0u);
    c->x[0] = m_ld64(m, p_aa0);
    c->x[1] = (uint64_t)w1;
    T23_CALL_WEAK(c, hle_game_02ad0630, 0x02ad0630ull, 0x02b4e800ull);

    t23_prof_begin(c, m_ldp32(m, p_prof), sp32, str_vt, 0x0392c657ull, 0x02b4e820ull);

    uint32_t r190 = m_ld32(m, renderer + 0x190u);
    r190 = ((m_ld32(m, scene + 0x470u) & 2u) != 0u) ? (r190 | 2u) : (r190 & ~2u);
    m_st32(m, renderer + 0x190u, r190);

    uint32_t p_db8   = m_ldp32(m, 0x042e7db8u);
    uint32_t obj_db8 = m_ldp32(m, p_db8);
    uint32_t obj_aa0 = m_ldp32(m, p_aa0);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q13 + Wave W (W-C2 Rank #4b): Stage-0 EffectMgr (0x02b51fe0 + hle_game_02b52450_core0)
    // offload on steady-state dense Island (!cam_cut): prefers Core 2 when !t23_audren_busy_or_near(),
    // and falls back to GX2-idle Core 0 (fx_core = 1u -> t12_c0_mainscene_join()) when Core 2 is
    // audren-busy or busy/unavailable and !t23_gx2_replaying() (exact t28_world_hot.c guard!).
    // Overlaps 0x02a2a7f0 (Renderer::calc) + DRS RTTI loop on Core 1, and joins strictly BEFORE
    // 0x02ad0b70 (which inlines 0x02b53b50 reading [g_mgr+0x398] and clearing g_mgr+0x4f8..0x18f8!).
    // Disassembly verified: 0x02b51fe0 reads zero sead::CoreId and its mutexes/NVN ops are 100% disjoint
    // from 0x02a2a7f0 + DRS; hle_game_02b52450_core0 writes exact Core-0/Main slot 0!
    uint32_t fx_core = 0u;
    if (obj_db8 != 0u &&
        acnh_perf_dense_island_active() &&
        !acnh_perf_is_cam_cut_cooldown()) {
        uint32_t w484 = m_ld32(m, scene + 0x484u);
        s_t23_stage0_fx_job.p_db8   = p_db8;
        s_t23_stage0_fx_job.obj_db8 = obj_db8;
        s_t23_stage0_fx_job.fx_a1   = (w484 == 2u) ? 2u : ((w484 == 1u) ? 1u : 0u);
        s_t23_stage0_fx_job.fx_a2   = (m_ld32(m, scene + 0x46cu) >> 3) & 1u;
        if (!t23_audren_busy_or_near() &&
            t12_c2_mainscene_submit_bg(t23_stage0_fx_worker, (uint64_t)p_db8, (uint64_t)obj_db8)) {
            fx_core = 2u;
        } else if (!t23_gx2_replaying() &&
                   t12_c0_mainscene_submit_bg(t23_stage0_fx_worker, (uint64_t)p_db8, (uint64_t)obj_db8)) {
            fx_core = 1u;
        }
    }
#endif

    c->x[0] = (uint64_t)renderer;
    c->x[1] = (uint64_t)((m_ld32(m, scene + 0x46cu) >> 2) & 1u);
    T23_CALL_WEAK(c, hle_game_02a2a7f0, 0x02a2a7f0ull, 0x02b4e84cull);

    t23_prof_end(c, m_ldp32(m, p_prof), 0x02b4e854ull);

    if (drs != 0u) {
        int32_t nv = (int32_t)m_ld32(m, renderer + 0x10u);
        if (nv >= 1) {
            uint32_t guard_va  = m_ldp32(m, 0x04319c68u);
            uint64_t rtti_vtbl = m_ld64(m, 0x043194c8u) + 0x10ull;
            uint32_t rtti_va   = m_ldp32(m, 0x04319c70u);
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect((m_ld8(m, guard_va) & 1u) == 0u, 0)) {
                c->x[0] = (uint64_t)guard_va;
                t23_call(c, 0x0320e3e0ull, 0x02b4e8bcull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, rtti_va, rtti_vtbl);
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3f0ull, 0x02b4e8d0ull);
                }
            }
#endif
            int64_t i = 0;
            do {
                uint32_t v_off = ((uint64_t)i < (uint64_t)(uint32_t)nv) ? (uint32_t)(i << 3) : 0u;
                uint32_t obj24 = m_ldp32(m, m_ldp32(m, renderer + 0x18u) + v_off) + 0x10u;
#ifdef GAME_HOT_HLE_STANDALONE
                if ((m_ld8(m, guard_va) & 1u) == 0u) {
                    c->x[0] = (uint64_t)guard_va;
                    t23_call(c, 0x0320e3e0ull, 0x02b4e8bcull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, rtti_va, rtti_vtbl);
                        c->x[0] = (uint64_t)guard_va;
                        t23_call(c, 0x0320e3f0ull, 0x02b4e8d0ull);
                    }
                }
#endif
                uint64_t rtti_fn = m_ld64(m, m_ldp32(m, obj24));
                c->x[0] = (uint64_t)obj24;
                c->x[1] = (uint64_t)rtti_va;
                t23_call(c, rtti_fn, 0x02b4e904ull);
                if (i == 0) {
                    m_st64(m, drs + 0x5d8u, (c->x[0] & 1ull) ? (uint64_t)obj24 : 0ull);
                }
                nv = (int32_t)m_ld32(m, renderer + 0x10u);
                i++;
            } while (i < (int64_t)nv);
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (fx_core == 2u) {
        t12_c2_mainscene_join();
    } else if (fx_core == 1u) {
        t12_c0_mainscene_join();
    } else
#endif
    {
        obj_db8 = m_ldp32(m, p_db8);
        if (obj_db8 != 0u) {
            uint32_t w484 = m_ld32(m, scene + 0x484u);
            uint32_t a1   = (w484 == 2u) ? 2u : ((w484 == 1u) ? 1u : 0u);
            uint32_t a2   = (m_ld32(m, scene + 0x46cu) >> 3) & 1u;
            c->x[0] = (uint64_t)obj_db8;
            c->x[1] = (uint64_t)a1;
            c->x[2] = (uint64_t)a2;
            T23_CALL_WEAK(c, hle_game_02b51fe0, 0x02b51fe0ull, 0x02b4e958ull);

            c->x[0] = m_ld64(m, p_db8);
            T23_CALL_WEAK(c, hle_game_02b52450, 0x02b52450ull, 0x02b4e960ull);
        }
    }

    obj_aa0 = m_ldp32(m, p_aa0);
    if (obj_aa0 != 0u) {
        c->x[0] = (uint64_t)obj_aa0;
        v_set_f32_zero_hi(c, 0u, m_ldf32(m, scene + 0x4d0u));
        T23_CALL_WEAK(c, hle_game_02ad0b70, 0x02ad0b70ull, 0x02b4e970ull);
    }

    t23_prof_end(c, m_ldp32(m, p_prof), 0x02b4e978ull);
    c->sp = orig_sp;
}

// ============================================================================
// 4. 0x02af2670: gsys::ModelScene::drawModelMaterialPrep (224 insns)
// ============================================================================

ACNH_HOT void hle_game_02af2670(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t scene    = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint32_t view_idx = (uint32_t)c->x[2];

    uint32_t arr  = m_ldp32(m, scene + 0x110u);
    uint32_t cap  = m_ld32(m, scene + 0x108u);
    uint32_t view = (cap > view_idx)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)view_idx * 0x430LL)
        : arr;
    if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    uint32_t x24 = m_ldp32(m, scene + 0x3468u);
    uint32_t x23 = scene + 0x3220u;

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    T23_CALL_WEAK(c, hle_game_02adf330, 0x02adf330ull, 0x02af26c8ull);

    uint32_t w26 = m_ld32(m, scene + 0x55e0u);
    t23_cb55d8(c, scene, ctx, view, 0x50u, 0u, 0x02af2708ull);

    if ((w26 & 0x20u) != 0u) {
        uint32_t vid     = (uint32_t)m_ld8(m, view + 8u);
        uint32_t x24_arr = m_ldp32(m, x24 + 0x10u);
        uint32_t x24_cap = m_ld32(m, x24 + 8u);
        uint32_t ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;
        uint32_t x3_arg  = ((m_ld32(m, ent + 8u) & 1u) != 0u) ? (ent + 0x940u) : 0u;
        uint32_t x25     = scene + 0x2c48u;

        c->x[0] = (uint64_t)x25;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x3_arg;
        t23_call(c, 0x02b215c0ull, 0x02af2754ull);

        t23_cb55d8(c, scene, ctx, view, 0x50u, 2u, 0x02af278cull);

        c->x[0] = (uint64_t)x25;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b21650ull, 0x02af279cull);

        uint32_t x25_2 = scene + 0x2f30u;
        vid     = (uint32_t)m_ld8(m, view + 8u);
        x24_arr = m_ldp32(m, x24 + 0x10u);
        x24_cap = m_ld32(m, x24 + 8u);
        ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;

        c->x[0] = (uint64_t)x25_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)(ent + 0xfa0u);
        t23_call(c, 0x02b19280ull, 0x02af27d4ull);

        vid     = (uint32_t)m_ld8(m, view + 8u);
        x24_arr = m_ldp32(m, x24 + 0x10u);
        x24_cap = m_ld32(m, x24 + 8u);
        ent     = (x24_cap > vid) ? (x24_arr + vid * 0x2558u) : x24_arr;

        c->x[0] = (uint64_t)x25_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)(ent + 0x780u);
        c->x[4] = (uint64_t)(ent + 0xfa0u);
        t23_call(c, 0x02b19310ull, 0x02af2804ull);
    }

    if (m_ld32(m, m_ldp32(m, scene + 0x118u) + 0x11e0u) == 1u) {
        c->x[0] = (uint64_t)scene;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view_idx;
        T23_CALL_WEAK(c, hle_game_02af2580, 0x02af2580ull, 0x02af2824ull);
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)x24;
    c->x[3] = 7ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02af2844ull);

    m_st64(m, sp32 + 8u, t23_inline_02b009d0(m, x23, (uint32_t)m_ld8(m, view + 8u)));

    c->x[0] = (uint64_t)scene;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = (uint64_t)(sp32 + 8u);
    t23_call(c, 0x02af29f0ull, 0x02af2868ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)x24;
    c->x[3] = 9ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02af2888ull);

    uint32_t obj4f30 = m_ldp32(m, scene + 0x4f30u);
    if (obj4f30 != 0u) {
        c->x[0] = (uint64_t)obj4f30;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b0a4b0ull, 0x02af289cull);
    }

    uint32_t vid2  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t arr2  = m_ldp32(m, scene + 0x110u);
    uint32_t cap2  = m_ld32(m, scene + 0x108u);
    uint32_t v24   = (cap2 > vid2) ? (arr2 + vid2 * 0x430u) : arr2;
    if ((m_ld8(m, v24 + 0x3c8u) & 8u) != 0u) {
        c->x[0] = (uint64_t)(scene + 0x15f8u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)v24;
        c->x[3] = 1ull;
        t23_call(c, 0x02b26d20ull, 0x02af28d8ull);

        uint32_t x25_3 = scene + 0x46f8u;
        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1dba0ull, 0x02af28ecull);

        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1dc80ull, 0x02af28f8ull);

        c->x[0] = (uint64_t)x25_3;
        c->x[1] = (uint64_t)v24;
        t23_call(c, 0x02b1eb80ull, 0x02af2904ull);

        c->x[0] = (uint64_t)(scene + 0x2f30u);
        c->x[1] = (uint64_t)m_ld8(m, v24 + 8u);
        t23_call(c, 0x02b19c30ull, 0x02af2914ull);

        m_st8(m, v24 + 0x3c8u, (uint8_t)(m_ld8(m, v24 + 0x3c8u) & 0xf7u));
    }

    c->x[0] = (uint64_t)x23;
    c->x[1] = (uint64_t)view;
    T23_DIRECT_CALL(c, hle_game_02afffa0, 0x02afffa0ull, 0x02af292cull);

    uint32_t x23_2 = scene + 0x2c48u;
    c->x[0] = (uint64_t)x23_2;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02b21a40ull, 0x02af2944ull);

    if ((w26 & 0x20u) != 0u) {
        uint64_t x3_mat = m_ld64(m, m_ldp32(m, view + 0x318u) + 0x20u) + 8ull;
        c->x[0] = (uint64_t)x23_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = x3_mat;
        t23_call(c, 0x02b216c0ull, 0x02af2964ull);

        c->x[0] = (uint64_t)x23_2;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = m_ld64(m, sp32 + 8u);
        t23_call(c, 0x02b21740ull, 0x02af2978ull);

        c->x[0] = (uint64_t)(scene + 0x2f30u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b19240ull, 0x02af298cull);
    }

    t23_cb55d8(c, scene, ctx, view, 0x50u, 3u, 0x02af29c4ull);

    c->x[0] = m_ld64(m, scene + 0x3468u);
    c->x[1] = (uint64_t)view_idx;
    c->x[2] = (uint64_t)(uint32_t)(-0x1802);
    t23_call(c, 0x02b47050ull, 0x02af29d4ull);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M: CPU-side 8-MRT ColorCorrection UBO/param-hash mirror (M3.6).
    // Right after 0x02af2670, 0x02b00510 invokes cold 0x029f1930(cc, draw_ctx), which returns
    // immediately in 3 insns when (*(u32*)(cc + 0x23f8) & 6u) == 0u, preserving the persistent
    // 3D LUT texture untouched. Skip 7/8 unchanged frames (instant refresh on any param delta,
    // 4-frame warmup on new cc/gap, cadence-8 safety refresh, disabled if gx2_clut_is_aliased!).
    if (view_idx == 0u && !gx2_clut_is_aliased()) {
        uint32_t cc = m_ldp32(m, scene + 0x2ef0u);
        uint64_t hi = (g_guest_arena_size != 0u) ? (GUEST_LO + (uint64_t)g_guest_arena_size) : 0x40000000ull;
        if ((uint64_t)cc >= GUEST_LO && (uint64_t)cc + 0x2400ull <= hi &&
            m_ld8(m, cc + 0x218u) != 0u) {
            static uint32_t s_cc_last_ptr     = 0u;
            static uint32_t s_cc_last_heap_ep = 0u;
            static uint64_t s_cc_last_hash    = 0ull;
            static uint32_t s_cc_last_frame   = 0xffffffffu;
            static uint32_t s_cc_last_drawn   = 0u;
            static uint32_t s_cc_warmup       = 4u;
            static uint32_t s_cc_saved_bit2   = 0u;

            uint32_t cur_heap_ep = rt_heap_destroy_epoch();
            uint32_t frame = m_ld32(m, scene + 0x57b0u);
            if (frame != s_cc_last_frame || cur_heap_ep != s_cc_last_heap_ep) {
                // Fast FNV-1a 64-bit hash over [cc + 0x218 .. cc + 0x23f8) (8,672 B = 1,084 qwords)
                uint64_t h = 0xcbf29ce484222325ull;
                const uint8_t *p = m + cc + 0x218u;
                for (uint32_t o = 0u; o < (0x23f8u - 0x218u); o += 8u) {
                    h ^= le_ld64(p + o);
                    h *= 0x100000001b3ull;
                }
                if (cc != s_cc_last_ptr || cur_heap_ep != s_cc_last_heap_ep ||
                    frame < s_cc_last_frame || frame > s_cc_last_frame + 2u) {
                    s_cc_last_ptr     = cc;
                    s_cc_last_heap_ep = cur_heap_ep;
                    s_cc_last_hash    = h;
                    s_cc_last_drawn   = frame;
                    s_cc_warmup       = 4u;
                    s_cc_saved_bit2   = 0u;
                } else if (s_cc_warmup > 0u) {
                    s_cc_warmup--;
                    s_cc_last_hash  = h;
                    s_cc_last_drawn = frame;
                } else if (h != s_cc_last_hash || (frame - s_cc_last_drawn) >= 8u) {
                    uint32_t fl = m_ld32(m, cc + 0x23f8u);
                    m_st32(m, cc + 0x23f8u, fl | 2u | s_cc_saved_bit2);
                    s_cc_saved_bit2 = 0u;
                    s_cc_last_hash  = h;
                    s_cc_last_drawn = frame;
                } else {
                    uint32_t fl = m_ld32(m, cc + 0x23f8u);
                    s_cc_saved_bit2 |= (fl & 4u);
                    m_st32(m, cc + 0x23f8u, fl & ~6u);
                }
                s_cc_last_frame = frame;
            }
        }
    }
#endif

    c->sp = orig_sp;
}

// ============================================================================
// 5. 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep (496 insns)
// ============================================================================

ACNH_HOT void hle_game_02aef0e0(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t scene  = (uint32_t)c->x[0];
    float    in_dt  = v_get_f32(c, 0u);
    uint32_t x26    = scene + 0x4eb8u;
    uint32_t x20    = scene + 0x55e4u;
    uint32_t w9     = m_ld32(m, x20);

    if ((w9 & 0x40u) != 0u) {
        m_st8(m, scene + 0x55fcu, (uint8_t)(1u - (uint32_t)m_ld8(m, scene + 0x55fcu)));
    }

    uint32_t frame_cnt = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x04319b70u)) + 0xcu);
    m_st32(m, scene + 0x57b0u, frame_cnt);

    uint32_t w8 = m_ld32(m, x26 + 0x728u);
    float    s1 = ((w9 & 0x20u) == 0u && (w8 & 1u) != 0u) ? 0.0f : m_ldf32(m, scene + 0x5600u);
    float    dt = s1 * in_dt;
    w8 = ((w8 & 2u) != 0u) ? (w8 | 4u) : (w8 & ~4u);
    m_st32(m, x26 + 0x728u, w8);
    m_stf32(m, x26 + 0x74cu, dt);

    uint32_t cb0 = m_ldp32(m, scene + 0x55d8u);
    if (cb0 != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, cb0) + 0x28u);
        c->x[0] = (uint64_t)cb0;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)scene;
        t23_call(c, fn, 0x02aef19cull);
    }

    uint32_t p118 = m_ldp32(m, scene + 0x118u);
    uint32_t a1   = (m_ld8(m, p118 + 0x5b0u) != 0u)
                  ? 1u
                  : ((m_ld8(m, p118 + 0x6f0u) != 0u) ? 1u : 0u);
    t23_inline_02b1ac00(m, m_ldp32(m, scene + 0x5618u), a1);

    c->x[0] = (uint64_t)(scene + 0x130u);
    t23_call(c, 0x02b13230ull, 0x02aef1ccull);

    float dt_s = m_ldf32(m, x26 + 0x74cu);
    static const uint32_t k_timer_offs[4] = { 0x8d8u, 0x8e0u, 0x8e8u, 0x8f0u };
    for (uint32_t t = 0u; t < 4u; t++) {
        uint32_t toff   = k_timer_offs[t];
        float    v      = dt_s + m_ldf32(m, x26 + toff + 4u);
        float    period = m_ldf32(m, x26 + toff);
        m_stf32(m, x26 + toff + 4u, v);
        if (period <= v) {
            do {
                v = v - period;
            } while (period <= v);
            m_stf32(m, x26 + toff + 4u, v);
        }
    }

    m_stf32(m, scene + 0x51d8u, dt_s);
    m_stf32(m, scene + 0x1a30u, dt_s);
    m_stf32(m, scene + 0x31f8u, dt_s);

    uint32_t w8_20  = m_ld32(m, x20);
    uint64_t x2_arg = m_ld64(m, scene + 0x5708u);
    if (x2_arg != 0ull) {
        if ((m_ld8(m, (uint32_t)x2_arg + 0x1cu) & 1u) == 0u ||
            m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x1320u) == 0u) {
            x2_arg = 0ull;
        } else {
            uint32_t p4f30 = m_ldp32(m, scene + 0x4f30u);
            if (p4f30 != 0u && (m_ld8(m, p4f30 + 0x11u) & 1u) != 0u) {
                x2_arg = 0ull;
            }
        }
    }
    c->x[0] = (uint64_t)(scene + 0x3220u);
    c->x[1] = (uint64_t)((w8_20 >> 3) & 1u);
    c->x[2] = x2_arg;
    t23_call(c, 0x02afe9a0ull, 0x02aef2c8ull);

    uint32_t obj46f8 = scene + 0x46f8u;
    c->x[0] = (uint64_t)obj46f8;
    c->x[1] = (uint64_t)m_ld8(m, x26 + 0x744u);
    t23_call(c, 0x02b1ccd0ull, 0x02aef2dcull);

    uint32_t p4f38 = m_ldp32(m, scene + 0x4f38u);
    if (p4f38 != 0u) {
        t23_inline_02b27be0(m, p4f38);
    }

    uint32_t p5608 = m_ldp32(m, scene + 0x5608u);
    if (p5608 != 0u && m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x4b0u) != 0u) {
        c->x[0] = (uint64_t)p5608;
        t23_call(c, 0x02b49a60ull, 0x02aef300ull);
    }

    uint32_t w2_v = (m_ldp32(m, scene + 0x5610u) != 0u &&
                     m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x6b0u) != 0u) ? 1u : 0u;
    {
        uint64_t vfn = m_ld64(m, m_ldp32(m, scene) + 0x1c8u);
        c->x[0] = (uint64_t)scene;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)w2_v;
        t23_call(c, vfn, 0x02aef334ull);
    }

    c->x[0] = m_ld64(m, scene + 0x4f40u);
    t23_call_02ab8640(c, 0x02aef33cull);

    c->x[0] = m_ld64(m, scene + 0x5620u);
    t23_call(c, 0x02b420b0ull, 0x02aef344ull);

    m_st32(m, x26 + 0x728u, m_ld32(m, x26 + 0x728u) & ~0x100u);

    uint32_t w734    = m_ld32(m, x26 + 0x734u);
    uint32_t obj4d98 = scene + 0x4d98u;
    m_st32(m, x26 + 0x73cu, 0u);
    m_st8(m, x26 + 0x745u, 0xffu);
    t23_inline_02af9a70(m, obj4d98, ((w734 & 0x1000u) == 0u) ? 1u : 0u);

    uint32_t w27 = m_ld32(m, scene + 0x108u);
    if (w27 != 0u) {
        uint64_t x21_def   = m_ld64(m, 0x0431a0c0u);
        uint32_t view      = m_ldp32(m, scene + 0x110u);
        uint32_t obj15f8   = scene + 0x15f8u;
        int32_t  best_prio = 0x7fffffff;

        for (uint32_t rem = w27; rem != 0u; rem--, view += 0x430u) {
            uint32_t vid     = (uint32_t)m_ld8(m, view + 8u);
            uint32_t arr3480 = m_ldp32(m, scene + 0x3480u);
            uint32_t cap3478 = m_ld32(m, scene + 0x3478u);
            uint32_t ent3480 = (cap3478 > vid) ? (arr3480 + vid * 0x250u) : arr3480;

            c->x[0] = (uint64_t)view;
            c->x[1] = (m_ld8(m, ent3480 + 0x248u) != 1u) ? 1ull : 0ull;
            c->x[2] = (uint64_t)((m_ld32(m, x26 + 0x728u) >> 13) & 1u);
            c->x[3] = (uint64_t)m_ld8(m, x26 + 0x744u);
            t23_call(c, 0x02b08b10ull, 0x02aef3d4ull);

            if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
                continue;
            }

            uint32_t vid1 = (uint32_t)m_ld8(m, view + 8u);
            m_st32(m, x26 + 0x73cu, m_ld32(m, x26 + 0x73cu) | (1u << (vid1 & 31u)));

            uint32_t cam = m_ldp32(m, view + 0x3d0u);
            int32_t  prio = ((m_ld8(m, cam + 0xd49u) & 1u) != 0u)
                ? (int32_t)0x80000000u
                : (int32_t)m_ld32(m, cam + 0x94u);
            if (prio < best_prio) {
                m_st8(m, x26 + 0x745u, m_ld8(m, view + 8u));
                best_prio = prio;
            }

            static const uint64_t k_pass_lrs[3] = {
                0x02aef478ull, 0x02aef4c8ull, 0x02aef518ull
            };
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q11 Cut #9b: Hoist loop-invariant camera/projection pointers across passes 0..2
            // and direct-call hle_game_02ade860 (strong def in t40_render_jq.c)!
            uint64_t r050 = t23_inline_02a25050(m, cam);
            uint64_t r090 = t23_inline_02a25090(m, cam);
            uint64_t r3;
            if ((m_ld8(m, x26 + 0x735u) & 8u) != 0u) {
                uint64_t f78 = m_ld64(m, cam + 0x78u);
                r3 = (f78 != 0ull) ? f78 : x21_def;
            } else {
                r3 = r050;
            }
            for (uint32_t pass = 0u; pass < 3u; pass++) {
                c->x[0] = (uint64_t)view;
                c->x[1] = (uint64_t)pass;
                c->x[2] = r050 + 8ull;
                c->x[3] = r090;
                c->x[4] = r3 + 8ull;
                T23_CALL_WEAK(c, hle_game_02ade860, 0x02ade860ull, k_pass_lrs[pass]);
            }
#else
            for (uint32_t pass = 0u; pass < 3u; pass++) {
                uint32_t cam_p = m_ldp32(m, view + 0x3d0u);
                uint64_t r050  = t23_inline_02a25050(m, cam_p);
                uint64_t r090  = t23_inline_02a25090(m, cam_p);
                uint64_t r3;
                if ((m_ld8(m, x26 + 0x735u) & 8u) != 0u) {
                    uint64_t f78 = m_ld64(m, cam_p + 0x78u);
                    r3 = (f78 != 0ull) ? f78 : x21_def;
                } else {
                    r3 = t23_inline_02a25050(m, cam_p);
                }
                c->x[0] = (uint64_t)view;
                c->x[1] = (uint64_t)pass;
                c->x[2] = r050 + 8ull;
                c->x[3] = r090;
                c->x[4] = r3 + 8ull;
                T23_CALL_WEAK(c, hle_game_02ade860, 0x02ade860ull, k_pass_lrs[pass]);
            }
#endif

            uint32_t p5608_2 = m_ldp32(m, scene + 0x5608u);
            if (p5608_2 != 0u && m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x4b0u) != 0u) {
                c->x[0] = (uint64_t)view;
                c->x[1] = 4ull;
                c->x[2] = (uint64_t)(p5608_2 + 0x68u);
                c->x[3] = (uint64_t)(p5608_2 + 0xc8u);
                c->x[4] = (uint64_t)(p5608_2 + 0x68u);
                T23_CALL_WEAK(c, hle_game_02ade860, 0x02ade860ull, 0x02aef544ull);
            }

            uint32_t p3468   = m_ldp32(m, scene + 0x3468u);
            uint32_t vid2    = (uint32_t)m_ld8(m, view + 8u);
            uint32_t cap3468 = m_ld32(m, p3468 + 8u);
            uint32_t arr3468 = m_ldp32(m, p3468 + 0x10u);
            uint32_t ent3468 = (cap3468 > vid2) ? (arr3468 + vid2 * 0x2558u) : arr3468;
            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)view;
            c->x[2] = (uint64_t)(ent3468 + 0x320u);
            t23_call(c, 0x02b23d80ull, 0x02aef574ull);
        }

        uint32_t nviews2 = m_ld32(m, scene + 0x108u);
        if (nviews2 != 0u) {
            uint32_t base24 = m_ldp32(m, scene + 0x110u);
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q11 Cut #9b: Hoist the 4 invariant timer ratio fdivs outside the view loop!
            float tr0 = m_ldf32(m, x26 + 0x8dcu) / m_ldf32(m, x26 + 0x8d8u);
            float tr1 = m_ldf32(m, x26 + 0x8e4u) / m_ldf32(m, x26 + 0x8e0u);
            float tr2 = m_ldf32(m, x26 + 0x8ecu) / m_ldf32(m, x26 + 0x8e8u);
            float tr3 = m_ldf32(m, x26 + 0x8f4u) / m_ldf32(m, x26 + 0x8f0u);
#endif
            for (uint32_t i = 0u; i < nviews2; i++) {
                uint32_t v = base24 + i * 0x430u;
                if ((m_ld8(m, v + 0x3c8u) & 1u) == 0u) {
                    continue;
                }

                c->x[0] = (uint64_t)v;
#ifndef GAME_HOT_HLE_STANDALONE
                v_set_f32_zero_hi(c, 0u, tr0);
                v_set_f32_zero_hi(c, 1u, tr1);
                v_set_f32_zero_hi(c, 2u, tr2);
                v_set_f32_zero_hi(c, 3u, tr3);
#else
                v_set_f32_zero_hi(c, 0u, m_ldf32(m, x26 + 0x8dcu) / m_ldf32(m, x26 + 0x8d8u));
                v_set_f32_zero_hi(c, 1u, m_ldf32(m, x26 + 0x8e4u) / m_ldf32(m, x26 + 0x8e0u));
                v_set_f32_zero_hi(c, 2u, m_ldf32(m, x26 + 0x8ecu) / m_ldf32(m, x26 + 0x8e8u));
                v_set_f32_zero_hi(c, 3u, m_ldf32(m, x26 + 0x8f4u) / m_ldf32(m, x26 + 0x8f0u));
#endif
                t23_call(c, 0x02ae0df0ull, 0x02aef5dcull);

                uint32_t f728 = m_ld32(m, x26 + 0x728u);
                uint8_t  b3c9 = (uint8_t)(m_ld8(m, v + 0x3c9u) & ~6u);
                if ((f728 & 0x10u) != 0u)  b3c9 |= 2u;
                if ((f728 & 0x800u) != 0u) b3c9 |= 4u;
                m_st8(m, v + 0x3c9u, b3c9);

                uint8_t ba = m_ld8(m, v + 0xau);
                ba = ((f728 & 8u) == 0u) ? (uint8_t)(ba | 2u) : (uint8_t)(ba & ~2u);
                uint32_t p4f30 = m_ldp32(m, scene + 0x4f30u);
                if (p4f30 != 0u) {
                    ba = ((m_ld32(m, p4f30 + 0x10u) & 0x800u) != 0u)
                        ? (uint8_t)(ba | 8u)
                        : (uint8_t)(ba & ~8u);
                }
                m_st8(m, v + 0xau, ba);

                // 7 inlined calls to 0x02ade850 (stores s0 at [v+idx*8+0x2d4], s1 at [v+idx*8+0x2d0])
                uint32_t cfg = m_ldp32(m, scene + 0x118u);
                m_st32(m, v + 0x2dcu, m_ld32(m, cfg + 0xfa0u));
                m_st32(m, v + 0x2d8u, m_ld32(m, cfg + 0xf80u));
                m_st32(m, v + 0x2e4u, m_ld32(m, cfg + 0xfe0u));
                m_st32(m, v + 0x2e0u, m_ld32(m, cfg + 0xfc0u));
                m_st32(m, v + 0x2ecu, m_ld32(m, cfg + 0x1020u));
                m_st32(m, v + 0x2e8u, m_ld32(m, cfg + 0x1000u));
                uint32_t s0_tail = m_ld32(m, cfg + 0x18c0u);
                uint32_t s1_tail = m_ld32(m, cfg + 0x18a0u);
                for (uint32_t idx = 4u; idx <= 7u; idx++) {
                    m_st32(m, v + (idx << 3) + 0x2d4u, s0_tail);
                    m_st32(m, v + (idx << 3) + 0x2d0u, s1_tail);
                }

                if (t23_inline_02b1b130(m, obj46f8) != 0u) {
                    m_st64(m, v + 0xc8u, m_ld64(m, scene + 0x388u));
                }

                uint32_t p4f30_2 = m_ldp32(m, scene + 0x4f30u);
                if (p4f30_2 != 0u) {
                    c->x[0] = (uint64_t)p4f30_2;
                    c->x[1] = (uint64_t)v;
                    T23_CALL_WEAK(c, hle_game_02b09700, 0x02b09700ull, 0x02aef728ull);
                }

                c->x[0] = (uint64_t)obj4d98;
                c->x[1] = (uint64_t)scene;
                c->x[2] = (uint64_t)v;
                T23_CALL_WEAK(c, hle_game_02af9a90, 0x02af9a90ull, 0x02aef738ull);
                uint32_t w0_res = (uint32_t)c->x[0];

                uint32_t arr4ec0 = m_ldp32(m, scene + 0x4ec0u);
                uint32_t cap4eb8 = m_ld32(m, x26);
                uint32_t ent4ec0 = (cap4eb8 > w0_res)
                    ? (uint32_t)((int64_t)arr4ec0 + (int64_t)(int32_t)w0_res * 0x3d8LL)
                    : arr4ec0;
                m_st64(m, v + 0x3e8u, (uint64_t)(ent4ec0 + 0x1d8u));
                m_st8(m, v + 0x3cau, (uint8_t)w0_res);

                uint32_t ncb = m_ld32(m, scene + 0x120u);
                if (ncb != 0u) {
                    uint32_t cbs = m_ldp32(m, scene + 0x128u);
                    for (uint32_t k = 0u; k < ncb; k++) {
                        uint32_t cb_k = m_ldp32(m, cbs + (k << 3));
                        uint64_t fn   = m_ld64(m, m_ldp32(m, cb_k) + 0x20u);
                        c->x[0] = (uint64_t)cb_k;
                        c->x[1] = (uint64_t)v;
                        t23_call(c, fn, 0x02aef780ull);
                    }
                }

                uint32_t cb_v = m_ldp32(m, scene + 0x55d8u);
                if (cb_v != 0u) {
                    uint64_t fn = m_ld64(m, m_ldp32(m, cb_v) + 0x30u);
                    c->x[0] = (uint64_t)cb_v;
                    c->x[1] = 0ull;
                    c->x[2] = (uint64_t)scene;
                    c->x[3] = (uint64_t)v;
                    t23_call(c, fn, 0x02aef7a8ull);
                }

                c->x[0] = m_ld64(m, scene + 0x5618u);
                c->x[1] = (uint64_t)v;
                t23_call(c, 0x02b1ac90ull, 0x02aef7b4ull);
            }
        }
    }

    int32_t main_vid = (int32_t)(int8_t)m_ld8(m, x26 + 0x745u);
    if (main_vid != -1) {
        uint32_t arr110 = m_ldp32(m, scene + 0x110u);
        uint32_t cap108 = m_ld32(m, scene + 0x108u);
        uint32_t mv     = (cap108 > (uint32_t)main_vid)
            ? (uint32_t)((int64_t)arr110 + (int64_t)main_vid * 0x430LL)
            : arr110;
        m_st8(m, mv + 0x3c8u, (uint8_t)(m_ld8(m, mv + 0x3c8u) | 4u));
    }

    if ((m_ld8(m, x26 + 0x729u) & 2u) != 0u) {
        uint32_t ncb = m_ld32(m, scene + 0x120u);
        if (ncb != 0u) {
            uint32_t cbs = m_ldp32(m, scene + 0x128u);
            for (uint32_t k = 0u; k < ncb; k++) {
                uint32_t cb_k = m_ldp32(m, cbs + (k << 3));
                uint64_t fn   = m_ld64(m, m_ldp32(m, cb_k) + 0x38u);
                c->x[0] = (uint64_t)cb_k;
                c->x[1] = (uint64_t)scene;
                t23_call(c, fn, 0x02aef81cull);
            }
        }
        uint32_t cb_end = m_ldp32(m, scene + 0x55d8u);
        if (cb_end != 0u) {
            uint64_t fn = m_ld64(m, m_ldp32(m, cb_end) + 0x78u);
            c->x[0] = (uint64_t)cb_end;
            c->x[1] = (uint64_t)scene;
            t23_call(c, fn, 0x02aef83cull);
        }
        m_st32(m, x26 + 0x728u, m_ld32(m, x26 + 0x728u) & ~0x200u);
    }

    uint32_t cb_tail = m_ldp32(m, scene + 0x55d8u);
    if (cb_tail != 0u) {
        uint64_t fn = m_ld64(m, m_ldp32(m, cb_tail) + 0x28u);
        c->x[0] = (uint64_t)cb_tail;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)scene;
        t23_call(c, fn, c->x[30]);
    }
}

// ============================================================================
// 6. 0x02af1670: gsys::ModelScene::drawViewPasses (712 insns)
// ============================================================================

static void t23_call_02b08c70(Cpu *c, uint32_t sp32, uint32_t view, uint32_t ctx,
                              uint64_t str_ptr, uint32_t arg3, uint32_t sp20_val,
                              uint32_t arg6, uint32_t sp0_val, uint64_t ret_lr) {
    uint8_t *m = c->mem;
#ifndef GAME_HOT_HLE_STANDALONE
    (void)sp32;
    (void)ret_lr;
    // Wave M: Skip empty draw-list bucket before building DrawArg / calling 0x02adea80
    if (t23_inline_02b08c20(m, view, (int32_t)arg3, sp20_val) == 0u) {
        return;
    }
    uint64_t list_va  = m_ld64(m, view + 0x3e8u) + ((uint64_t)(int64_t)(int32_t)arg3 << 6);
    uint64_t saved_sp = c->sp;
    uint32_t sub_sp   = (uint32_t)((saved_sp - 0x90ull) & ~15ull);
    c->sp = (uint64_t)sub_sp;
    t23_inline_02adcf00(m, sub_sp + 0x08u, str_ptr, list_va, sp20_val,
                        0u, arg6, 0u, sp0_val, 0xffffu);
    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)(sub_sp + 0x08u);
    t23_call_02adea80(c, 0x02b08cd4ull);
    c->sp = saved_sp;
#else
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp32 + 0x30u, str_vt);
    m_st64(m, sp32 + 0x38u, str_ptr);
    m_st32(m, sp32 + 0x20u, sp20_val);
    m_st32(m, sp32, sp0_val);
    m_st32(m, sp32 + 8u, 0xffffu);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)(sp32 + 0x30u);
    c->x[3] = (uint64_t)arg3;
    c->x[4] = (uint64_t)(sp32 + 0x20u);
    c->x[5] = 0ull;
    c->x[6] = (uint64_t)arg6;
    c->x[7] = 0ull;
    t23_call(c, 0x02b08c70ull, ret_lr);
#endif
}

// ============================================================================
// 7..25. Wave C4A: 0x02afef70..0x02afffa0 GBuffer / ZPrePass / Xlu / Forward Sub-Passes
//        All 7 model-draw passes route 0x02adea80 through t23_call_02adea80 -> t22 SMP!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Wave W5.7: Hard defense-in-depth Forward-Shading guard mirroring 0x02afee50 + 0x02ad34b0!
// Returns true iff GBuffer is genuinely enabled for (obj, view):
//   - 0x02afee84..0x02afee90: `ldrb w9, [obj, #0x14c2]; tbnz w9, #5, return_0`
//     (bit 5 == 0x20 SET => GBuffer disabled / Forward Shading!)
//   - 0x02ad34b0 / 0x02ad37a0: `(([gbuf + 0x498] | [gbuf + 0xa88]) & 0x1f) == 0` => return 0
// NEVER allow acnh_perf_should_skip_zprepass() to skip ZPrePass when isGBufferEnabled == 0:
// on Forward-shaded interiors, skipping ZPrePass forces w0_ef == 0 -> run_post_gbuf == 0,
// dropping finishForwardPass, ShadowMask, LightPrePass, and pre-opaque RT bind!
static inline bool t23_scene_is_gbuffer_enabled(const uint8_t *m, uint32_t obj, uint32_t view) {
    if ((m_ld8(m, obj + 0x14c2u) & 0x20u) != 0u) {
        return false;
    }
    uint64_t p248 = m_ld64(m, obj + 0x248u);
    if (!t23_va_ok(p248, 0x18ull)) {
        return false;
    }
    uint32_t vid   = (uint32_t)m_ld8(m, view + 8u);
    uint32_t cap8  = m_ld32(m, (uint32_t)p248 + 8u);
    uint64_t arr10 = m_ld64(m, (uint32_t)p248 + 0x10u);
    if (!t23_va_ok(arr10, 0x2118ull)) {
        return false;
    }
    uint64_t ent = (cap8 > vid) ? (arr10 + (uint64_t)vid * 0x2558ull) : arr10;
    if (!t23_va_ok(ent, 0x2118ull)) {
        return false;
    }
    uint64_t gbuf = m_ld64(m, (uint32_t)ent + 0x2110u);
    if (!t23_va_ok(gbuf, 0xa89ull)) {
        return false;
    }
    uint32_t gbuf32 = (uint32_t)gbuf;
    return ((m_ld8(m, gbuf32 + 0x498u) | m_ld8(m, gbuf32 + 0xa88u)) & 0x1fu) != 0u;
}
#endif

// 7. 0x02afef70: Model(ZPrePass/Selectable) / Model(ZPrePass) (98 insns, SMP!)
ACNH_HOT void hle_game_02afef70(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t cfg = m_ldp32(m, obj + 8u);
    if (m_ld8(m, cfg + 0x570u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint8_t b3c8 = m_ld8(m, view + 0x3c8u);
    if ((b3c8 & 0x10u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave W5.10: ACNH outdoor MainField & Title are Forward-shaded (0x02afee50 == 0), so
    // gating on isGBufferEnabled disabled ZPrePass skip on 100% of outdoor frames (zp=0,
    // +140..220 draws, +6..10 ms Real Wii U!). Indoor tents are strictly protected inside
    // acnh_perf_should_skip_zprepass() via !indoor_pressure_latched & dense-outdoor flags.
    if (m_ld8(m, cfg + 0x1100u) == 0u && acnh_perf_should_skip_zprepass()) {
        acnh_perf_note_zprepass_skipped();
        c->x[0] = 0ull;
        return;
    }
#endif
    uint32_t w22 = (m_ld8(m, cfg + 0x5b0u) != 0u && (b3c8 & 0x40u) != 0u) ? 0x00800001u : 1u;

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;
    uint32_t arg   = sp32 + 0x18u;
    uint64_t list0 = t23_inline_02b08c60(m, view, 0);
    uint32_t ret;

    if (m_ld8(m, cfg + 0x1100u) != 0u) {
        t23_inline_02adcf00(m, arg, 0x0395891full, list0, 0x400040u,
                            0u, 2u, 0u, w22, 0xffffu);
        m_st32(m, arg + 0x40u, 2u);
        m_st32(m, arg + 0x44u, 3u);
        c->x[0] = (uint64_t)view;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)arg;
        t23_call_02adea80(c, 0x02aff058ull);
        ret = 0u;
    } else {
        t23_inline_02adcf00(m, arg, 0x039bf214ull, list0, 0x10u,
                            0u, 2u, 0u, w22 | 0x40u, 0xffffu);
        m_st32(m, arg + 0x40u, 3u);
        m_st32(m, arg + 0x44u, 3u);
        c->x[0] = (uint64_t)view;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)arg;
        t23_call_02adea80(c, 0x02aff0e8ull);
        ret = 1u;
    }

    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x5b0u) != 0u &&
        (m_ld8(m, view + 0x3c8u) & 0x40u) != 0u) {
        c->x[0] = (uint64_t)ctx;
        c->x[1] = 4ull;
        t23_call(c, 0x029c3660ull, 0x02aff07cull);
    }

    c->x[0] = (uint64_t)ret;
    c->sp   = orig_sp;
}

// 8. 0x02aff100: gsys::ModelScene::isZPrePassEnabled (8 insns, pure 0-call leaf)
ACNH_HOT void hle_game_02aff100(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];
    uint32_t cfg  = m_ldp32(m, obj + 8u);
    if (m_ld8(m, cfg + 0x570u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (m_ld8(m, cfg + 0x1100u) == 0u && acnh_perf_should_skip_zprepass()) {
        c->x[0] = 0ull;
        return;
    }
#endif
    c->x[0] = (uint64_t)((m_ld8(m, view + 0x3c8u) >> 4) & 1u);
}

// 9. 0x02aff120: Model(GBuffer/Opa+AlphaMask) (72 insns, #1 heaviest Island SMP pass!)
ACNH_HOT void hle_game_02aff120(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    uint32_t w22 = 0x41u;
    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x6f0u) != 0u &&
        (m_ld8(m, view + 0x3c8u) & 0x40u) != 0u) {
        w22 = 0x00800041u;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xc0ull);
    c->sp = (uint64_t)sp32;
    uint32_t arg   = sp32 + 0x18u;
    uint64_t list0 = t23_inline_02b08c60(m, view, 0);

    t23_inline_02adcf00(m, arg, 0x039bf224ull, list0, 0x10u,
                        0u, 3u, 0u, w22, 0xffffu);
    m_st32(m, arg + 0x40u, 4u);
    m_st32(m, arg + 0x44u, 3u);
    m_st32(m, arg + 0x30u, m_ld32(m, gbuf + 0x14e4u));
    m_st32(m, arg + 0x34u, m_ld32(m, gbuf + 0x14e8u));

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)arg;
    t23_call_02adea80(c, 0x02aff208ull);

    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x6f0u) != 0u &&
        (m_ld8(m, view + 0x3c8u) & 0x40u) != 0u) {
        c->x[0] = (uint64_t)ctx;
        c->x[1] = 4ull;
        t23_call(c, 0x029c3660ull, 0x02aff228ull);
    }
    c->sp = orig_sp;
}

// 10. 0x02aff240: Model(GBuffer/XluSeal) (55 insns, SMP!)
ACNH_HOT void hle_game_02aff240(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M: Skip empty GBuffer/XluSeal RT bind + draw when list 1 mask 0x200 has 0 models
    if (t23_inline_02b08c20(m, view, 1, 0x200u) == 0u) {
        return;
    }
#endif

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    t23_call(c, 0x02ad39e0ull, 0x02aff28cull);

    uint32_t arg   = sp32 + 0x18u;
    uint64_t list1 = t23_inline_02b08c60(m, view, 1);
    t23_inline_02adcf00(m, arg, 0x0394e55cull, list1, 0x200u,
                        0u, 3u, 0u, 0x60u, 0xffffu);
    m_st32(m, arg + 0x40u, 5u);
    m_st32(m, arg + 0x44u, 3u);
    m_st32(m, arg + 0x30u, m_ld32(m, gbuf + 0x14ecu));
    m_st32(m, arg + 0x34u, m_ld32(m, gbuf + 0x14f0u));

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)arg;
    t23_call_02adea80(c, 0x02aff308ull);

    c->sp = orig_sp;
}

// 11. 0x02aff320: Model(GBuffer/Decal + GBuffer copy) (134 insns, Priority 1 SMP!)
ACNH_HOT void hle_game_02aff320(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xe0ull);
    c->sp = (uint64_t)sp32;

    uint32_t has_decal = t23_inline_02b08c20(m, view, 0, 0x20u);
    uint32_t w25       = m_ld32(m, gbuf + 0x14e4u);
    uint32_t w26       = m_ld32(m, gbuf + 0x14ecu);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    t23_call(c, 0x02ad39e0ull, 0x02aff3a4ull);

    t23_inline_02ade820(m, view, 4);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = m_ld64(m, obj + 0x248u);
    c->x[3] = 0x14ull;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)w25;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02aff3d4ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = m_ld64(m, obj + 0x248u);
    c->x[3] = 0x15ull;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)w25;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02aff3f4ull);

    if ((has_decal & 1u) != 0u) {
        c->x[0] = (uint64_t)(gbuf + 0x508u);
        c->x[1] = (uint64_t)ctx;
        t23_call(c, 0x029d13b0ull, 0x02aff404ull);

        uint32_t w3_mode = ((m_ld8(m, obj + 0x14c0u) & 0x10u) == 0u) ? 9u : 0x14u;
        c->x[0] = m_ld64(m, obj + 0x248u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)m_ld8(m, view + 8u);
        c->x[3] = (uint64_t)w3_mode;
        c->x[4] = 0ull;
        t23_call(c, 0x02b46850ull, 0x02aff42cull);

        uint32_t ent2   = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
        uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, view + 0xb8u, (uint64_t)(ent2 + 0x940u));
        m_st64(m, sp32 + 0x18u, str_vt);
        m_st64(m, sp32 + 0x20u, 0x03953a27ull);

        c->x[0] = (uint64_t)gbuf;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)(sp32 + 0x18u);
        c->x[3] = 0ull;
        t23_call(c, 0x02ad3e10ull, 0x02aff480ull);

        c->x[0] = (uint64_t)gbuf;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = 0ull;
        t23_call(c, 0x02ad39e0ull, 0x02aff490ull);

        uint32_t arg   = sp32 + 0x18u;
        uint64_t list0 = t23_inline_02b08c60(m, view, 0);
        t23_inline_02adcf00(m, arg, 0x0397df16ull, list0, 0x20u,
                            0u, 3u, 0u, 0x41u, 0xffffu);
        m_st32(m, arg + 0x40u, 6u);
        m_st32(m, arg + 0x30u, m_ld32(m, gbuf + 0x14e4u));
        m_st32(m, arg + 0x34u, m_ld32(m, gbuf + 0x14e8u));

        c->x[0] = (uint64_t)view;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)arg;
        t23_call_02adea80(c, 0x02aff4f8ull);
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = m_ld64(m, obj + 0x248u);
    c->x[3] = 0x16ull;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)(w26 & 0xfffffff0u);
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02aff518ull);

    c->sp = orig_sp;
}

// 12. 0x02aff540: Model(GBuffer/Xlu) (66 insns, SMP!)
ACNH_HOT void hle_game_02aff540(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    if (t23_inline_02b08c20(m, view, 1, 0x40u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    t23_call(c, 0x02ad3db0ull, 0x02aff5a8ull);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    t23_call(c, 0x02ad39e0ull, 0x02aff5b8ull);

    uint32_t arg   = sp32 + 0x18u;
    uint64_t list1 = t23_inline_02b08c60(m, view, 1);
    t23_inline_02adcf00(m, arg, 0x039b3351ull, list1, 0x40u,
                        0u, 3u, 0u, 0x00040040u, 0xffffu);
    m_st32(m, arg + 0x40u, 7u);
    m_st32(m, arg + 0x30u, 0xffu);
    m_st32(m, arg + 0x34u, m_ld32(m, gbuf + 0x14f0u));

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)arg;
    t23_call_02adea80(c, 0x02aff62cull);

    c->x[0] = (uint64_t)gbuf;
    t23_call(c, 0x02ad3db0ull, 0x02aff634ull);

    c->sp = orig_sp;
}

// 13. 0x02aff650: gsys::ModelScene::resolveGBufferLighting (136 insns)
ACNH_HOT void hle_game_02aff650(Cpu *c) {
    uint8_t *m      = c->mem;
    uint32_t obj    = (uint32_t)c->x[0];
    uint32_t ctx    = (uint32_t)c->x[1];
    uint32_t view   = (uint32_t)c->x[2];
    uint32_t obj46f = (uint32_t)c->x[3];

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)m_ld8(m, m_ldp32(m, obj + 8u) + 0x1960u);
    t23_call(c, 0x02ad3f30ull, 0x02aff6acull);

    c->x[0] = (uint64_t)(gbuf + 0x508u);
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x029d13b0ull, 0x02aff6b8ull);

    uint32_t vid  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t ent2 = t23_view_ent_2558(m, obj, vid);
    if ((m_ld8(m, ent2 + 8u) & 1u) == 0u) {
        uint32_t w3_mode = ((m_ld8(m, obj + 0x14c0u) & 0x10u) == 0u) ? 9u : 0x14u;
        c->x[0] = m_ld64(m, obj + 0x248u);
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)vid;
        c->x[3] = (uint64_t)w3_mode;
        c->x[4] = 0ull;
        t23_call(c, 0x02b46850ull, 0x02aff700ull);

        vid = (uint32_t)m_ld8(m, view + 8u);
        uint32_t ent3 = t23_view_ent_2558(m, obj, vid);
        m_st64(m, view + 0xb8u, (uint64_t)(ent3 + 0x940u));
    }

    c->x[0] = m_ld64(m, obj + 0x248u);
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)vid;
    c->x[3] = 0x1800ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    t23_call(c, 0x02b46180ull, 0x02aff740ull);

    uint32_t vid2  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t ent4  = t23_view_ent_2558(m, obj, vid2);
    uint8_t  b14c0 = m_ld8(m, obj + 0x14c0u);
    uint32_t base  = ent4 + (((uint32_t)(b14c0 >> 5) & 1u) * 0xe0u);
    uint32_t ptr_c0 = base + (((b14c0 & 0x40u) == 0u) ? 0x940u : 0x1160u);
    m_st64(m, view + 0xc0u, (uint64_t)ptr_c0);

    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x1960u) == 0u) {
        uint32_t ok     = t23_inline_02b1d4b0(m, obj46f);
        uint64_t x3_arg = ((ok & 1u) != 0u) ? m_ld64(m, obj46f + 0x440u) : 0ull;
        c->x[0] = (uint64_t)gbuf;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)vid2;
        c->x[3] = x3_arg;
        t23_call(c, 0x02ad41b0ull, 0x02aff7c0ull);
    }

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    t23_call(c, 0x02ad39e0ull, 0x02aff7d0ull);

    uint32_t w22_val = m_ld32(m, gbuf + 0x14e4u);
    uint32_t db8     = m_ldp32(m, m_ldp32(m, 0x042e7db8u));
    if (db8 != 0u &&
        m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
        (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
        (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
        c->x[0] = (uint64_t)db8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = m_ld64(m, obj + 0x248u);
        c->x[4] = 1ull;
        t23_call_02b52cd0(c, 0x02aff81cull);
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = m_ld64(m, obj + 0x248u);
    c->x[3] = 0x11ull;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)w22_val;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, 0x02aff840ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = m_ld64(m, obj + 0x248u);
    c->x[3] = 0x12ull;
    c->x[4] = 0ull;
    c->x[5] = (uint64_t)w22_val;
    c->x[6] = 0ull;
    T23_CALL_WEAK(c, hle_game_02b08d40, 0x02b08d40ull, c->x[30]);
}

// 14. 0x02aff870: Model(PostGBuffer/Xlu) (78 insns, Priority 1 SMP!)
ACNH_HOT void hle_game_02aff870(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M: Skip empty PostGBuffer/Xlu RT bind + draw when list 1 mask 0x800 empty AND no post-resolve bit!
    if (t23_inline_02b08c20(m, view, 1, 0x800u) == 0u &&
        (m_ld8(m, gbuf + 9u) & 2u) == 0u) {
        return;
    }
#endif

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 1ull;
    t23_call(c, 0x02ad39e0ull, 0x02aff8c0ull);

    uint32_t arg   = sp32 + 0x18u;
    uint64_t list1 = t23_inline_02b08c60(m, view, 1);
    t23_inline_02adcf00(m, arg, 0x03944402ull, list1, 0x800u,
                        0u, 0u, 0u, 0u, 0xffffu);
    m_st32(m, arg + 0x30u, m_ld32(m, gbuf + 0xcu));

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)arg;
    t23_call_02adea80(c, 0x02aff928ull);

    if ((m_ld8(m, gbuf + 9u) & 2u) != 0u) {
        c->x[0] = m_ld64(m, obj + 0x248u);
        c->x[1] = (uint64_t)m_ld8(m, view + 8u);
        c->x[2] = (uint64_t)(gbuf + 0x1c78u);
        c->x[3] = 1ull;
        t23_call(c, 0x02b46000ull, 0x02aff948ull);

        uint32_t ent2   = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
        uint32_t x20_rt = ent2 + 0xb40u;

        c->x[0] = (uint64_t)x20_rt;
        c->x[1] = (uint64_t)ctx;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q11 Cut #3: Inlined 0x029a6140: vtable[+0x38](rb, ctx)
        {
            uint64_t vfn38 = m_ld64(m, m_ldp32(m, x20_rt) + 0x38u);
            t23_call(c, vfn38, 0x02aff978ull);
        }
#else
        t23_call(c, 0x029a6140ull, 0x02aff978ull);
#endif

        c->x[0] = (uint64_t)arg;
        c->x[1] = (uint64_t)x20_rt;
        t23_call(c, 0x029a9880ull, 0x02aff984ull);

        c->x[0] = (uint64_t)arg;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)x20_rt;
        T23_CALL_WEAK(c, hle_game_029a9960, 0x029a9960ull, 0x02aff994ull);
    }

    c->sp = orig_sp;
}

// 15. 0x02aff9b0: gsys::ModelScene::finishGBufferPass (25 insns)
ACNH_HOT void hle_game_02aff9b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t vid  = (uint32_t)m_ld8(m, view + 8u);
    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, vid) + 0x2110u);

    if ((m_ld8(m, obj + 0x14c2u) & 8u) != 0u) {
        c->x[0] = (uint64_t)gbuf;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)vid;
        c->x[3] = (uint64_t)(obj + 0x10u);
        t23_call(c, 0x02ad53b0ull, 0x02affa00ull);
    }

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    t23_call(c, 0x02ad45a0ull, c->x[30]);
}

// 16. 0x02affa20: Model(Forward/Xlu) (66 insns, Priority 1 SMP!)
ACNH_HOT void hle_game_02affa20(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    if (t23_inline_02b08c20(m, view, 1, 0x20u) == 0u) {
        return;
    }
    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x7d0u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0xb0ull);
    c->sp = (uint64_t)sp32;

    uint32_t ent  = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    uint32_t gbuf = m_ldp32(m, ent + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    t23_call(c, 0x02ad39e0ull, 0x02affa9cull);

    uint32_t arg   = sp32 + 0x18u;
    uint64_t list1 = t23_inline_02b08c60(m, view, 1);
    t23_inline_02adcf00(m, arg, 0x039b3367ull, list1, 0x20u,
                        0u, 3u, 0u, 0u, 0xffffu);
    m_st32(m, arg + 0x40u, 8u);
    m_st32(m, arg + 0x30u, m_ld32(m, gbuf + 0x14ecu));
    m_st32(m, arg + 0x34u, m_ld32(m, gbuf + 0x14f0u));

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)arg;
    t23_call_02adea80(c, 0x02affb14ull);

    c->sp = orig_sp;
}

// 17. 0x02affb30: gsys::ModelScene::finishForwardPass (33 insns)
ACNH_HOT void hle_game_02affb30(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u)) + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02ad46d0ull, 0x02affb78ull);

    if ((m_ld8(m, obj + 0x14c2u) & 4u) != 0u) {
        c->x[0] = (uint64_t)gbuf;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)m_ld8(m, view + 8u);
        c->x[3] = (uint64_t)(obj + 0x10u);
        t23_call(c, 0x02ad51c0ull, 0x02affb98ull);
    }

    c->x[0] = (uint64_t)obj;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    T23_DIRECT_CALL(c, hle_game_02affbc0, 0x02affbc0ull, c->x[30]);
}

// 18. 0x02affbc0: gsys::ModelScene::bindMainColorTarget (59 insns)
ACNH_HOT void hle_game_02affbc0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x1060u) == 0u) {
        return;
    }

    c->x[0] = m_ld64(m, obj + 0x248u);
    c->x[1] = (uint64_t)m_ld8(m, view + 8u);
    c->x[2] = 0x00011801ull;
    t23_call(c, 0x02b47050ull, 0x02affc00ull);

    c->x[0] = m_ld64(m, obj + 0x248u);
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)m_ld8(m, view + 8u);
    t23_call(c, 0x02b46040ull, 0x02affc10ull);

    uint32_t vid = (uint32_t)m_ld8(m, view + 8u);
    uint32_t ent = t23_view_ent_2558(m, obj, vid);
    uint32_t flg = m_ld32(m, ent + 8u);
    if ((flg & 1u) != 0u) {
        uint64_t p940 = (uint64_t)(ent + 0x940u);
        m_st64(m, view + 0xc0u, p940);
        m_st64(m, view + 0xb8u, p940);
        if ((flg & 0x800u) != 0u) {
            uint32_t ent2 = t23_view_ent_2558(m, obj, vid);
            m_st64(m, view + 0xc0u, (uint64_t)(ent2 + 0x1160u));
        }
    } else if ((flg & 0x800u) != 0u) {
        uint64_t p1160 = (uint64_t)(ent + 0x1160u);
        m_st64(m, view + 0xc0u, p1160);
        m_st64(m, view + 0xb8u, p1160);
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    T23_CALL_WEAK(c, hle_game_02adf330, 0x02adf330ull, c->x[30]);
}

// 19. 0x02affcb0: gsys::ModelScene::beginXluShadowPass (22 insns)
ACNH_HOT void hle_game_02affcb0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u)) + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = 0ull;
    c->x[3] = 2ull;
    t23_call(c, 0x02ad4d70ull, 0x02affcf4ull);

    m_st64(m, view + 0x318u, (uint64_t)(gbuf + 0x4a0u));
}

// 20. 0x02affd10: gsys::ModelScene::isXluShadowReady (23 insns, pure 0-call leaf)
ACNH_HOT void hle_game_02affd10(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (acnh_perf_shadow_frame_skipped_this_frame()) {
        c->x[0] = 0ull;
        return;
    }
#endif
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];
    if (m_ld8(m, m_ldp32(m, obj + 8u) + 0x6d0u) == 0u ||
        (int32_t)m_ld32(m, obj + 0x14c8u) < 1) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (uint64_t)(t23_inline_02b08c20(m, view, 1, 0x1000u) & 1u);
}

// 21. 0x02affdd0: Model(XluShadow) (25 insns, SMP via t23_call_02b08c70!)
ACNH_HOT void hle_game_02affdd0(Cpu *c) {
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0x40ull);
    c->sp = (uint64_t)sp32;

#ifndef GAME_HOT_HLE_STANDALONE
    t23_call_02b08c70(c, sp32, view, ctx, 0x039b337aull, 1u, 0x1000u, 0u, 0u, 0x02affe28ull);
#else
    uint8_t *m = c->mem;
    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp32 + 0x20u, str_vt);
    m_st64(m, sp32 + 0x28u, 0x039b337aull);
    m_st32(m, sp32 + 0x18u, 0x1000u);
    m_st32(m, sp32 + 0x00u, 0u);
    m_st32(m, sp32 + 0x08u, 0xffffu);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)(sp32 + 0x20u);
    c->x[3] = 1ull;
    c->x[4] = (uint64_t)(sp32 + 0x18u);
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    c->x[7] = 0ull;
    t23_call(c, 0x02b08c70ull, 0x02affe28ull);
#endif

    c->sp = orig_sp;
}

// 22. 0x02affe40: gsys::ModelScene::endXluShadowPass (29 insns)
ACNH_HOT void hle_game_02affe40(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t ctx  = (uint32_t)c->x[1];
    uint32_t view = (uint32_t)c->x[2];

    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u)) + 0x2110u);

    c->x[0] = (uint64_t)gbuf;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02ad4e30ull, 0x02affe80ull);

    uint32_t ent2 = t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u));
    m_st64(m, view + 0x318u, (uint64_t)(ent2 + 0x320u));
}

// 23. 0x02affec0: gsys::ModelScene::releaseGBufferTextures (48 insns)
ACNH_HOT void hle_game_02affec0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];

    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u)) + 0x2110u);

    t23_inline_02ade820(m, view, 4);
    c->x[0] = (uint64_t)gbuf;
    c->x[1] = 2ull;
    t23_call(c, 0x02ad4ee0ull, 0x02afff10ull);

    t23_inline_02ade820(m, view, 0x16);
    c->x[0] = (uint64_t)gbuf;
    c->x[1] = 3ull;
    t23_call(c, 0x02ad4ee0ull, 0x02afff28ull);

    t23_inline_02ade820(m, view, 5);
    c->x[0] = (uint64_t)gbuf;
    c->x[1] = 0ull;
    t23_call(c, 0x02ad4ee0ull, 0x02afff44ull);

    t23_inline_02ade820(m, view, 7);
    c->x[0] = (uint64_t)gbuf;
    c->x[1] = 4ull;
    t23_call(c, 0x02ad4ee0ull, 0x02afff5cull);

    t23_inline_02ade820(m, view, 0x10);
    c->x[0] = (uint64_t)gbuf;
    c->x[1] = 5ull;
    t23_call(c, 0x02ad4ee0ull, c->x[30]);
}

// 24. 0x02afff80: gsys::ModelScene::endViewFlags (5 insns)
ACNH_HOT void hle_game_02afff80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];

    c->x[0] = m_ld64(m, obj + 0x248u);
    c->x[1] = (uint64_t)m_ld8(m, view + 8u);
    c->x[2] = 0x0002003eull;
    t23_call(c, 0x02b47050ull, c->x[30]);
}

// 25. 0x02afffa0: gsys::ModelScene::beginViewMatPrep (22 insns)
ACNH_HOT void hle_game_02afffa0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj  = (uint32_t)c->x[0];
    uint32_t view = (uint32_t)c->x[1];

    c->x[0] = m_ld64(m, obj + 0x248u);
    c->x[1] = (uint64_t)m_ld8(m, view + 8u);
    c->x[2] = 0x000607feull;
    t23_call(c, 0x02b47050ull, 0x02afffc8ull);

    uint32_t gbuf = m_ldp32(m, t23_view_ent_2558(m, obj, (uint32_t)m_ld8(m, view + 8u)) + 0x2110u);
    c->x[0] = (uint64_t)gbuf;
    t23_call(c, 0x02ad4f70ull, c->x[30]);
}

ACNH_HOT void hle_game_02af1670(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t scene    = (uint32_t)c->x[0];
    uint32_t ctx      = (uint32_t)c->x[1];
    uint32_t view_idx = (uint32_t)c->x[2];

    uint32_t arr  = m_ldp32(m, scene + 0x110u);
    uint32_t cap  = m_ld32(m, scene + 0x108u);
    uint32_t view = (cap > view_idx)
        ? (uint32_t)((int64_t)arr + (int64_t)(int32_t)view_idx * 0x430LL)
        : arr;
    if ((m_ld8(m, view + 0x3c8u) & 1u) == 0u) {
        return;
    }

    uint64_t orig_sp = c->sp;
    uint32_t sp32    = (uint32_t)(orig_sp - 0x100ull);
    c->sp = (uint64_t)sp32;

    uint32_t x24     = scene + 0x3220u;
    uint32_t obj46f8 = scene + 0x46f8u;
    uint32_t obj15f8 = scene + 0x15f8u;

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = m_ld64(m, scene + 0x4f30u);
    T23_CALL_WEAK(c, hle_game_02b001d0, 0x02b001d0ull, 0x02af16d4ull);

    uint32_t x27 = m_ldp32(m, scene + 0x3468u);
    m_st32(m, sp32 + 0x98u, 0x20000000u);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    T23_CALL_WEAK(c, hle_game_02adf330, 0x02adf330ull, 0x02af16ecull);

    uint32_t p_db8 = m_ldp32(m, 0x042e7db8u);
    {
        uint32_t db8 = m_ldp32(m, p_db8);
        if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
            (m_ld8(m, db8 + 0x39cu) & 0x80u) != 0u &&
            (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
            (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
            c->x[0] = (uint64_t)db8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = 1ull;
            t23_call_02b52cd0(c, 0x02af1734ull);
        }
    }

    // E7 Earlier DepthShadow Dispatch: Run 0x02affd70 + 0x02b26150 (Core-2 DepthShadow dispatch)
    // strictly AFTER 0x02b001d0 / 0x02adf330 / 0x02b52cd0 (which set view uniforms & ctx state)
    // and BEFORE the View-0 clutter filter loop so Core 2 DepthShadow overlaps with Core 1 filtering!
    // Verified 100% disjoint: 0x02affd70 checks renderView[1]+0x3c & +0x1c bit 0x800 (untouched by
    // the filter below), and 0x02b26150 -> 0x02aa1200 -> 0x02b23970 reads ONLY renderView[2]
    // (dl_base+0x80) and item_a = draw_item_base+0x18 (t12_mdl.c:1246), whereas the filter below
    // modifies ONLY renderView[0..1] (dl_base+0x00/+0x40) and item_b1 = draw_item_base+0x00 (1371)!
    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)view;
    t23_call_02affd70(c, 0x02af1740ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)obj15f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b26150ull, 0x02af1758ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q9 CUT R1-D4 + Wave Q10 CUT Q10-1A(1) + Wave Q13 + Wave Q14 Rank 4 + Wave Q16 A#1 & A#5
    // View-0 draw-list clutter & secondary-pass filter:
    // Modifies ONLY renderView[0..1] (dl_base+0x00/+0x40, item_b1 = draw_item_base+0x00) strictly
    // BEFORE PlanarRefl (0x02b1eb10) and Forward Opa/Secondary passes, running cleanly in parallel
    // with Core-2 DepthShadow (which reads ONLY renderView[2] = dl_base+0x80 & item_a = +0x18)!
    //   1. Wave Q16 A#1 — Sky-Only PlanarRefl bit 27 (0x08000000u) on dense outdoor gov >= 3:
    //        - Strips 0x08000000u on ALL ModelUnitNW (static + instanced/skinned) EXCEPT Sky/Horizon/
    //          Cloud domes (mr >= 100.0f OR name contains Sky/ParkVR/Cloud/Sun/Moon/Env), plus
    //          WorldField & FieldMap (keeping 1-2 real time-of-day SkyDome+Cloud draws -> bright water!).
    //        - gov < 3 dense Island / prop_gov >= 2: unchanged (static ModelUnitNW mr < 5.5f).
    //   2. Wave Q16 A#5 — Full static DepthSilhouette strip + tighter Outline / XluDepthFill / XluSeal
    //      (strictly dense Island && gov >= 3):
    //        - Outline (0x4): strip on static non-actor ModelUnitNW at dist_at > 8.0f (d2 > 64.0f),
    //          localized custom units > 9.0f (d2 > 81.0f), and WorldField/FieldMap list 0.
    //        - DepthSilhouette (0x1|0x2): strip on ALL static non-skinned, non-actor, non-water
    //          ModelUnitNW, WorldField/FieldMap list 0, and localized non-water custom units (mr < 100.0f).
    //          CRITICAL COLOR GUARD: NEVER leave an object with zero main color bit — if (mb & 0x20000010u)
    //          is set (Forward Opa 0x20000000u OR Deferred GBuffer 0x10u, binary-verified in NSO0
    //          0x02b2bcd0..0x02b2bcdc), strip 0x1|0x2; if (mb & 0x20000010u) == 0u and bit 0x1 is
    //          stripped, promote 0x1 -> 0x2 so AfterDepthSilhouette (mask 3u) ALWAYS still draws its
    //          color (ZERO vanished objects!).
    //        - XluDepthFill (0x10) & XluSeal (0x100): strip on static non-water ModelUnitNW at
    //          dist_at > 12.0f (d2 > 144.0f) and custom units > 15.0f (d2 > 225.0f).
    //          NEVER touch WaterModelMgr 0x0171...., WorldField/FieldMap list 1, is_water, is_actor, or is_skinned!
    //        - XluShadow (0x1000u): strip on static non-water ModelUnitNW mr < 5.5f.
    //        - Updates dl + 0x1c union masks cleanly so empty passes skip RT bind/draw completely!
    if (m_ld8(m, view + 8u) == 0u) {
        bool     dense_active = acnh_perf_dense_island_active();
        uint32_t pgov         = acnh_perf_prop_gov_level();
        uint32_t cgov         = acnh_perf_cpu_gov_level();
        bool     gov3         = dense_active && (cgov >= 3u || pgov >= 3u);
        bool     do_refl      = false;
        if ((dense_active || pgov >= 2u) &&
            !acnh_perf_is_refl_cut() &&
            !acnh_perf_opaque_2d_overlay_active() &&
            m_ld64(m, obj46f8 + 0x420u) != 0ull &&
            (m_ld8(m, view + 0x401u) & 0x20u) != 0u) {
            uint64_t p8_46f8 = m_ld64(m, obj46f8 + 8u);
            if (t23_va_ok(p8_46f8, 0x558ull) && m_ld8(m, (uint32_t)p8_46f8 + 0x550u) != 0u) {
                do_refl = true;
            }
        }
        bool     do_sec  = gov3;
        uint64_t dl_base = (do_refl || do_sec) ? m_ld64(m, view + 0x3e8u) : 0ull;
        if ((do_refl || do_sec) && t23_va_ok(dl_base, 0x80ull)) {
            // Load view-0 camera 3x4 view matrix ([view+0x18]+0x00) + live |eye - at| ONCE
            // whenever gov3 is active (for BOTH PlanarRefl and Rank 4 secondary-pass culling!).
            int   has_cam_dist = 0;
            float cam_dist     = 0.0f;
            float fr00 = 0.0f, fr01 = 0.0f, fr02 = 0.0f, fr03 = 0.0f;
            float fr10 = 0.0f, fr11 = 0.0f, fr12 = 0.0f, fr13 = 0.0f;
            float fr20 = 0.0f, fr21 = 0.0f, fr22 = 0.0f, fr23 = 0.0f;
            if (gov3) {
                float    cd  = acnh_perf_get_cam_dist();
                uint64_t v18 = m_ld64(m, view + 0x18u);
                if (isfinite(cd) && cd >= 0.0f && t23_va_ok(v18, 0x30ull)) {
                    uint32_t fr_va = (uint32_t)v18;
                    fr00 = m_ldf32(m, fr_va + 0x00u); fr01 = m_ldf32(m, fr_va + 0x04u);
                    fr02 = m_ldf32(m, fr_va + 0x08u); fr03 = m_ldf32(m, fr_va + 0x0cu);
                    fr10 = m_ldf32(m, fr_va + 0x10u); fr11 = m_ldf32(m, fr_va + 0x14u);
                    fr12 = m_ldf32(m, fr_va + 0x18u); fr13 = m_ldf32(m, fr_va + 0x1cu);
                    fr20 = m_ldf32(m, fr_va + 0x20u); fr21 = m_ldf32(m, fr_va + 0x24u);
                    fr22 = m_ldf32(m, fr_va + 0x28u); fr23 = m_ldf32(m, fr_va + 0x2cu);
                    float r2_len2 = (fr20 * fr20 + fr21 * fr21) + (fr22 * fr22);
                    if (isfinite(r2_len2) && r2_len2 >= 0.9f && r2_len2 <= 1.1f) {
                        cam_dist     = cd;
                        has_cam_dist = 1;
                    }
                }
            }
            const uint32_t scene_epoch = acnh_perf_get_scene_epoch();
            for (uint32_t li = 0u; li < 2u; li++) {
                uint32_t dl          = (uint32_t)dl_base + (li << 6);
                uint32_t umask       = m_ld32(m, dl + 0x1cu);
                uint32_t sec_mask    = (li == 0u) ? 0x00000007u : 0x00001110u;
                uint32_t target_mask = (do_refl ? 0x08000000u : 0u) | (do_sec ? sec_mask : 0u);
                if ((umask & target_mask) == 0u) continue;
                int32_t  n   = (int32_t)m_ld32(m, dl + 0x3cu);
                uint64_t arr = m_ld64(m, dl + 0x28u);
                if (n <= 0 || n > 8192 || !t23_va_ok(arr, (uint64_t)(uint32_t)n << 3)) continue;
                uint32_t arr32     = (uint32_t)arr;
                uint32_t kept_bits = 0u;
                for (int32_t i = 0; i < n; i++) {
                    uint64_t item = m_ld64(m, arr32 + ((uint32_t)i << 3));
                    if (!t23_va_ok(item, 0x10ull)) {
                        kept_bits |= (umask & target_mask);
                        continue;
                    }
                    uint32_t item32 = (uint32_t)item;
                    uint32_t mb     = m_ld32(m, item32 + 0x08u);
                    if ((mb & target_mask) == 0u) continue;
                    uint32_t strip  = 0u;
                    uint32_t add    = 0u;
                    uint64_t shape  = m_ld64(m, item32);
                    if (t23_va_ok(shape, 0x10ull)) {
                        uint32_t shape32 = (uint32_t)shape;
                        uint64_t svt_pre = 0ull;
                        if (!do_refl) {
                            // Wave W.6: 1-hop fast-path when PlanarRefl is OFF!
                            // Binary-verified in main NSO: 0x041b02c8 is the UNIQUE vtable with
                            // draw_fn == 0x02ae7b10 (gsys::ModelNw::Shape), constructed exclusively
                            // by ModelUnitNW::createShape (0x02adaa50, unique to ModelUnitNW vtable
                            // 0x041af7f8 where vt+0x218 == 0x02adaa40). Skips the 4-hop
                            // shape -> mu -> vt -> vt+0x218 chase on >90% of draw-list items!
                            svt_pre = m_ld64(m, shape32);
                            if (__builtin_expect(svt_pre == 0x041b02c8ull, 1)) {
                                kept_bits |= (mb & target_mask);
                                continue;
                            }
                        }
                        uint64_t mu      = m_ld64(m, shape32 + 8u);
                        if (t23_va_ok(mu, 0x40ull)) {
                            uint32_t mu32          = (uint32_t)mu;
                            uint64_t vt            = m_ld64(m, mu32);
                            bool     is_nw         = (t23_va_ok(vt, 0x220ull) &&
                                                      m_ld64(m, (uint32_t)vt + 0x218u) == 0x02adaa40ull);
                            if (is_nw && !do_refl) {
                                // Wave W (W-E Rank #5): ModelUnitNW secondary pass bits (Outline 0x4,
                                // DepthSilhouette 0x3 w/ 0x20000010u guard, XluDepthFill 0x10,
                                // XluSeal 0x100, XluShadow 0x1000) were ALREADY stripped in 3-way SMP
                                // inside t12_mdl.c::hle_tbl2_unified! Skip redundant serial
                                // t23_nw_is_skinned + t23_nw_classify_name + 3x4 view-matrix multiply.
                                kept_bits |= (mb & target_mask);
                                continue;
                            }
                            bool     non_instanced = (m_ld64(m, mu32 + 0x10u) == 0ull);
                            uint64_t sph           = m_ld64(m, mu32 + 0x38u);
                            uint32_t sph32         = 0u;
                            float    mr            = 0.0f;
                            bool     sph_ok        = false;
                            if (t23_va_ok(sph, 0x10ull)) {
                                sph32 = (uint32_t)sph;
                                mr    = m_ldf32(m, sph32 + 12u);
                                if (isfinite(mr) && mr > 0.01f) {
                                    sph_ok = true;
                                }
                            }
                            int   pos_computed = 0;
                            int   pos_ok       = 0;
                            float d2           = 0.0f;
#define T23_ENSURE_DIST() do { \
                                if (!pos_computed) { \
                                    pos_computed = 1; \
                                    if (has_cam_dist && sph_ok) { \
                                        float _cx = m_ldf32(m, sph32 + 0u); \
                                        float _cy = m_ldf32(m, sph32 + 4u); \
                                        float _cz = m_ldf32(m, sph32 + 8u); \
                                        float _vx = fr03 + ((_cx * fr00 + _cy * fr01) + _cz * fr02); \
                                        float _vy = fr13 + ((_cx * fr10 + _cy * fr11) + _cz * fr12); \
                                        float _nz = -(fr23 + ((_cx * fr20 + _cy * fr21) + _cz * fr22)); \
                                        float _dz = _nz - cam_dist; \
                                        float _d2 = (_vx * _vx + _vy * _vy) + (_dz * _dz); \
                                        if (isfinite(_d2) && isfinite(_nz)) { \
                                            d2 = _d2; \
                                            pos_ok = 1; \
                                        } \
                                    } \
                                } \
                            } while (0)

                            if (is_nw) {
                                int name_classified = 0, is_water = 0, is_actor = 0, is_sky = 0;
                                // 1. Wave Q16 A#1: Sky-Only PlanarRefl (0x08000000u) on dense outdoor gov >= 3!
                                //    Strips ALL ModelUnitNW (static + instanced/skinned) EXCEPT Sky/Horizon/Cloud
                                //    domes (mr >= 100.0f OR name contains Sky/ParkVR/Cloud/Sun/Moon/Env).
                                //    Preserves gov < 3 behavior (static mr < 5.5f) unchanged!
                                if (do_refl && (mb & 0x08000000u) != 0u) {
                                    if (gov3) {
                                        if (!(sph_ok && mr >= 100.0f)) {
                                            t23_nw_classify_name(m, mu32, scene_epoch,
                                                                 &is_water, &is_actor, &is_sky);
                                            name_classified = 1;
                                            if (!is_sky) {
                                                strip |= 0x08000000u;
                                            }
                                        }
                                    } else if (non_instanced && sph_ok && mr < 5.5f) {
                                        strip |= 0x08000000u;
                                    }
                                }

                                // 2. Wave Q14 Rank 4 + Wave Q16 A#5: Secondary passes on static non-skinned,
                                //    non-actor ModelUnitNW (NEVER touch is_water, is_actor, or is_skinned!).
                                if (do_sec && (mb & sec_mask) != 0u) {
                                    if (non_instanced && !t23_nw_is_skinned(m, mu32)) {
                                        if (!name_classified) {
                                            t23_nw_classify_name(m, mu32, scene_epoch,
                                                                 &is_water, &is_actor, &is_sky);
                                            name_classified = 1;
                                        }
                                        if (!is_actor) {
                                            if (li == 0u) {
                                                // Outline (0x4): strip on static objects at dist_at > 8.0f (64.0f)
                                                if ((mb & 0x00000004u) != 0u) {
                                                    T23_ENSURE_DIST();
                                                    if (pos_ok) {
                                                        if (d2 > 64.0f) { // > 8.0u
                                                            strip |= 0x00000004u;
                                                        }
                                                    } else if (sph_ok && mr < 5.5f) {
                                                        strip |= 0x00000004u;
                                                    }
                                                }
                                                // Wave Q16 A#5: Full static DepthSilhouette (0x3) strip on non-water
                                                // ModelUnitNW with strict main-color safety guard + 0x1 -> 0x2 promotion!
                                                if ((mb & 0x00000003u) != 0u && !is_water) {
                                                    // CRITICAL COLOR SAFETY GUARD: NEVER leave zero main color bit!
                                                    if ((mb & 0x20000010u) != 0u) {
                                                        strip |= (mb & 0x00000003u);
                                                    } else if ((mb & 0x00000001u) != 0u) {
                                                        strip |= 0x00000001u;
                                                        add   |= 0x00000002u;
                                                    }
                                                }
                                            } else {
                                                // List 1: NEVER touch water/river/ocean/waterfall objects!
                                                if (!is_water) {
                                                    if (sph_ok && mr < 5.5f) {
                                                        strip |= (mb & 0x00001000u); // XluShadow
                                                    }
                                                    if ((mb & 0x00000110u) != 0u) {
                                                        T23_ENSURE_DIST();
                                                        if (pos_ok) {
                                                            if (d2 > 144.0f) { // > 12.0u
                                                                strip |= (mb & 0x00000110u); // XluDepthFill + XluSeal
                                                            }
                                                        } else if (sph_ok && mr < 5.5f) {
                                                            strip |= (mb & 0x00000110u);
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            } else if ((do_refl && gov3 && (mb & 0x08000000u) != 0u) ||
                                       (do_sec && (mb & sec_mask) != 0u)) {
                                // Non-ModelUnitNW custom/procedural unit: inspect shape draw callback
                                uint64_t svt     = (!do_refl) ? svt_pre : m_ld64(m, shape32);
                                uint64_t draw_fn = t23_va_ok(svt, 0x70ull)
                                                 ? m_ld64(m, (uint32_t)svt + 0x68u) : 0ull;
                                uint64_t cb_fn   = 0ull;
                                if (draw_fn == 0x02adba50ull && t23_va_ok(shape, 0x280ull)) {
                                    uint64_t cb_p = m_ld64(m, shape32 + 0x278u);
                                    if (t23_va_ok(cb_p, 0x10ull)) {
                                        uint64_t cb_vt = m_ld64(m, (uint32_t)cb_p + 8u);
                                        if (t23_va_ok(cb_vt, 8ull)) {
                                            cb_fn = m_ld64(m, (uint32_t)cb_vt);
                                        }
                                    }
                                }
                                bool is_worldfield = (cb_fn == 0x01760550ull);
                                bool is_fieldmap   = (cb_fn == 0x01667700ull);
                                bool is_water_cb   = (cb_fn >= 0x01710000ull && cb_fn < 0x01730000ull);
                                if (is_worldfield || is_fieldmap) {
                                    // Wave Q16 A#1: Sky-Only PlanarRefl strips WorldField & FieldMap in pass 6!
                                    if (do_refl && gov3 && (mb & 0x08000000u) != 0u) {
                                        strip |= 0x08000000u;
                                    }
                                    // Wave Q16 A#5 + B#7: Both WorldField (t28) and FieldMap (t12_nvn) skip
                                    // Outline (1/5) & DepthSilhouette (4) in list 0; list 1 carries
                                    // FldUnitRiver/Fall & RiverFlowFoam -> NEVER touch list 1!
                                    if (do_sec && li == 0u) {
                                        strip |= (mb & 0x00000004u);
                                        if ((mb & 0x00000003u) != 0u) {
                                            if ((mb & 0x20000010u) != 0u) {
                                                strip |= (mb & 0x00000003u);
                                            } else if ((mb & 0x00000001u) != 0u) {
                                                strip |= 0x00000001u;
                                                add   |= 0x00000002u;
                                            }
                                        }
                                    }
                                } else if (do_sec && (mb & sec_mask) != 0u &&
                                           !is_water_cb && non_instanced && sph_ok && mr < 100.0f) {
                                    // Other static non-water localized custom units (mr < 100.0f)
                                    if (li == 0u) {
                                        // Wave Q16 A#5: Full DepthSilhouette strip with color safety guard!
                                        if ((mb & 0x00000003u) != 0u) {
                                            if ((mb & 0x20000010u) != 0u) {
                                                strip |= (mb & 0x00000003u);
                                            } else if ((mb & 0x00000001u) != 0u) {
                                                strip |= 0x00000001u;
                                                add   |= 0x00000002u;
                                            }
                                        }
                                        if ((mb & 0x00000004u) != 0u) {
                                            T23_ENSURE_DIST();
                                            if (pos_ok && d2 > 81.0f) { // > 9.0u
                                                strip |= 0x00000004u;
                                            }
                                        }
                                    } else if ((mb & 0x00000110u) != 0u) {
                                        T23_ENSURE_DIST();
                                        if (pos_ok && d2 > 225.0f) { // > 15.0u
                                            strip |= (mb & 0x00000110u);
                                        }
                                    }
                                }
                            }
#undef T23_ENSURE_DIST
                        }
                    }
                    if (strip != 0u || add != 0u) {
                        mb = (mb & ~strip) | add;
                        m_st32(m, item32 + 0x08u, mb);
                    }
                    kept_bits |= (mb & target_mask);
                }
                uint32_t new_umask = (umask & ~target_mask) | kept_bits;
                if (new_umask != umask) {
                    m_st32(m, dl + 0x1cu, new_umask);
                }
            }
        }
    }
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    if (m_ld8(m, view + 8u) == 0u && acnh_perf_opaque_2d_overlay_active()) {
        // Wave W.4: Opaque full-screen 2D overlay covers 100% of view 0 (run_post_gbuf == 0) —
        // skip PlanarRefl (0x02b1eb10); if water is visible, bind gsys slot-13 BLACK fallback
        // texture so even a Frame-0 menu-close never samples a stale DynTex pointer!
        if (m_ld64(m, obj46f8 + 0x420u) != 0ull &&
            (m_ld8(m, view + 0x401u) & 0x20u) != 0u) {
            c->x[0] = (uint64_t)view;
            c->x[1] = 13ull;
            t23_call(c, ACNH_PERF_VA_VIEW_SET_FALLBACK_TEX, 0x02af1770ull);
        }
    } else
#endif
    {
        c->x[0] = (uint64_t)obj46f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b1eb10ull, 0x02af1770ull);
    }

    t23_cb55d8(c, scene, ctx, view, 0x40u, 0u, 0x02af17a8ull);

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    t23_call(c, 0x02afee50ull, 0x02af17b8ull);
    uint32_t w26 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    T23_DIRECT_CALL(c, hle_game_02afef70, 0x02afef70ull, 0x02af17ccull);
    uint32_t w0_ef = (uint32_t)c->x[0];

    uint32_t w21 = 0u;
    uint32_t run_post_gbuf = 0u;

    if ((w26 & 1u) != 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        T23_DIRECT_CALL(c, hle_game_02aff120, 0x02aff120ull, 0x02af17e0ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 2u, 0x02af1818ull);

        if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x770u) != 0u) {
            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02aff240, 0x02aff240ull, 0x02af1834ull);
        }

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        T23_DIRECT_CALL(c, hle_game_02aff320, 0x02aff320ull, 0x02af1844ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 3u, 0x02af187cull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        t23_call_02affd70(c, 0x02af1888ull);

        if ((c->x[0] & 1ull) != 0ull) {
            if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                T23_DIRECT_CALL(c, hle_game_02aff540, 0x02aff540ull, 0x02af18a8ull);
            }

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)obj46f8;
            T23_DIRECT_CALL(c, hle_game_02aff650, 0x02aff650ull, 0x02af18bcull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 4u, 0x02af18f4ull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            t23_call(c, 0x02b26150ull, 0x02af190cull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            t23_call(c, 0x02b26ad0ull, 0x02af1920ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)obj15f8;
            T23_DIRECT_CALL(c, hle_game_02aff870, 0x02aff870ull, 0x02af1934ull);

            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)view;
            t23_call(c, 0x02b26ca0ull, 0x02af1940ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 6u, 0x02af1978ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02aff9b0, 0x02aff9b0ull, 0x02af1988ull);

            uint32_t db8 = m_ldp32(m, p_db8);
            if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
                (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
                (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
                c->x[0] = (uint64_t)db8;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                c->x[3] = (uint64_t)x27;
                c->x[4] = 2ull;
                t23_call_02b52cd0(c, 0x02af217cull);
            }

            w21 = 1u;
            run_post_gbuf = 1u;
        } else {
            t23_cb55d8(c, scene, ctx, view, 0x40u, 1u, 0x02af1a10ull);

            if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)view;
                c->x[3] = 0ull;
                T23_DIRECT_CALL(c, hle_game_02affa20, 0x02affa20ull, 0x02af1a30ull);
            }

            t23_cb55d8(c, scene, ctx, view, 0x40u, 7u, 0x02af1a68ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02affb30, 0x02affb30ull, 0x02af1a78ull);

            w21 = 0u;
            run_post_gbuf = 1u;
        }
    } else if ((w0_ef & 1u) != 0u) {
        t23_cb55d8(c, scene, ctx, view, 0x40u, 7u, 0x02af1a68ull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        T23_DIRECT_CALL(c, hle_game_02affb30, 0x02affb30ull, 0x02af1a78ull);

        w21 = 0u;
        run_post_gbuf = 1u;
    } else {
        w21 = 0u;
        run_post_gbuf = 0u;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    bool view0_3d_noted = false;
    if (m_ld8(m, view + 8u) == 0u) {
        bool has_v0_3d = (run_post_gbuf != 0u);
        if (!has_v0_3d && (m_ld8(m, view + 0x0au) & 2u) == 0u) {
            // Wave W7 (Scout A4 fix): When run_post_gbuf == 0u, ONLY treat ZPrePass as a
            // real view-0 3D draw if Selectable ZPrePass (cfg+0x1100 != 0, which returns
            // w0_ef=0) actually ran AND list 0 has draw items matching its 0x400040u mask
            // (never from static scene/view flags alone — prevents unlatching
            // ACNH_PF_OPAQUE_2D_OVERLAY on Nook Miles!). Standard ZPrePass (cfg+0x1100==0)
            // sets run_post_gbuf=1 when it runs and skips cleanly when skipped, while
            // Forward-Opaque scenes still fire via mask 0x20000000u below.
            uint32_t zcfg = m_ldp32(m, x24 + 8u);
            if (m_ld8(m, zcfg + 0x570u) != 0u &&
                (m_ld8(m, view + 0x3c8u) & 0x10u) != 0u &&
                m_ld8(m, zcfg + 0x1100u) != 0u &&
                t23_inline_02b08c20(m, view, 0, 0x400040u) != 0u) {
                has_v0_3d = true;
            }
        }
        if (has_v0_3d) {
            // Wave W.4 + Wave W5.7 + Wave W7: Feed view-0 real 3D draw detector & trigger instant
            // Frame-0 wake the moment an opaque 2D menu (e.g. Nook Miles / cSonkatsuResultMain) closes!
            acnh_perf_note_view0_3d_draw();
            view0_3d_noted = true;
        }
    }
#endif

    t23_cb55d8(c, scene, ctx, view, 0x40u, 8u, 0x02af1ab8ull);

    if (run_post_gbuf != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q10 (Cut Q10-1A): Join Core-2 DepthShadow strictly BEFORE 0x02b19a00 (reads
        // ds_obj shadow matrices/textures), 0x02a6ddc0(ds_obj+0x380), and 0x02b265b0 (ShadowMask),
        // committing its DL at cur_key + 1 and freeing Core 2 for 3-way Opaque/Xlu draws below!
        t22_join_depth_shadow_c2_if_active(c);
#endif
        if ((w21 & 1u) == 0u) {
            c->x[0] = (uint64_t)(scene + 0x2f30u);
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)obj15f8;
            t23_call(c, 0x02b19a00ull, 0x02af1ae4ull);
        }

        uint32_t vid_b = (uint32_t)m_ld8(m, view + 8u);
        if (t23_inline_02b26e90(m, obj15f8) != 0u &&
            (m_ld32(m, scene + 0x1b48u) & (1u << (vid_b & 31u))) != 0u) {
            uint32_t vid2    = (uint32_t)m_ld8(m, view + 8u);
            uint32_t arr_a78 = m_ldp32(m, scene + 0x1a78u);
            uint32_t cap_a70 = m_ld32(m, scene + 0x1a70u);
            uint32_t ent     = (cap_a70 > vid2) ? (arr_a78 + vid2 * 0x1010u) : arr_a78;
            c->x[0] = (uint64_t)(ent + 0x380u);
            t23_call(c, 0x02a6ddc0ull, 0x02af1b38ull);
        }

        t23_cb55d8(c, scene, ctx, view, 0x40u, 9u, 0x02af1b70ull);

        c->x[0] = (uint64_t)obj46f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x27;
        t23_call(c, 0x02b1da80ull, 0x02af1b88ull);

        c->x[0] = (uint64_t)x27;
        c->x[1] = (uint64_t)m_ld8(m, view + 8u);
        c->x[2] = 0x20000ull;
        t23_call(c, 0x02b47050ull, 0x02af1b98ull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 0xau, 0x02af1bd0ull);

        if (t23_inline_02b1d4b0(m, obj46f8) != 0u) {
            uint32_t p4b38 = m_ldp32(m, scene + 0x4b38u);
            uint32_t vid3  = (uint32_t)m_ld8(m, view + 8u);
            uint32_t cap18 = m_ld32(m, p4b38 + 0x18u);
            uint32_t arr20 = m_ldp32(m, p4b38 + 0x20u);
            uint32_t ent   = (cap18 > vid3) ? (arr20 + vid3 * 0x9b8u) : arr20;
            c->x[0] = (uint64_t)obj46f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)(ent + 0x2b0u);
            t23_call(c, 0x02b1ebb0ull, 0x02af2148ull);
        }

        if ((m_ld8(m, view + 0x401u) & 2u) == 0u) {
            c->x[0] = (uint64_t)x27;
            c->x[1] = (uint64_t)m_ld8(m, view + 8u);
            c->x[2] = 4ull;
            t23_call(c, 0x02b47050ull, 0x02af2160ull);
        }

        if ((w21 & 1u) == 0u) {
            c->x[0] = (uint64_t)obj15f8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            t23_call(c, 0x02b26ad0ull, 0x02af1bfcull);
        }

        c->x[0] = (uint64_t)obj15f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        c->x[3] = (uint64_t)x27;
        T23_CALL_WEAK(c, hle_game_02b265b0, 0x02b265b0ull, 0x02af1c10ull);

        if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x610u) != 0u) {
            uint32_t obj2f30 = scene + 0x2f30u;
            c->x[0] = (uint64_t)obj2f30;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = (uint64_t)obj15f8;
            t23_call(c, 0x02b193f0ull, 0x02af1c3cull);

            if (m_ld8(m, m_ldp32(m, scene + 0x2f38u) + 0x5f0u) != 0u) {
                uint32_t p1a28  = m_ldp32(m, scene + 0x1a28u);
                uint32_t vid4   = (uint32_t)m_ld8(m, view + 8u);
                uint32_t arr1d8 = m_ldp32(m, p1a28 + 0x1d8u);
                uint32_t cap1d0 = m_ld32(m, p1a28 + 0x1d0u);
                uint32_t ent    = (cap1d0 > vid4) ? (arr1d8 + vid4 * 0x13e8u) : arr1d8;
                c->x[0] = (uint64_t)obj2f30;
                c->x[1] = (uint64_t)ctx;
                c->x[2] = (uint64_t)vid4;
                c->x[3] = (uint64_t)x27;
                c->x[4] = (uint64_t)p1a28;
                c->x[5] = (uint64_t)(ent + 0xfa8u);
                t23_call(c, 0x02b19750ull, 0x02af1c7cull);
            }
        }

        c->x[0] = (uint64_t)obj46f8;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b1dbd0ull, 0x02af1c8cull);

        t23_cb55d8(c, scene, ctx, view, 0x40u, 0xbu, 0x02af1cc8ull);

        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        T23_DIRECT_CALL(c, hle_game_02affd10, 0x02affd10ull, 0x02af1cd4ull);

        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02affcb0, 0x02affcb0ull, 0x02af1cf8ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 0xcu, 0x02af1d30ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02affdd0, 0x02affdd0ull, 0x02af1d40ull);

            t23_cb55d8(c, scene, ctx, view, 0x40u, 0xdu, 0x02af1d78ull);

            c->x[0] = (uint64_t)x24;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            T23_DIRECT_CALL(c, hle_game_02affe40, 0x02affe40ull, 0x02af1d88ull);
        }
    }

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    T23_CALL_WEAK(c, hle_game_02adf330, 0x02adf330ull, 0x02af1d94ull);

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x710u) != 0u) {
        if ((m_ld8(m, scene + 0x55eeu) & 1u) != 0u) {
            m_st32(m, sp32 + 0x98u, 0x20000200u);
        }
        uint32_t mask98 = m_ld32(m, sp32 + 0x98u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (t23_inline_02b08c20(m, view, 0, mask98) != 0u)
#endif
        {
#ifndef GAME_HOT_HLE_STANDALONE
            if (!view0_3d_noted && m_ld8(m, view + 8u) == 0u &&
                (m_ld8(m, view + 0x0au) & 2u) == 0u &&
                (mask98 == 0x20000000u ||
                 t23_inline_02b08c20(m, view, 0, 0x20000000u) != 0u)) {
                // Wave W5.7 + Wave W7: Account for Forward Opaque (0x20000000) view-0 3D draws
                // even when both GBuffer and ZPrePass are disabled/skipped on this view!
                acnh_perf_note_view0_3d_draw();
                view0_3d_noted = true;
            }
#endif
            uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp32 + 0x20u, str_vt);
            m_st64(m, sp32 + 0x28u, 0x039b83c9ull);

            // Inlined 0x02b08c60(view, 0) + 0x02adcf00(...)
            uint64_t x2_res = m_ld64(m, view + 0x3e8u);
            m_st32(m, sp32, 0xffffu);
            t23_inline_02adcf00(m, sp32 + 0x30u, 0x039b83c9ull, x2_res,
                                mask98, 0u, 0u, 0u, 0x01000040u, 0xffffu);

            m_st32(m, sp32 + 0x70u, 1u);
            c->x[0] = (uint64_t)view;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)(sp32 + 0x30u);
            t23_call_02adea80(c, 0x02af1e24ull);
        }
    }

    if (w21 != 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)view;
        c->x[2] = (uint64_t)obj46f8;
        T23_DIRECT_CALL(c, hle_game_02affec0, 0x02affec0ull, 0x02af1e38ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (t23_inline_02b08c20(m, view, 0, 4u) != 0u)
#endif
    {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        T23_CALL_WEAK(c, hle_game_02b00000, 0x02b00000ull, 0x02af1e48ull);
    }

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x750u) != 0u
#ifndef GAME_HOT_HLE_STANDALONE
        && t23_inline_02b08c20(m, view, 0, 1u) != 0u
#endif
    ) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x039a3f15ull, 0u, 1u, 4u, 2u, 0x02af1ea8ull);
    }
    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x710u) != 0u
#ifndef GAME_HOT_HLE_STANDALONE
        && t23_inline_02b08c20(m, view, 0, 3u) != 0u
#endif
    ) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x0398b6beull, 0u, 3u, 0u, 0x40u, 0x02af1f08ull);
    }
    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x7d0u) != 0u
#ifndef GAME_HOT_HLE_STANDALONE
        && t23_inline_02b08c20(m, view, 1, 0x10u) != 0u
#endif
    ) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x0394b92aull, 1u, 0x10u, 0u, 0x40u, 0x02af1f68ull);
    }

    if ((run_post_gbuf & 1u) == 0u) {
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        T23_DIRECT_CALL(c, hle_game_02affbc0, 0x02affbc0ull, 0x02af1f7cull);
    }

    if (m_ld8(m, m_ldp32(m, scene + 0x118u) + 0x770u) != 0u
#ifndef GAME_HOT_HLE_STANDALONE
        && t23_inline_02b08c20(m, view, 1, 0x100u) != 0u
#endif
    ) {
        t23_call_02b08c70(c, sp32, view, ctx, 0x039ad5d2ull, 1u, 0x100u, 0u, 0x60u, 0x02af1fdcull);
    }

    uint32_t obj4f30 = m_ldp32(m, scene + 0x4f30u);
    if (obj4f30 != 0u) {
        c->x[0] = (uint64_t)obj4f30;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = (uint64_t)view;
        t23_call(c, 0x02b0a3f0ull, 0x02af1ff0ull);
    }

    uint32_t cb60 = m_ldp32(m, scene + 0x55d8u);
    if (cb60 != 0u) {
        uint32_t arr110 = m_ldp32(m, scene + 0x110u);
        uint32_t cap108 = m_ld32(m, scene + 0x108u);
        uint32_t x4     = (cap108 > view_idx)
            ? (uint32_t)((int64_t)arr110 + (int64_t)(int32_t)view_idx * 0x430LL)
            : arr110;
        uint64_t fn = m_ld64(m, m_ldp32(m, cb60) + 0x60u);
        c->x[0] = (uint64_t)cb60;
        c->x[1] = (uint64_t)ctx;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)scene;
        c->x[4] = (uint64_t)x4;
        t23_call(c, fn, 0x02af202cull);
    }

    c->x[0] = (uint64_t)x24;
    c->x[1] = (uint64_t)view;
    T23_DIRECT_CALL(c, hle_game_02afff80, 0x02afff80ull, 0x02af2038ull);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q10 (Cut Q10-1A): Ensure Core-2 DepthShadow is joined before ShadowMask/DepthShadow
    // release on the single-RT Forward (run_post_gbuf == 0) path as well (1-load no-op if joined).
    t22_join_depth_shadow_c2_if_active(c);
#endif
    c->x[0] = (uint64_t)obj15f8;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02b26a80ull, 0x02af204cull);

    c->x[0] = (uint64_t)obj15f8;
    c->x[1] = (uint64_t)view;
    t23_call(c, 0x02b26ca0ull, 0x02af2058ull);

    t23_cb55d8(c, scene, ctx, view, 0x40u, 0xeu, 0x02af2090ull);

    c->x[0] = (uint64_t)obj46f8;
    c->x[1] = (uint64_t)ctx;
    c->x[2] = (uint64_t)view;
    c->x[3] = (uint64_t)x27;
    t23_call(c, 0x02b1eef0ull, 0x02af20a4ull);

    c->x[0] = (uint64_t)view;
    c->x[1] = (uint64_t)ctx;
    T23_CALL_WEAK(c, hle_game_02adf330, 0x02adf330ull, 0x02af20b0ull);

    {
        uint32_t db8 = m_ldp32(m, p_db8);
        if (m_ld8(m, m_ldp32(m, db8 + 0x18u) + 0x59u) != 0u &&
            (m_ld8(m, db8 + 0x39cu) & 0x80u) == 0u &&
            (m_ld8(m, view + 0x3c9u) & 2u) != 0u &&
            (m_ld8(m, m_ldp32(m, view + 0x3d0u) + 0xd49u) & 1u) != 0u) {
            c->x[0] = (uint64_t)db8;
            c->x[1] = (uint64_t)ctx;
            c->x[2] = (uint64_t)view;
            c->x[3] = (uint64_t)x27;
            c->x[4] = 1ull;
            t23_call_02b52cd0(c, 0x02af20f0ull);
        }
    }

    c->sp = orig_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t23_gsys_table[] = {
    { 0x02ab78e0u, hle_game_02ab78e0, "game_02ab78e0_gsys_Model_calcMtxUnitOnly" },
    { 0x02ab7990u, hle_game_02ab7990, "game_02ab7990_gsys_Model_calcMtxUnit_" },
    { 0x02ab7c60u, hle_game_02ab7c60, "game_02ab7c60_gsys_Model_calcMtx" },
    { 0x02b4e5c0u, hle_game_02b4e5c0, "game_02b4e5c0_ModelScene_invokeCalcFrame" },
    { 0x02af2670u, hle_game_02af2670, "game_02af2670_gsys_ModelScene_matPrep" },
    { 0x02aef0e0u, hle_game_02aef0e0, "game_02aef0e0_gsys_ModelScene_visPrep" },
    { 0x02af1670u, hle_game_02af1670, "game_02af1670_gsys_ModelScene_drawView" },
    { 0x02afef70u, hle_game_02afef70, "game_02afef70_gsys_ModelScene_drawZPrePass" },
    { 0x02aff100u, hle_game_02aff100, "game_02aff100_gsys_ModelScene_isZPrePassEnabled" },
    { 0x02aff120u, hle_game_02aff120, "game_02aff120_gsys_ModelScene_drawGBufferOpa" },
    { 0x02aff240u, hle_game_02aff240, "game_02aff240_gsys_ModelScene_drawGBufferXluSeal" },
    { 0x02aff320u, hle_game_02aff320, "game_02aff320_gsys_ModelScene_drawGBufferDecal" },
    { 0x02aff540u, hle_game_02aff540, "game_02aff540_gsys_ModelScene_drawGBufferXlu" },
    { 0x02aff650u, hle_game_02aff650, "game_02aff650_gsys_ModelScene_resolveGBufferLighting" },
    { 0x02aff870u, hle_game_02aff870, "game_02aff870_gsys_ModelScene_drawPostGBufferXlu" },
    { 0x02aff9b0u, hle_game_02aff9b0, "game_02aff9b0_gsys_ModelScene_finishGBufferPass" },
    { 0x02affa20u, hle_game_02affa20, "game_02affa20_gsys_ModelScene_drawForwardPass" },
    { 0x02affb30u, hle_game_02affb30, "game_02affb30_gsys_ModelScene_finishForwardPass" },
    { 0x02affbc0u, hle_game_02affbc0, "game_02affbc0_gsys_ModelScene_bindMainColorTarget" },
    { 0x02affcb0u, hle_game_02affcb0, "game_02affcb0_gsys_ModelScene_beginXluShadowPass" },
    { 0x02affd10u, hle_game_02affd10, "game_02affd10_gsys_ModelScene_isXluShadowReady" },
    { 0x02affdd0u, hle_game_02affdd0, "game_02affdd0_gsys_ModelScene_drawXluShadowPass" },
    { 0x02affe40u, hle_game_02affe40, "game_02affe40_gsys_ModelScene_endXluShadowPass" },
    { 0x02affec0u, hle_game_02affec0, "game_02affec0_gsys_ModelScene_releaseGBufferTextures" },
    { 0x02afff80u, hle_game_02afff80, "game_02afff80_gsys_ModelScene_endViewFlags" },
    { 0x02afffa0u, hle_game_02afffa0, "game_02afffa0_gsys_ModelScene_beginViewMatPrep" },
};

const uint32_t g_game_hot_hle_t23_gsys_count = (uint32_t)(
    sizeof(g_game_hot_hle_t23_gsys_table) / sizeof(g_game_hot_hle_t23_gsys_table[0]));

const GameHotHleEntry *game_hot_hle_t23_gsys_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t23_gsys_count;
    }
    return g_game_hot_hle_t23_gsys_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t23_gsys_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t23_gsys_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t23_gsys_table[i].guest_pc,
                     g_game_hot_hle_t23_gsys_table[i].fn,
                     g_game_hot_hle_t23_gsys_table[i].name);
    }
}
#endif
