// Native C HLE implementations of Tier-35 (Wave F Eng 3) ACNH v1.0.0 Shared
// Human/NPC/Player/ModelCallback/Fish/PutItem/Critter/XLink/Camera P2/P3 Pack.
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO unintended FMA (-ffp-contract=off + pragma FP_CONTRACT OFF); explicit fmaf() used ONLY
// where ARM64 guest emits fused fmla/fmadd/fmsub/fnmadd/fnmsub for 0-ULP IEEE single-precision parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "rt.h"
#ifdef __WIIU__
#include "wiiu_platform.h"
#endif
// Weak fallback definitions for cross-TU direct C HLE calls (0 undefined weak relocs!).
// Overridden automatically at link time by strong definitions in sibling HLE TUs.
#define T35_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { guest_call(c, (pc_u64)); }

T35_WEAK_FALLBACK(hle_game_01001bf0, 0x01001bf0ull)
T35_WEAK_FALLBACK(hle_game_0101adc0, 0x0101adc0ull)
T35_WEAK_FALLBACK(hle_game_0101c360, 0x0101c360ull)
T35_WEAK_FALLBACK(hle_game_0101c3a0, 0x0101c3a0ull)
T35_WEAK_FALLBACK(hle_game_0101c520, 0x0101c520ull)
T35_WEAK_FALLBACK(hle_game_0101cb70, 0x0101cb70ull)
T35_WEAK_FALLBACK(hle_game_0101cbd0, 0x0101cbd0ull)
T35_WEAK_FALLBACK(hle_game_0102e380, 0x0102e380ull)
T35_WEAK_FALLBACK(hle_game_0103fe00, 0x0103fe00ull)
T35_WEAK_FALLBACK(hle_game_0103fef0, 0x0103fef0ull)
T35_WEAK_FALLBACK(hle_game_01044020, 0x01044020ull)
T35_WEAK_FALLBACK(hle_game_01046c90, 0x01046c90ull)
T35_WEAK_FALLBACK(hle_game_01046e10, 0x01046e10ull)
T35_WEAK_FALLBACK(hle_game_01058f00, 0x01058f00ull)
T35_WEAK_FALLBACK(hle_game_010827a0, 0x010827a0ull)
T35_WEAK_FALLBACK(hle_game_01186d10, 0x01186d10ull)
T35_WEAK_FALLBACK(hle_game_0118ba40, 0x0118ba40ull)
T35_WEAK_FALLBACK(hle_game_0152b260, 0x0152b260ull)
T35_WEAK_FALLBACK(hle_game_0152b280, 0x0152b280ull)
T35_WEAK_FALLBACK(hle_game_0152b3e0, 0x0152b3e0ull)
T35_WEAK_FALLBACK(hle_game_017bc0b0, 0x017bc0b0ull)
T35_WEAK_FALLBACK(hle_game_017bccf0, 0x017bccf0ull)
T35_WEAK_FALLBACK(hle_game_017be620, 0x017be620ull)
T35_WEAK_FALLBACK(hle_game_017be9c0, 0x017be9c0ull)
T35_WEAK_FALLBACK(hle_game_017caf10, 0x017caf10ull)
T35_WEAK_FALLBACK(hle_game_017cc070, 0x017cc070ull)
T35_WEAK_FALLBACK(hle_game_017cf9a0, 0x017cf9a0ull)
T35_WEAK_FALLBACK(hle_game_017d04a0, 0x017d04a0ull)
T35_WEAK_FALLBACK(hle_game_017d2520, 0x017d2520ull)
T35_WEAK_FALLBACK(hle_game_017d4130, 0x017d4130ull)
T35_WEAK_FALLBACK(hle_game_017e58c0, 0x017e58c0ull)
T35_WEAK_FALLBACK(hle_game_01c8a750, 0x01c8a750ull)
T35_WEAK_FALLBACK(hle_game_01c8a760, 0x01c8a760ull)
T35_WEAK_FALLBACK(hle_game_01c8a880, 0x01c8a880ull)
T35_WEAK_FALLBACK(hle_game_01c8b1f0, 0x01c8b1f0ull)
T35_WEAK_FALLBACK(hle_game_01c8e3b0, 0x01c8e3b0ull)
T35_WEAK_FALLBACK(hle_game_01da3fc0, 0x01da3fc0ull)
T35_WEAK_FALLBACK(hle_game_01da4020, 0x01da4020ull)
T35_WEAK_FALLBACK(hle_game_01dd5bf0, 0x01dd5bf0ull)
T35_WEAK_FALLBACK(hle_game_01e66950, 0x01e66950ull)
T35_WEAK_FALLBACK(hle_game_01e8be40, 0x01e8be40ull)
T35_WEAK_FALLBACK(hle_game_026500d0, 0x026500d0ull)
T35_WEAK_FALLBACK(hle_game_02650550, 0x02650550ull)
T35_WEAK_FALLBACK(hle_game_02665ea0, 0x02665ea0ull)
T35_WEAK_FALLBACK(hle_game_0298b400, 0x0298b400ull)
T35_WEAK_FALLBACK(hle_game_02990780, 0x02990780ull)
T35_WEAK_FALLBACK(hle_game_029a2a80, 0x029a2a80ull)
T35_WEAK_FALLBACK(hle_game_029a2a90, 0x029a2a90ull)
T35_WEAK_FALLBACK(hle_game_02ab6ad0, 0x02ab6ad0ull)
T35_WEAK_FALLBACK(hle_game_02f449b0, 0x02f449b0ull)
T35_WEAK_FALLBACK(hle_game_02f48a10, 0x02f48a10ull)
T35_WEAK_FALLBACK(hle_game_02f48b50, 0x02f48b50ull)
T35_WEAK_FALLBACK(hle_game_02f48d30, 0x02f48d30ull)
T35_WEAK_FALLBACK(hle_game_02f48ed0, 0x02f48ed0ull)
T35_WEAK_FALLBACK(hle_game_02f49150, 0x02f49150ull)
T35_WEAK_FALLBACK(hle_game_02f4eaa0, 0x02f4eaa0ull)
T35_WEAK_FALLBACK(hle_game_02f4f400, 0x02f4f400ull)
T35_WEAK_FALLBACK(hle_game_02f4f6d0, 0x02f4f6d0ull)
T35_WEAK_FALLBACK(hle_game_02f56d70, 0x02f56d70ull)
T35_WEAK_FALLBACK(hle_game_02f57750, 0x02f57750ull)
T35_WEAK_FALLBACK(hle_game_02f577f0, 0x02f577f0ull)
T35_WEAK_FALLBACK(hle_game_02f57a20, 0x02f57a20ull)
T35_WEAK_FALLBACK(hle_game_02f57fe0, 0x02f57fe0ull)
T35_WEAK_FALLBACK(hle_game_02f58110, 0x02f58110ull)
// Wave I T43 Villager P2/P3 & T34 A2 hot callees
T35_WEAK_FALLBACK(hle_game_01c1e950, 0x01c1e950ull)
T35_WEAK_FALLBACK(hle_game_01cc1b00, 0x01cc1b00ull)
T35_WEAK_FALLBACK(hle_game_01bc5b00, 0x01bc5b00ull)
T35_WEAK_FALLBACK(hle_game_01e669c0, 0x01e669c0ull)
T35_WEAK_FALLBACK(hle_game_01e669e0, 0x01e669e0ull)
T35_WEAK_FALLBACK(hle_game_01e669b0, 0x01e669b0ull)
T35_WEAK_FALLBACK(hle_game_01e76cd0, 0x01e76cd0ull)
T35_WEAK_FALLBACK(hle_game_01e6f120, 0x01e6f120ull)
T35_WEAK_FALLBACK(hle_game_01e66810, 0x01e66810ull)
T35_WEAK_FALLBACK(hle_game_01c8ccb0, 0x01c8ccb0ull)
T35_WEAK_FALLBACK(hle_game_0103fa40, 0x0103fa40ull)
T35_WEAK_FALLBACK(hle_game_0103fcc0, 0x0103fcc0ull)
T35_WEAK_FALLBACK(hle_game_01034ad0, 0x01034ad0ull)
T35_WEAK_FALLBACK(hle_game_01034f20, 0x01034f20ull)
T35_WEAK_FALLBACK(hle_game_01a9f670, 0x01a9f670ull)
// Wave J T44 / T38 / T23 / T12 cross-TU direct C HLEs
T35_WEAK_FALLBACK(hle_game_01198cd0, 0x01198cd0ull)
T35_WEAK_FALLBACK(hle_game_01a9c3a0, 0x01a9c3a0ull)
T35_WEAK_FALLBACK(hle_game_014ddf40, 0x014ddf40ull)
T35_WEAK_FALLBACK(hle_game_02f4fa60, 0x02f4fa60ull)
T35_WEAK_FALLBACK(hle_game_02f46bc0, 0x02f46bc0ull)
T35_WEAK_FALLBACK(hle_game_02f518b0, 0x02f518b0ull)
T35_WEAK_FALLBACK(hle_game_02f56a30, 0x02f56a30ull)
// Wave J J2-E.4 PutItem P3 tiny callees (strong defs in t44_amc_hot.c)
T35_WEAK_FALLBACK(hle_game_0152ba70, 0x0152ba70ull)
T35_WEAK_FALLBACK(hle_game_01aaf8b0, 0x01aaf8b0ull)
T35_WEAK_FALLBACK(hle_game_0163d140, 0x0163d140ull)
T35_WEAK_FALLBACK(hle_game_0165d910, 0x0165d910ull)
T35_WEAK_FALLBACK(hle_game_0163e940, 0x0163e940ull)
T35_WEAK_FALLBACK(hle_game_0152c0e0, 0x0152c0e0ull)
T35_WEAK_FALLBACK(hle_game_0161cbf0, 0x0161cbf0ull)
T35_WEAK_FALLBACK(hle_game_01aa9310, 0x01aa9310ull)
T35_WEAK_FALLBACK(hle_game_01880cb0, 0x01880cb0ull)
// Wave L WL-P23-2d: direct-wire sead::CriticalSection lock/unlock in hle_game_014be250
T35_WEAK_FALLBACK(hle_sead_cs_lock,   0x029a25a0ull)
T35_WEAK_FALLBACK(hle_sead_cs_unlock, 0x029a25c0ull)
// Wave Q12: direct-wire hle_game_01dd7d50 (strong def in t41_amc_p23_hot.c) in hle_game_01da7b20
T35_WEAK_FALLBACK(hle_game_01dd7d50,  0x01dd7d50ull)
#undef T35_WEAK_FALLBACK
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Wave J J2-E.2b + J2-E.4: Weak fallbacks for perf hooks & core index
// (strong definitions in acnh_perf_hooks.c / wiiu_platform.c; zero undefined weak relocs!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_throttle_onscreen_npc_secondary(
    uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    (void)cadence;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_offscreen_cosmetic_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_offscreen_main_cosmetic_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_distant_onscreen_villager(
    const uint8_t *mem, uint64_t actor_va, float min_dist) {
    (void)mem;
    (void)actor_va;
    (void)min_dist;
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) bool acnh_perf_villager_bg_15hz_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags, bool allow_moving) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    (void)allow_moving;
    return false;
}
__attribute__((weak)) bool acnh_perf_villager_mode_a_skipped(uint64_t actor_va) {
    (void)actor_va;
    return false;
}
__attribute__((weak)) bool acnh_perf_outdoor_dialogue_ev_active(void) { return false; }

#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
ACNH_ALWAYS_INLINE void t35_bucket_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
ACNH_ALWAYS_INLINE void t35_bucket_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }
#else
static volatile uint32_t s_t35_standalone_locks[64];
static inline void t35_bucket_lock(uint32_t bucket) {
    volatile uint32_t *lk = &s_t35_standalone_locks[bucket & 63u];
    while (__atomic_exchange_n(lk, 1u, __ATOMIC_ACQUIRE) != 0u) {
    }
}
static inline void t35_bucket_unlock(uint32_t bucket) {
    __atomic_store_n(&s_t35_standalone_locks[bucket & 63u], 0u, __ATOMIC_RELEASE);
}
#endif

ACNH_ALWAYS_INLINE int t35_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_GUEST_VA_OK)
    if (__builtin_expect(len > 0xffffffffull, 0)) return 0;
    return guest_va_ok(va, (uint32_t)len);
#elif !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t35_core_idx(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t35_heap_epoch(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(ACNH_RT_HAS_HEAP_EPOCH)
    return rt_heap_destroy_epoch();
#else
    return 1u;
#endif
}

ACNH_ALWAYS_INLINE bool t35_ev_active(const uint8_t *m) {
    if (!t35_va_ok(0x042d3d98ull, 8ull)) return false;
    uint64_t efm_slot = le_ld64_off(m, 0x042d3d98u);
    if (!t35_va_ok(efm_slot, 8ull)) return false;
    uint64_t efm = le_ld64_off(m, (uint32_t)efm_slot);
    if (!t35_va_ok(efm, 0x1da8ull)) return false;
    return (le_ld64_off(m, (uint32_t)efm + 0x1da0u) != 0ull);
}

// Wave Q17: Per-core Player P3 strictly-flat-ground tracker for hle_game_01da7b20
// (mirrors t12_sys.c s_player_walk_flat semantics; wakes at 30 Hz on ANY slope/stairs/bridge/jump/water/ev/cut!)
typedef struct T35PlayerWalkFlat {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       p3_owner_va;
    uint32_t       p3_xf_va;
    uint32_t       p3_act_st;
    uint32_t       p3_last_py_bits;
    float          p3_last_gnd_y;
    uint32_t       p3_last_frame;
    uint32_t       p3_flat_streak;
} T35PlayerWalkFlat;

static T35PlayerWalkFlat s_player_walk_flat[4] __attribute__((aligned(64)));
#endif

// Forward declarations for intra-TU direct HLE calls and table export
// Batch 1: ModelCallback COLD wrappers (12 PCs)
void hle_game_01040f00(Cpu *c);
void hle_game_02f48880(Cpu *c);
void hle_game_02f485d0(Cpu *c);
void hle_game_02f485e0(Cpu *c);
void hle_game_02f48500(Cpu *c);
void hle_game_01048580(Cpu *c);
void hle_game_02f4e4f0(Cpu *c);
void hle_game_02f55e20(Cpu *c);
void hle_game_02f55f40(Cpu *c);
void hle_game_02f29d90(Cpu *c);
void hle_game_018047d0(Cpu *c);
void hle_game_02ab6b50(Cpu *c);
// Batch 2: HumanModel P2 COLD bombs & leaves (25 PCs)
void hle_game_017d36d0(Cpu *c);
void hle_game_017d4000(Cpu *c);
void hle_game_02f29820(Cpu *c);
void hle_game_02f29b60(Cpu *c);
void hle_game_02f29c70(Cpu *c);
void hle_game_02f29fb0(Cpu *c);
void hle_game_01805fc0(Cpu *c);
void hle_game_01805630(Cpu *c);
void hle_game_018055b0(Cpu *c);
void hle_game_01806040(Cpu *c);
void hle_game_01047040(Cpu *c);
void hle_game_01047060(Cpu *c);
void hle_game_01046dc0(Cpu *c);
void hle_game_01046f20(Cpu *c);
void hle_game_017d1030(Cpu *c);
void hle_game_017d3620(Cpu *c);
void hle_game_01a9c290(Cpu *c);
void hle_game_01f58d00(Cpu *c);
void hle_game_017e30f0(Cpu *c);
void hle_game_01a9f140(Cpu *c);
void hle_game_01a9dba0(Cpu *c);
void hle_game_01a9e320(Cpu *c);
void hle_game_01a9e240(Cpu *c);
void hle_game_01a9e2b0(Cpu *c);
void hle_game_017599f0(Cpu *c);
// Batch 3: HumanBase / HumanModel P3 bombs (23 PCs)
void hle_game_017d8e10(Cpu *c);
void hle_game_011a9970(Cpu *c);
void hle_game_017d42a0(Cpu *c);
void hle_game_017d7200(Cpu *c);
void hle_game_017c95d0(Cpu *c);
void hle_game_01aae7f0(Cpu *c);
void hle_game_018051e0(Cpu *c);
void hle_game_01044be0(Cpu *c);
void hle_game_0101ce00(Cpu *c);
void hle_game_017cf3f0(Cpu *c);
void hle_game_02f00280(Cpu *c);
void hle_game_0101c780(Cpu *c);
void hle_game_011573e0(Cpu *c);
void hle_game_0101ae40(Cpu *c);
void hle_game_0101aec0(Cpu *c);
void hle_game_0101ace0(Cpu *c);
void hle_game_01da7b20(Cpu *c);
void hle_game_01e8b600(Cpu *c);
void hle_game_01e8bcb0(Cpu *c);
void hle_game_01da4210(Cpu *c);
void hle_game_01dacd40(Cpu *c);
void hle_game_026629f0(Cpu *c);
void hle_game_02ab6e20(Cpu *c);
// Batch 4: NPC P2/P3 & Player P2 (10 PCs)
void hle_game_01bec630(Cpu *c);
void hle_game_017efd40(Cpu *c);
void hle_game_014be250(Cpu *c);
void hle_game_01bec4b0(Cpu *c);
void hle_game_01c8ccd0(Cpu *c);
void hle_game_01c8e1a0(Cpu *c);
void hle_game_01c5f350(Cpu *c);
void hle_game_01c65080(Cpu *c);
void hle_game_017c05d0(Cpu *c);
void hle_game_017cc9e0(Cpu *c);
// Batch 5: FishSwim / PutItem P3 / Critter P2 (9 PCs)
void hle_game_01598cb0(Cpu *c);
void hle_game_02f58c60(Cpu *c);
void hle_game_02f588e0(Cpu *c);
void hle_game_015fce60(Cpu *c);
void hle_game_015fcf10(Cpu *c);
void hle_game_0160b100(Cpu *c);
void hle_game_0164ea20(Cpu *c);
void hle_game_018dba80(Cpu *c);
void hle_game_018db900(Cpu *c);
// Batch 6: XLink P3 & Camera P2 (7 PCs)
void hle_game_010716b0(Cpu *c);
void hle_game_0107d2a0(Cpu *c);
void hle_game_015abc60(Cpu *c);
void hle_game_0107ed60(Cpu *c);
void hle_game_0107ebb0(Cpu *c);
void hle_game_01112840(Cpu *c);
void hle_game_01115ab0(Cpu *c);
// Wave M G3: Camera P2 native HLEs (2 PCs: 0x01110320, 0x01115f30)
void hle_game_01110320(Cpu *c);
void hle_game_01115f30(Cpu *c);
// Wave Q17: Camera P2 angle & param lerp HLEs (2 PCs: 0x0101c8a0, 0x01116550)
void hle_game_0101c8a0(Cpu *c);
void hle_game_01116550(Cpu *c);

const GameHotHleEntry *game_hot_hle_t35_human_p23_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t35_human_p23_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, guard, SafeString, and dispatch helpers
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

ACNH_ALWAYS_INLINE uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t35_fneg_s(float x) {
    return u32_to_f32(f32_to_u32(x) ^ 0x80000000u);
}

// Exact ARM64 FMIN Sd, Sn, Sm (propagates quieted NaN, -0.0 < +0.0)
ACNH_ALWAYS_INLINE float t35_fmin_s(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) | f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 FMAX Sd, Sn, Sm (propagates quieted NaN, +0.0 > -0.0)
ACNH_ALWAYS_INLINE float t35_fmax_s(float a, float b) {
    if (a != a) return u32_to_f32(f32_to_u32(a) | 0x00400000u);
    if (b != b) return u32_to_f32(f32_to_u32(b) | 0x00400000u);
    if (a == 0.0f && b == 0.0f) {
        return ((f32_to_u32(a) & f32_to_u32(b)) & 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
}

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_setf32_zero_hi(Cpu *c, uint32_t reg, float f) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(f));
}

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t35_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE void t35_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

ACNH_ALWAYS_INLINE void t35_tailcall(Cpu *c, uint64_t addr) {
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t35_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}

ACNH_ALWAYS_INLINE void t35_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t35_call_hle(c, fn, addr, ret_lr) t35_call((c), (addr), (ret_lr))
#define t35_tailcall_hle(c, fn, addr)     t35_tailcall((c), (addr))
#endif

// Exact SafeString::assureTerminationImpl_ vtable[0x18] call helper
ACNH_ALWAYS_INLINE void t35_call_ss_term(Cpu *c, uint64_t ss_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)ss_va) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (vfn == 0x010019c0ull) {
        return; // SafeStringBase::assureTerminationImpl_ is a pure ret
    }
    if (vfn == 0x02990780ull) {
        c->x[0]  = ss_va;
        c->x[30] = ret_lr;
        hle_game_02990780(c);
        return;
    }
#endif
    c->x[0] = ss_va;
    t35_call(c, vfn, ret_lr);
}

// Exact inline of 0x01f589b0 / 0x01f589e0 (8-byte Item copy: u16, u8, u8, u32)
ACNH_ALWAYS_INLINE void t35_copy_item8(uint8_t *m, uint32_t dst, uint32_t src) {
    m_st16(m, dst,      m_ld16(m, src));
    m_st8(m,  dst + 2u, m_ld8(m,  src + 2u));
    m_st8(m,  dst + 3u, m_ld8(m,  src + 3u));
    m_st32(m, dst + 4u, m_ld32(m, src + 4u));
}

// Exact sead::SafeString::calcLength unrolled-by-3 scan (limit 0x80000)
static uint32_t t35_sead_strlen3(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, s + i) == nul_ch) return i;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        if (m_ld8(m, s + i + 2u) == nul_ch) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// Exact sead::SafeString::calcLength unrolled-by-2 scan (limit 0x80000)
static uint32_t t35_sead_strlen2(const uint8_t *m, uint32_t s, uint8_t nul_ch) {
    uint32_t i = 0u;
    if (m_ld8(m, s) == nul_ch) return 0u;
    for (;;) {
        if ((i >> 19) != 0u) return 0u;
        if (m_ld8(m, s + i + 1u) == nul_ch) return i + 1u;
        i += 2u;
        if (m_ld8(m, s + i) == nul_ch) return i;
    }
}

// Exact C++ static RTTI guard init helper
static void t35_init_rtti_guard(Cpu *c, uint32_t guard_got, uint32_t src_got,
                                uint32_t dst_got, uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m        = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    if (__builtin_expect((t35_ldarb(m, guard_va) & 1u) != 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    t35_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t v = m_ld64(m, src_got) + 0x10ull;
        m_st64(m, m_ldp32(m, dst_got), v);
        c->x[0] = m_ld64(m, guard_got);
        t35_call(c, 0x0320e3f0ull, rel_lr);
    }
}

// ============================================================================
// BATCH 1: ModelCallback COLD Wrappers (12 PCs)
// ============================================================================

// 1. 0x01040f00 (28 insns): LookAt/IK ModelCallback wrapper
ACNH_HOT void hle_game_01040f00(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;
    // Inline 0x01032300 (4 insns): (actor->flags248 >> 4) & 1
    uint32_t actor = m_ldp32(m, o19 + 0x48u);
    if (((m_ld32(m, actor + 0x248u) >> 4) & 1u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t ctrl = m_ld64(m, o19 + 0x280u);
    if (ctrl == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    // Inline 0x02f49b70 (7 insns): update bit0 of [ctrl + 0x18]
    uint32_t flg178 = m_ld32(m, o19 + 0x178u) & 1u;
    uint32_t c32    = (uint32_t)ctrl;
    uint32_t f18    = m_ld32(m, c32 + 0x18u);
    m_st32(m, c32 + 0x18u, flg178 ? (f18 | 1u) : (f18 & 0xfffffffeu));

    uint64_t x1 = m_ld64(m, o19 + 0x288u);
    uint64_t x0 = m_ld64(m, o19 + 0x280u);
    if (x1 == 0ull) {
        c->x[0] = x0;
        c->x[1] = 0ull;
        v_set_u32_zero_hi(c, 0u, m_ld32(m, 0x039d5f20u));
        t35_tailcall_hle(c, hle_game_02f485d0, 0x02f485d0ull);
        return;
    }
    c->x[0] = x0;
    c->x[1] = x1;
    v_set_u32_zero_hi(c, 0u, m_ld32(m, o19 + 0x340u));
    v_set_u32_zero_hi(c, 1u, m_ld32(m, 0x039d5f20u));
    t35_tailcall_hle(c, hle_game_02f48880, 0x02f48880ull);
}

// 2. 0x02f485d0 (2 insns): LookAt/IK single-target thunk
ACNH_HOT void hle_game_02f485d0(Cpu *c) {
    c->x[1] = 1ull;
    t35_tailcall_hle(c, hle_game_02f485e0, 0x02f485e0ull);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M V5: LookAt 15 Hz cached-quat hold for distant non-talking Villagers (dist > 16u).
// Resolves strictly non-player NpcActor owner from LookAt [o19 + 8] -> skel -> mdl_u -> gsys_mdl.
static uint32_t t35_lookat_resolve_npc_owner(const uint8_t *m, uint32_t o19, uint32_t *out_mc) {
    if (out_mc != NULL) *out_mc = 0u;
    if (!t35_va_ok((uint64_t)o19, 0x10u)) return 0u;
    uint64_t skel = m_ld64(m, o19 + 8u);
    if (!t35_va_ok(skel, 0x10u)) return 0u;
    uint64_t mdl_u = m_ld64(m, (uint32_t)skel + 8u);
    if (!t35_va_ok(mdl_u, 0x30u)) return 0u;
    uint64_t gsys_mdl = m_ld64(m, (uint32_t)mdl_u + 0x28u);
    if (!t35_va_ok(gsys_mdl, 0x58u)) return 0u;
    uint64_t anim_mgr = m_ld64(m, (uint32_t)gsys_mdl + 0x50u);
    if (!t35_va_ok(anim_mgr, 0xc8u)) return 0u;
    uint64_t mc_cb = m_ld64(m, (uint32_t)anim_mgr + 0xc0u);
    if (!t35_va_ok(mc_cb, 0x10u) || m_ld64(m, (uint32_t)mc_cb) != 0x04022558ull) return 0u;
    uint64_t mc = m_ld64(m, (uint32_t)mc_cb + 8u);
    if (!t35_va_ok(mc, 0xdc4u) || m_ld64(m, (uint32_t)mc + 0x8a8u) != gsys_mdl) return 0u;
    uint64_t a = m_ld64(m, (uint32_t)mc + 0x48u);
    if (!t35_va_ok(a, 0x318u)) return 0u;
    uint32_t actor = (uint32_t)a;
    if (m_ldp32(m, actor) != 0x040d58a0u) return 0u; // STRICTLY NpcActor (NEVER Player!)
    if (m_ld32(m, actor + 0x15cu) == 1u) return 0u;
    if (out_mc != NULL) *out_mc = (uint32_t)mc;
    return actor;
}

typedef struct {
    uint32_t heap_epoch;
    uint32_t o19;
    uint32_t skel;
    uint32_t mdl;
    uint32_t frame;
    uint32_t count; // <= 8
    int32_t  s1_post[8];
    uint32_t quat[8][4]; // cached quaternion (qx,qy,qz,qw) per active bone
} T35LookAtQuatHoldEnt;

static T35LookAtQuatHoldEnt s_t35_lookat_hold[64][2];
static uint8_t              s_t35_lookat_lru[64];
#endif

// 3. 0x02f485e0 (168 insns): LookAt/IK core solver caller (weak direct call to hle_game_02f49150!)
ACNH_HOT void hle_game_02f485e0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;
    uint32_t w20 = (uint32_t)c->x[1];

    if (m_ld64(m, o19 + 8u) == 0ull || m_ld64(m, o19 + 0x10u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    c->sp = saved_sp - 0x50ull;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M V5 + Wave N N2 Mode B + Wave T2: Distant (> 55u), crowd, or off-screen
    // non-talking/non-emoting Villagers run LookAt at lockstep via
    // acnh_perf_villager_bg_15hz_skip(..., false) and hold last computed quaternion via
    // 0x02f56d70(write_rot=1, write_trans=0) -> ZERO head snap-back or bob desync!
    // Foreground visible NPCs (<= 55u) stay native 30 Hz (never half-rated by flat-ground FootIK skip).
    bool     la_record     = false;
    uint32_t la_heap_epoch = 0u;
    uint32_t la_cur_frame  = 0u;
    uint32_t la_skel      = 0u;
    uint32_t la_mdl       = 0u;
    uint32_t la_set       = 0u;
    T35LookAtQuatHoldEnt la_cap;
    if ((w20 & 1u) != 0u &&
        acnh_perf_cpu_gov_level() >= 2u &&
        acnh_perf_dense_island_active()) {
        uint32_t la_mc    = 0u;
        uint32_t la_actor = t35_lookat_resolve_npc_owner(m, o19, &la_mc);
        if (la_actor != 0u && la_mc != 0u &&
            m_ld32(m, la_mc + 0x8b0u) == 0u &&
            (m_ld32(m, la_mc + 0xdc0u) & 0xc2u) == 0u) {
            uint32_t la_mc_flags = m_ld32(m, la_mc + 0x8f8u);
            la_heap_epoch = t35_heap_epoch();
            la_cur_frame  = acnh_perf_get_frame_count32();
            la_skel      = m_ldp32(m, o19 + 8u);
            la_mdl       = m_ldp32(m, la_skel + 8u);
            la_set       = ((o19 >> 6) ^ (o19 >> 12)) & 63u;
            if (la_cur_frame != 0u && la_mdl != 0u) {
                bool la_do_skip = acnh_perf_villager_mode_a_skipped((uint64_t)la_actor) ||
                                  acnh_perf_villager_bg_15hz_skip(
                                      m, (uint64_t)la_actor, la_mc_flags, false);
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave W.6 Rank #4: Decouple off-screen (mc_flags & 0x200 == 0) LookAt from 0x400u
                // shadow bit AND tighten sub-pixel secondary LookAt radius to > 35.0u (keeping primary
                // walk/AS/skeleton/cloth 30 Hz <= 55u and shielding UI preview / emote / react / talk!).
                bool la_off_main = (!la_do_skip && (la_mc_flags & 0x200u) == 0u &&
                                    acnh_perf_is_offscreen_main_cosmetic_skip(
                                        m, (uint64_t)la_actor, la_mc_flags));
                const float la_far_dist = 35.0f;
#else
                const bool  la_off_main = false;
                const float la_far_dist = 55.0f;
#endif
                if (!la_do_skip &&
                    (la_off_main ||
                     acnh_perf_is_distant_onscreen_villager(m, (uint64_t)la_actor, la_far_dist))) {
                    uint64_t react_va = m_ld64(m, la_actor + 0x310u);
                    bool react_empty  = (react_va == 0ull) ||
                                        (t35_va_ok(react_va, 0xcu) && m_ld32(m, (uint32_t)react_va + 8u) == 0u);
                    uint64_t nst_va   = m_ld64(m, la_actor + 0x300u);
                    bool talk_safe    = (nst_va == 0ull) ||
                                        (t35_va_ok(nst_va, 0x298u) &&
                                         m_ld32(m, (uint32_t)nst_va + 0x294u) != 3u &&
                                         m_ld32(m, (uint32_t)nst_va + 0x294u) != 4u);
                    if (react_empty && talk_safe &&
                        (la_off_main ||
                         acnh_perf_should_throttle_onscreen_npc_secondary((uint64_t)la_actor, 2u))) {
                        la_do_skip = true;
                    }
                }
                if (la_do_skip) {
                    T35LookAtQuatHoldEnt snap;
                    bool hit = false;
                    t35_bucket_lock(la_set);
                    for (uint32_t w = 0u; w < 2u; w++) {
                        T35LookAtQuatHoldEnt *e = &s_t35_lookat_hold[la_set][w];
                        if (e->heap_epoch == la_heap_epoch &&
                            e->o19 == o19 && e->skel == la_skel && e->mdl == la_mdl &&
                            (la_cur_frame - e->frame) <= 2u && e->count <= 8u) {
                            snap = *e;
                            hit  = true;
                            break;
                        }
                    }
                    t35_bucket_unlock(la_set);
                    if (hit) {
                        uint32_t sp32 = (uint32_t)c->sp;
                        for (uint32_t k = 0u; k < snap.count; k++) {
                            m_st32(m, sp32 + 0u,  snap.quat[k][0]);
                            m_st32(m, sp32 + 4u,  snap.quat[k][1]);
                            m_st32(m, sp32 + 8u,  snap.quat[k][2]);
                            m_st32(m, sp32 + 12u, snap.quat[k][3]);
                            m_st32(m, sp32 + 16u, 0u);
                            m_st32(m, sp32 + 20u, 0u);
                            m_st32(m, sp32 + 24u, 0u);
                            c->x[0] = (uint64_t)la_mdl;
                            c->x[1] = (uint64_t)sp32;
                            c->x[2] = (uint64_t)(uint32_t)snap.s1_post[k];
                            c->x[3] = 1ull; // write_rot = 1
                            c->x[4] = 0ull; // write_trans = 0 (preserve live bone translation!)
                            t35_call_hle(c, hle_game_02f56d70, 0x02f56d70ull, 0x02f487e4ull);
                        }
                        c->x[0]  = 1ull;
                        c->sp    = saved_sp;
                        c->x[30] = saved_lr;
                        return;
                    }
                } else {
                    // Always record fresh quats on run (even) frames so the next Mode A/B odd frame hits!
                    la_record         = true;
                    la_cap.heap_epoch = la_heap_epoch;
                    la_cap.o19        = o19;
                    la_cap.skel    = la_skel;
                    la_cap.mdl     = la_mdl;
                    la_cap.frame   = la_cur_frame;
                    la_cap.count   = 0u;
                }
            }
        }
    }
#endif

    c->x[0] = x19;
    t35_call_hle(c, hle_game_02f48d30, 0x02f48d30ull, 0x02f48618ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t p58 = m_ldp32(m, o19 + 0x58u);
    uint32_t n50 = m_ld32(m, o19 + 0x50u);
    if (n50 != 0u) {
        memset(m + p58, 0, (size_t)n50);
    }

    c->x[0] = m_ld64(m, o19 + 8u);
    t35_call_hle(c, hle_game_02f57a20, 0x02f57a20ull, 0x02f48634ull);

    uint32_t w8 = m_ld32(m, o19 + 0x18u);
    if ((w8 & 4u) != 0u) {
        uint32_t p10 = m_ldp32(m, o19 + 0x10u);
        int32_t  cnt = (int32_t)m_ld32(m, p10 + 0x218u);
        if (cnt >= 1) {
            uint64_t off21 = 0ull;
            for (uint64_t idx = 0ull; idx < (uint64_t)(uint32_t)cnt; idx++, off21 += 0x130ull) {
                uint32_t cur10 = m_ldp32(m, o19 + 0x10u);
                uint64_t cap   = (uint64_t)m_ld32(m, cur10 + 0x268u);
                uint32_t arr   = m_ldp32(m, cur10 + 0x270u);
                uint32_t elem  = (idx < cap) ? (arr + (uint32_t)off21) : arr;
                uint32_t map   = m_ldp32(m, o19 + 0x28u);
                uint32_t mcap  = m_ld32(m, o19 + 0x20u);
                int32_t  bidx  = (int32_t)m_ld32(m, elem + 0x48u);
                uint32_t slot  = (mcap > (uint32_t)bidx) ? (uint32_t)(map + ((int32_t)bidx * 4)) : map;
                int32_t  bone  = (int32_t)(int16_t)m_ld16(m, slot + 2u);
                c->x[0] = m_ld64(m, o19 + 8u);
                c->x[1] = (uint64_t)(uint32_t)bone;
                t35_call_hle(c, hle_game_02f58110, 0x02f58110ull, 0x02f486a0ull);
            }
            w8 = m_ld32(m, o19 + 0x18u);
        }
    }

    if ((w8 & 8u) != 0u) {
        uint32_t p10 = m_ldp32(m, o19 + 0x10u);
        int32_t  cnt = (int32_t)m_ld32(m, p10 + 0x290u);
        if (cnt >= 1) {
            uint64_t off21 = 0ull;
            for (uint64_t idx = 0ull; idx < (uint64_t)(uint32_t)cnt; idx++, off21 += 0xd0ull) {
                uint32_t cur10 = m_ldp32(m, o19 + 0x10u);
                uint64_t cap   = (uint64_t)m_ld32(m, cur10 + 0x2e0u);
                uint32_t arr   = m_ldp32(m, cur10 + 0x2e8u);
                uint32_t elem  = (idx < cap) ? (arr + (uint32_t)off21) : arr;
                uint32_t map   = m_ldp32(m, o19 + 0x28u);
                uint32_t mcap  = m_ld32(m, o19 + 0x20u);
                int32_t  bidx  = (int32_t)m_ld32(m, elem + 0x48u);
                uint32_t slot  = (mcap > (uint32_t)bidx) ? (uint32_t)(map + ((int32_t)bidx * 4)) : map;
                int32_t  bone  = (int32_t)(int16_t)m_ld16(m, slot + 2u);
                c->x[0] = m_ld64(m, o19 + 8u);
                c->x[1] = (uint64_t)(uint32_t)bone;
                t35_call_hle(c, hle_game_02f58110, 0x02f58110ull, 0x02f48714ull);
            }
            w8 = m_ld32(m, o19 + 0x18u);
        }
    }

    if ((w8 & 2u) != 0u) {
        c->x[0] = x19;
        t35_call_hle(c, hle_game_02f48ed0, 0x02f48ed0ull, 0x02f4872cull);
    }

    uint32_t p10_final = m_ldp32(m, o19 + 0x10u);
    int32_t  w21       = (int32_t)m_ld32(m, p10_final + 0x290u);
    if (w21 >= 1) {
        uint64_t n21 = (uint64_t)(uint32_t)w21;
        if ((w20 & 1u) != 0u) {
            uint64_t off22 = 0ull;
            uint64_t off23 = 0ull;
            for (uint64_t i24 = 0ull; i24 < n21; i24++, off23 += 8ull, off22 += 0xd0ull) {
                uint64_t cap30 = (uint64_t)m_ld32(m, o19 + 0x30u);
                uint64_t arr38 = m_ld64(m, o19 + 0x38u);
                uint64_t x2    = (i24 < cap30) ? (arr38 + off23) : arr38;
                float    wgt   = m_ldf32(m, (uint32_t)x2 + 4u);
                if (wgt <= 0.0f) continue;

                uint32_t cur10 = m_ldp32(m, o19 + 0x10u);
                uint64_t capE0 = (uint64_t)m_ld32(m, cur10 + 0x2e0u);
                uint64_t arrE8 = m_ld64(m, cur10 + 0x2e8u);
                uint64_t elem  = (i24 < capE0) ? (arrE8 + off22) : arrE8;

                c->x[0] = x19;
                c->x[1] = elem;
                c->x[2] = x2;
                t35_call_hle(c, hle_game_02f49150, 0x02f49150ull, 0x02f48790ull);

                int32_t  bidx = (int32_t)m_ld32(m, (uint32_t)elem + 0x48u);
                uint64_t map  = m_ld64(m, o19 + 0x28u);
                uint32_t mcap = m_ld32(m, o19 + 0x20u);
                uint32_t slot = (mcap > (uint32_t)bidx) ? (uint32_t)(map + ((int64_t)bidx << 2)) : (uint32_t)map;
                int32_t  s0   = (int32_t)(int16_t)m_ld16(m, slot);
                if (s0 == -1) continue;
                int32_t  s1   = (int32_t)(int16_t)m_ld16(m, slot + 2u);
                if (s1 == -1) continue;

                uint64_t skel = m_ld64(m, o19 + 8u);
                uint64_t mdl  = m_ld64(m, (uint32_t)skel + 8u);
                c->x[0] = skel;
                c->x[1] = (uint64_t)(uint32_t)s1;
                t35_call_hle(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f487ccull);

                int32_t s1_post = (int32_t)(int16_t)m_ld16(m, slot + 2u);
                uint64_t xf_ptr = c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
                if (la_record) {
                    if (la_cap.count < 8u && (uint32_t)mdl == la_mdl && t35_va_ok(xf_ptr, 16u)) {
                        uint32_t k = la_cap.count++;
                        la_cap.s1_post[k] = s1_post;
                        la_cap.quat[k][0] = m_ld32(m, (uint32_t)xf_ptr + 0u);
                        la_cap.quat[k][1] = m_ld32(m, (uint32_t)xf_ptr + 4u);
                        la_cap.quat[k][2] = m_ld32(m, (uint32_t)xf_ptr + 8u);
                        la_cap.quat[k][3] = m_ld32(m, (uint32_t)xf_ptr + 12u);
                    } else {
                        la_record = false;
                    }
                }
#endif
                c->x[1] = xf_ptr;
                c->x[0] = mdl;
                c->x[2] = (uint64_t)(uint32_t)s1_post;
                c->x[3] = 1ull;
                c->x[4] = 1ull;
                t35_call_hle(c, hle_game_02f56d70, 0x02f56d70ull, 0x02f487e4ull);
            }
        } else {
            uint64_t off20 = 0ull;
            uint64_t off22 = 0ull;
            for (uint64_t i23 = 0ull; i23 < n21; i23++, off22 += 0xd0ull, off20 += 8ull) {
                uint64_t cap30 = (uint64_t)m_ld32(m, o19 + 0x30u);
                uint64_t arr38 = m_ld64(m, o19 + 0x38u);
                uint64_t x2    = (i23 < cap30) ? (arr38 + off20) : arr38;
                float    wgt   = m_ldf32(m, (uint32_t)x2 + 4u);
                if (wgt <= 0.0f) continue;

                uint32_t cur10 = m_ldp32(m, o19 + 0x10u);
                uint64_t capE0 = (uint64_t)m_ld32(m, cur10 + 0x2e0u);
                uint64_t arrE8 = m_ld64(m, cur10 + 0x2e8u);
                uint64_t elem  = (i23 < capE0) ? (arrE8 + off22) : arrE8;

                c->x[0] = x19;
                c->x[1] = elem;
                c->x[2] = x2;
                t35_call_hle(c, hle_game_02f49150, 0x02f49150ull, 0x02f48864ull);
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (la_record && t35_heap_epoch() == la_heap_epoch) {
        t35_bucket_lock(la_set);
        uint32_t w;
        if (s_t35_lookat_hold[la_set][0].o19 == o19) {
            w = 0u;
        } else if (s_t35_lookat_hold[la_set][1].o19 == o19) {
            w = 1u;
        } else {
            w = s_t35_lookat_lru[la_set] & 1u;
        }
        s_t35_lookat_hold[la_set][w] = la_cap;
        s_t35_lookat_lru[la_set]     = (uint8_t)(w ^ 1u);
        t35_bucket_unlock(la_set);
    }
#endif

    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 4. 0x02f48880 (97 insns): LookAt/IK blend calc
ACNH_HOT void hle_game_02f48880(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t o19 = (uint32_t)x19;
    V128     v8  = c->v[0];
    V128     v9  = c->v[1];
    float    s8  = u32_to_f32(le_ld32(v8.b));

    uint32_t w8 = m_ld32(m, o19 + 0x18u);
    if ((w8 & 0x80u) != 0u) {
        uint32_t gptr = m_ldp32(m, 0x04327418u);
        float    gs0  = m_ldf32(m, gptr);
        float    m1   = t35_fmin_s(gs0, 1.0f);
        s8 = (gs0 < 0.0f) ? 0.0f : m1;
        le_st32(v8.b, f32_to_u32(s8));
        *(acnh_u32u *)(v8.b + 4) = 0u;
        *(acnh_u64u *)(v8.b + 8) = 0ull;
    }

    if (x20 == 0ull || ((w8 & 0x300u) == 0u && s8 == 0.0f)) {
        w8 = (w8 & 0xfffff8ffu) | 0x400u;
        m_st32(m, o19 + 0x18u, w8);
        c->x[0] = x19;
        c->x[1] = 1ull;
        c->v[0] = v9;
        t35_tailcall_hle(c, hle_game_02f485e0, 0x02f485e0ull);
        return;
    }

    if ((w8 & 0x500u) == 0u && s8 == 1.0f) {
        w8 = (w8 & 0xfffff8ffu) | 0x200u;
        m_st32(m, o19 + 0x18u, w8);
        c->x[0] = x20;
        c->x[1] = 1ull;
        c->v[0] = v9;
        t35_tailcall_hle(c, hle_game_02f485e0, 0x02f485e0ull);
        return;
    }

    c->sp = saved_sp - 0x40ull;
    c->v[0] = v9;
    c->x[0] = x19;
    c->x[1] = 0ull;
    t35_call_hle(c, hle_game_02f485e0, 0x02f485e0ull, 0x02f48948ull);
    uint32_t w21 = (uint32_t)c->x[0];

    c->v[0] = v9;
    c->x[0] = x20;
    c->x[1] = 0ull;
    t35_call_hle(c, hle_game_02f485e0, 0x02f485e0ull, 0x02f4895cull);
    uint32_t w0 = (uint32_t)c->x[0];

    if ((w21 & 1u) == 0u && (w0 & 1u) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    if ((w21 & 1u) != 0u && (w0 & 1u) != 0u) {
        float m1 = t35_fmin_s(s8, 1.0f);
        s8 = (s8 < 0.0f) ? 0.0f : m1;
        v_setf32_zero_hi(c, 0u, s8);
        c->x[0] = x19;
        c->x[1] = x20;
        t35_call_hle(c, hle_game_02f48b50, 0x02f48b50ull, 0x02f48994ull);

        v_setf32_zero_hi(c, 0u, 1.0f - s8);
        c->x[0] = x20;
        c->x[1] = x19;
        t35_call_hle(c, hle_game_02f48b50, 0x02f48b50ull, 0x02f489a4ull);
    } else {
        c->x[0] = ((w21 & 1u) == 0u) ? x20 : x19;
        t35_call_hle(c, hle_game_02f48a10, 0x02f48a10ull, 0x02f489b8ull);
    }

    uint32_t f18 = m_ld32(m, o19 + 0x18u);
    uint32_t f9  = f18 & 0xfffff9ffu;
    m_st32(m, o19 + 0x18u, f9);
    if ((s8 > 0.0f) && (s8 < 1.0f)) {
        m_st32(m, o19 + 0x18u, f9 | 0x100u);
    } else {
        m_st32(m, o19 + 0x18u, f18 & 0xfffff8ffu);
    }

    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 5. 0x02f48500 (15 insns): LookAt/IK cleanup wrapper
ACNH_HOT void hle_game_02f48500(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];

    c->sp = saved_sp - 0x20ull;
    t35_call(c, 0x02f48540ull, 0x02f48514ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
    if (x19 != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 8u);
        c->x[0] = x19;
        t35_tailcall(c, vfn);
    }
}

// Forward helper for J2-E.2b PhiveSpringBone (0x02f4e4f0) with optional known owner actor hint
static void t35_springbone_dispatch_impl(Cpu *c, uint32_t hint_actor);

// 6. 0x01048580 (102 insns): PhiveSpringBone/EyeDir ModelCallback wrapper
ACNH_HOT void hle_game_01048580(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x20 = c->x[0];
    uint32_t o20 = (uint32_t)x20;

    // Inline 0x01032300 (4 insns): (actor->flags248 >> 4) & 1
    uint32_t actor = m_ldp32(m, o20 + 0x48u);
    if (((m_ld32(m, actor + 0x248u) >> 4) & 1u) == 0u) {
        return;
    }
    if (m_ld64(m, o20 + 0x280u) == 0ull) {
        return;
    }
    uint64_t p290 = m_ld64(m, o20 + 0x290u);
    if (p290 == 0ull) {
        return;
    }

    uint64_t sp = saved_sp - 0x60ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = p290;
    t35_call_hle(c, hle_game_02f57a20, 0x02f57a20ull, 0x010485b0ull);

    c->x[0] = m_ld64(m, o20 + 0x280u);
    v_setf32_zero_hi(c, 0u, 1.0f);
#if !defined(GAME_HOT_HLE_STANDALONE)
    c->x[30] = 0x010485bcull;
    t35_springbone_dispatch_impl(c, actor);
#else
    t35_call_hle(c, hle_game_02f4e4f0, 0x02f4e4f0ull, 0x010485bcull);
#endif

    c->x[0] = m_ld64(m, o20 + 0x290u);
    t35_call_hle(c, hle_game_02f57750, 0x02f57750ull, 0x010485c4ull);

    c->x[0] = m_ld64(m, o20 + 0x288u);
    t35_call_hle(c, hle_game_02f55e20, 0x02f55e20ull, 0x010485ccull);

    uint64_t p48 = m_ld64(m, o20 + 0x48u);
    if (p48 != 0ull) {
        uint64_t x19 = m_ld64(m, (uint32_t)p48 + 0x60u);
        if (x19 != 0ull) {
            uint32_t o19 = (uint32_t)x19;
            // x29 = sp + 0x50; [x29 - 0x14] = [sp + 0x3c]
            m_st32(m, sp32 + 0x3cu, 4u);
            m_st64(m, sp32 + 0x18u, 0ull);
            m_st64(m, sp32 + 0x20u, 0ull);
            m_st64(m, sp32 + 0x28u, 0ull);
            m_st64(m, sp32 + 0x30u, 0ull);

            c->x[0] = x19;
            c->x[1] = 0x1aull;
            c->x[2] = sp + 0x18ull;
            t35_call_hle(c, hle_game_017d4130, 0x017d4130ull, 0x010485fcull);
            if ((c->x[0] & 1ull) != 0ull) {
                uint64_t blk = m_ld64(m, sp32 + 0x30u);
                uint32_t val;
                if (blk != 0ull) {
                    c->x[0] = m_ld64(m, sp32 + 0x28u);
                    c->x[1] = blk;
                    c->x[2] = 0ull;
                    t35_call_hle(c, hle_game_02f29d90, 0x02f29d90ull, 0x01048614ull);
                    val = (uint32_t)c->x[0];
                } else {
                    val = 1u;
                }
                m_st32(m, sp32 + 0x3cu, val);
            }

            m_st32(m, sp32 + 0x14u, 0u);
            uint32_t p280 = m_ldp32(m, o20 + 0x280u);
            if (m_ld32(m, p280 + 0x64u) == 0u) {
                m_st32(m, sp32, 5u);
                if ((m_ld32(m, o19 + 0xd1cu) & (1u << 5)) != 0u) {
                    c->x[0] = m_ld64(m, o20 + 0x288u);
                    t35_call_hle(c, hle_game_02f55f40, 0x02f55f40ull, 0x0104866cull);
                    m_st32(m, sp32 + 0x14u, (uint32_t)c->x[0]);

                    if (__builtin_expect((t35_ldarb(m, 0x043441b8u) & 1u) == 0u, 0)) {
                        c->x[0] = 0x043441b8ull;
                        t35_call(c, 0x0320e3e0ull, 0x010486e0ull);
                        if ((uint32_t)c->x[0] != 0u) {
                            m_st64(m, 0x043441ccu, 0x0000000200000004ull);
                            m_st32(m, 0x043441d4u, 3u);
                            m_st64(m, 0x043441dcu, 0x0000000000000001ull);
                            m_st64(m, 0x043441e4u, 0x0000000100000000ull);
                            m_st32(m, 0x043441ecu, 1u);
                            c->x[0] = 0x043441b8ull;
                            t35_call(c, 0x0320e3f0ull, 0x01048714ull);
                        }
                    }
                    int32_t idx = (int32_t)m_ld32(m, sp32 + 0x14u);
                    uint32_t mapped = m_ld32(m, (uint32_t)(0x04344180u + (uint32_t)(idx << 2) + 0x4cu));
                    m_st32(m, sp32 + 0x3cu, mapped);
                }
            }

            uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp32,      ss_vt);
            m_st64(m, sp32 + 8u, 0x03979e31ull); // "EyeDir"
            c->x[0] = x19;
            c->x[1] = sp;
            c->x[2] = (uint64_t)m_ld32(m, sp32 + 0x3cu);
            t35_call_hle(c, hle_game_017d04a0, 0x017d04a0ull, 0x010486c0ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
// Resolve strictly non-player NpcActor owner VA for PhiveSpringBone (0x02f4e4f0).
// Returns non-zero ONLY when owner actor is verified NpcActor (vtable == 0x040d58a0,
// pid != 1 — NEVER Player 0x040e3578!).
static uint32_t t35_springbone_resolve_npc_owner(const uint8_t *m, uint32_t o19, uint32_t hint_actor) {
    uint32_t actor = hint_actor;
    if (actor == 0u && t35_va_ok((uint64_t)o19, 0x20u)) {
        uint64_t skel = m_ld64(m, o19 + 0x18u);
        if (t35_va_ok(skel, 0x10u)) {
            uint64_t mdl_u = m_ld64(m, (uint32_t)skel + 0x08u);
            if (t35_va_ok(mdl_u, 0x30u)) {
                uint64_t gsys_mdl = m_ld64(m, (uint32_t)mdl_u + 0x28u);
                if (t35_va_ok(gsys_mdl, 0x58u)) {
                    uint64_t anim_mgr = m_ld64(m, (uint32_t)gsys_mdl + 0x50u);
                    if (t35_va_ok(anim_mgr, 0xc8u)) {
                        uint64_t mc_cb = m_ld64(m, (uint32_t)anim_mgr + 0xc0u);
                        if (t35_va_ok(mc_cb, 0x10u) && m_ld64(m, (uint32_t)mc_cb) == 0x04022558ull) {
                            uint64_t mc = m_ld64(m, (uint32_t)mc_cb + 0x08u);
                            if (t35_va_ok(mc, 0x8b0u) && m_ld64(m, (uint32_t)mc + 0x8a8u) == gsys_mdl) {
                                uint64_t a = m_ld64(m, (uint32_t)mc + 0x48u);
                                if (t35_va_ok(a, 0x160u)) {
                                    actor = (uint32_t)a;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    if (actor == 0u || !t35_va_ok((uint64_t)actor, 0x160u)) return 0u;
    if (m_ldp32(m, actor) != 0x040d58a0u) return 0u; // STRICTLY NpcActor (NEVER Player 0x040e3578!)
    if (m_ld32(m, actor + 0x15cu) == 1u) return 0u;  // Hard PlayerActor pid==1 shield
    return actor;
}

// Check if any spring/lookat bone in o19 has a non-identity offset quat at +0x10..+0x1f.
static bool t35_springbone_has_non_identity_pose(const uint8_t *m, uint32_t o19) {
    uint32_t cnt = m_ld32(m, o19 + 0x70u);
    if (cnt == 0u || cnt > 64u) return false;
    uint64_t bptr = m_ld64(m, o19 + 0x78u);
    if (!t35_va_ok(bptr, (uint64_t)cnt * 0x40ull)) return false;
    uint32_t b = (uint32_t)bptr;
    for (uint32_t i = 0u; i < cnt; i++, b += 0x40u) {
        uint32_t qx = m_ld32(m, b + 0x10u);
        uint32_t qy = m_ld32(m, b + 0x14u);
        uint32_t qz = m_ld32(m, b + 0x18u);
        uint32_t qw = m_ld32(m, b + 0x1cu);
        if ((qx & 0x7fffffffu) != 0u || (qy & 0x7fffffffu) != 0u ||
            (qz & 0x7fffffffu) != 0u || (qw & 0x7fffffffu) != 0x3f800000u) {
            return true;
        }
    }
    return false;
}

// Wave N N2 Mode B: Conserved-dt skip counter per PhiveSpringBone instance (2-way 64-set,
// bucket-locked via t35_bucket_lock; ZERO __thread, ZERO cross-core races!).
typedef struct {
    uint32_t heap_epoch;
    uint32_t o19;
    uint32_t last_skip_frame;
    uint8_t  skip_cnt;
    uint8_t  _pad[3];
} T35SbSkipBankEnt;

static T35SbSkipBankEnt s_t35_sb_skip_bank[64][2];
static uint8_t          s_t35_sb_skip_lru[64];
#endif

// 7. 0x02f4e4f0 (103 insns): PhiveSpringBone update dispatcher
static void t35_springbone_dispatch_impl(Cpu *c, uint32_t hint_actor) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;
    (void)hint_actor;

    if ((m_ld16(m, o19 + 0x60u) & 2u) != 0u) {
        return;
    }

    V128 v8 = c->v[0];
    uint64_t sp = saved_sp - 0x60ull;
    c->sp = sp;

    uint32_t w1 = m_ld32(m, o19 + 0x2cu);
    if (w1 != 0xffffffffu) {
        c->x[0] = x19;
        c->x[1] = (uint64_t)w1;
        t35_call(c, 0x02f4e690ull, 0x02f4e558ull);
        m_st32(m, o19 + 0x2cu, 0xffffffffu);
    }

    uint32_t state = m_ld32(m, o19 + 0x64u);
    if (state <= 2u) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
        // Wave J J2-E.2b + Wave L WL-P23-2d: PhiveSpringBone Villager tiers!
        // State 4 reset is NEVER throttled; Player (0x040e3578 / pid==1), close/talking
        // Villagers (<= 14u), and EventFlow cutscenes stay 100% 30 Hz!
        //   - Strictly off-screen Villagers ((mc_flags & 0x600)==0, dist>15u): skip completely!
        //   - Distant on-screen Villagers (dist > 14u, gov >= 2, !in_event_cutscene):
        //     10 Hz (cadence 3, 3.0f * dt) with cached non-identity pose replay -> 0 jitter!
        if (!(state == 0u && m_ld32(m, o19 + 0x38u) < 2u)) {
            uint32_t npc_actor = t35_springbone_resolve_npc_owner(m, o19, hint_actor);
            if (npc_actor != 0u) {
                uint32_t mc_flags = 0x200u;
                uint64_t mc_va    = m_ld64(m, npc_actor + 0x60u);
                bool     sb_ui_preview = false;
                if (t35_va_ok(mc_va, 0x900u)) {
                    sb_ui_preview = (m_ld32(m, (uint32_t)mc_va + 0x8b0u) != 0u);
                    mc_flags      = m_ld32(m, (uint32_t)mc_va + 0x8f8u);
                }
                bool sb_off_skip = !sb_ui_preview && (
                    ((mc_flags & 0x600u) == 0u &&
                     acnh_perf_is_offscreen_cosmetic_skip(m, (uint64_t)npc_actor, mc_flags))
#ifndef GAME_HOT_HLE_STANDALONE
                    || ((mc_flags & 0x200u) == 0u &&
                        acnh_perf_is_offscreen_main_cosmetic_skip(m, (uint64_t)npc_actor, mc_flags))
#endif
                );
                if (sb_off_skip) {
                    // Clear any stale banked dt from prior onscreen throttling so frustum entry wakes cleanly at 1*dt.
                    uint32_t clr_set = ((o19 >> 6) ^ (o19 >> 12)) & 63u;
                    t35_bucket_lock(clr_set);
                    for (uint32_t w = 0u; w < 2u; w++) {
                        if (s_t35_sb_skip_bank[clr_set][w].o19 == o19) {
                            s_t35_sb_skip_bank[clr_set][w].skip_cnt = 0u;
                            break;
                        }
                    }
                    t35_bucket_unlock(clr_set);
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
#ifndef GAME_HOT_HLE_STANDALONE
                // Wave W.6 Rank #4: Tighten sub-pixel ear/tail SpringBone radius to > 35.0u while
                // strictly shielding UI preview, active emote/reaction/dialogue, Player, and <= 35u!
                const float sb_far_dist = 35.0f;
                bool sb_social_safe = !sb_ui_preview;
                if (sb_social_safe && t35_va_ok(mc_va, 0xdc4u) &&
                    (m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) != 0u) {
                    sb_social_safe = false;
                }
                if (sb_social_safe && t35_va_ok((uint64_t)npc_actor, 0x318u) &&
                    m_ld64(m, npc_actor) == 0x040d58a0ull) {
                    uint64_t react_va = m_ld64(m, npc_actor + 0x310u);
                    if (react_va != 0ull && (!t35_va_ok(react_va, 0xcu) || m_ld32(m, (uint32_t)react_va + 8u) != 0u)) {
                        sb_social_safe = false;
                    }
                    uint64_t nst_va = m_ld64(m, npc_actor + 0x300u);
                    if (sb_social_safe && nst_va != 0ull &&
                        (!t35_va_ok(nst_va, 0x298u) ||
                         m_ld32(m, (uint32_t)nst_va + 0x294u) == 3u ||
                         m_ld32(m, (uint32_t)nst_va + 0x294u) == 4u)) {
                        sb_social_safe = false;
                    }
                }
#else
                const float sb_far_dist    = 55.0f;
                const bool  sb_social_safe = !sb_ui_preview;
#endif
                bool far55_active = (sb_social_safe &&
                                     acnh_perf_cpu_gov_level() >= 2u &&
                                     acnh_perf_dense_island_active() &&
                                     acnh_perf_is_distant_onscreen_villager(m, (uint64_t)npc_actor, sb_far_dist));
                bool sb_skip = false;
                if (far55_active &&
                    acnh_perf_should_throttle_onscreen_npc_secondary((uint64_t)npc_actor, 3u)) {
                    sb_skip = true;
                } else if (!sb_ui_preview && (
#ifndef GAME_HOT_HLE_STANDALONE
                    acnh_perf_villager_mode_a_skipped((uint64_t)npc_actor) ||
#endif
                    acnh_perf_villager_bg_15hz_skip(m, (uint64_t)npc_actor, mc_flags, false))) {
                    // Wave N N2 Mode B + Wave Q5 Mode A + Wave T2: lockstep for off-screen/crowd/far Villagers
                    // (allow_moving=false keeps foreground <= 35u ear/tail bounce at native 30 Hz!)
                    sb_skip = true;
                }
                uint32_t sb_set = ((o19 >> 6) ^ (o19 >> 12)) & 63u;
                uint32_t sb_cur = acnh_perf_get_frame_count32();
                uint32_t sb_ep  = t35_heap_epoch();
                if (sb_skip) {
                    t35_bucket_lock(sb_set);
                    T35SbSkipBankEnt *ent = NULL;
                    if (s_t35_sb_skip_bank[sb_set][0].o19 == o19 &&
                        s_t35_sb_skip_bank[sb_set][0].heap_epoch == sb_ep) {
                        ent = &s_t35_sb_skip_bank[sb_set][0];
                    } else if (s_t35_sb_skip_bank[sb_set][1].o19 == o19 &&
                               s_t35_sb_skip_bank[sb_set][1].heap_epoch == sb_ep) {
                        ent = &s_t35_sb_skip_bank[sb_set][1];
                    } else {
                        uint32_t w = s_t35_sb_skip_lru[sb_set] & 1u;
                        s_t35_sb_skip_lru[sb_set] = (uint8_t)(w ^ 1u);
                        ent = &s_t35_sb_skip_bank[sb_set][w];
                        ent->heap_epoch      = sb_ep;
                        ent->o19             = o19;
                        ent->last_skip_frame = 0u;
                        ent->skip_cnt        = 0u;
                    }
                    if (sb_cur == 0u || ent->last_skip_frame != sb_cur) {
                        if (ent->skip_cnt < 2u) ent->skip_cnt++;
                        ent->last_skip_frame = sb_cur;
                    }
                    t35_bucket_unlock(sb_set);

                    // Throttled frame: skip heavy IK/spring solver (02f4fbe0) & slerp (02f51670).
                    // If any bone holds a non-identity pose, re-apply cached bones[i]+0x10 onto
                    // scratch pose buffer so there is ZERO snap-back jitter!
                    if (t35_springbone_has_non_identity_pose(m, o19)) {
                        uint64_t p18 = m_ld64(m, o19 + 0x18u);
                        int32_t  idx = (int32_t)m_ld32(m, o19 + 0x28u);
                        uint32_t cap = m_ld32(m, o19 + 0x90u);
                        uint64_t arr = m_ld64(m, o19 + 0x98u);
                        if (t35_va_ok(p18, 0x10u) && t35_va_ok(arr, 0x88u) && idx >= 0 && (uint32_t)idx < cap) {
                            uint32_t elem = (uint32_t)arr + (uint32_t)((int64_t)idx * 0x88ll);
                            uint64_t p80  = m_ld64(m, elem + 0x80u);
                            if (t35_va_ok(p80, 0x674u)) {
                                if (m_ld8(m, (uint32_t)p80 + 0x670u) != 0u) {
                                    uint64_t x20 = m_ld64(m, (uint32_t)p18 + 8u);
                                    uint32_t cnt = m_ld32(m, o19 + 0x70u);
                                    if (x20 != 0ull && cnt != 0u) {
                                        uint32_t x22 = m_ldp32(m, o19 + 0x78u) + 0x32u;
                                        for (uint32_t i = cnt; i != 0u; i--, x22 += 0x40u) {
                                            int32_t s_m2 = (int32_t)(int16_t)m_ld16(m, x22 - 2u);
                                            if (s_m2 == -1) continue;
                                            int32_t s_0  = (int32_t)(int16_t)m_ld16(m, x22);
                                            if (s_0 == -1) continue;
                                            // Identity PhiveXf (28B): quat=(0,0,0,1), pos=(0,0,0)
                                            m_st64(m, (uint32_t)sp + 0x00u, 0ull);
                                            m_st64(m, (uint32_t)sp + 0x08u, 0x3f80000000000000ull);
                                            m_st64(m, (uint32_t)sp + 0x10u, 0ull);
                                            m_st32(m, (uint32_t)sp + 0x18u, 0u);
                                            c->x[0] = x20;
                                            c->x[1] = sp;
                                            c->x[2] = (uint64_t)(uint32_t)s_0;
                                            t35_call_hle(c, hle_game_02f56a30, 0x02f56a30ull, 0x02f4e660ull);
                                            c->x[0] = p18;
                                            c->x[1] = (uint64_t)(uint32_t)s_0;
                                            c->x[2] = sp;
                                            t35_call_hle(c, hle_game_02f57fe0, 0x02f57fe0ull, 0x02f4e670ull);
                                        }
                                    }
                                }
                                // sp+0x20: ref_xf (28B), sp+0x00: inv_ref_xf (28B)
                                c->x[0] = x19;
                                c->x[8] = sp + 0x20ull;
                                t35_call_hle(c, hle_game_02f4fa60, 0x02f4fa60ull, 0x02f4f794ull);
                                m_st64(m, (uint32_t)sp + 0x00u, 0ull);
                                m_st64(m, (uint32_t)sp + 0x08u, 0x3f80000000000000ull);
                                m_st64(m, (uint32_t)sp + 0x10u, 0ull);
                                m_st32(m, (uint32_t)sp + 0x18u, 0u);
                                c->x[0] = sp;
                                c->x[1] = sp + 0x20ull;
                                t35_call_hle(c, hle_game_02f46bc0, 0x02f46bc0ull, 0x02f4f7a8ull);
                                c->x[0] = x19;
                                c->x[1] = sp + 0x20ull;
                                c->x[2] = sp;
                                t35_call_hle(c, hle_game_02f518b0, 0x02f518b0ull, 0x02f4f814ull);
                            }
                        }
                    }
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                // Active (run/wake) frame: flush exact banked dt (2.0f*dt for 15 Hz, 3.0f*dt for 10 Hz)!
                uint32_t banked_skips = 0u;
                t35_bucket_lock(sb_set);
                for (uint32_t w = 0u; w < 2u; w++) {
                    T35SbSkipBankEnt *ent = &s_t35_sb_skip_bank[sb_set][w];
                    if (ent->o19 == o19 && ent->skip_cnt > 0u) {
                        if (ent->heap_epoch == sb_ep &&
                            (sb_cur == 0u || (sb_cur - ent->last_skip_frame) <= 3u)) {
                            banked_skips = (uint32_t)ent->skip_cnt;
                        }
                        ent->skip_cnt = 0u;
                        break;
                    }
                }
                t35_bucket_unlock(sb_set);
                if (banked_skips == 0u && sb_cur == 0u && far55_active) {
                    banked_skips = 2u;
                }
                if (banked_skips > 0u) {
                    float dt_in = u32_to_f32(le_ld32(v8.b));
                    if (isfinite(dt_in) && dt_in > 0.0f && dt_in <= 2.0f) {
                        float scaled = (float)(banked_skips + 1u) * dt_in;
                        if (scaled > 0.25f) scaled = 0.25f;
                        uint8_t *dst = v8.b;
                        le_st32(dst, f32_to_u32(scaled));
                        *(acnh_u32u *)(dst + 4) = 0u;
                        *(acnh_u64u *)(dst + 8) = 0ull;
                    }
                }
            }
        }
#endif
        c->v[0]  = v8;
        c->x[0]  = x19;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        if (state == 0u) {
            t35_tailcall_hle(c, hle_game_02f4eaa0, 0x02f4eaa0ull);
        } else if (state == 1u) {
            t35_tailcall_hle(c, hle_game_02f4f400, 0x02f4f400ull);
        } else {
            t35_tailcall_hle(c, hle_game_02f4f6d0, 0x02f4f6d0ull);
        }
        return;
    }

    if (state == 4u) {
        int32_t  idx   = (int32_t)m_ld32(m, o19 + 0x28u);
        uint32_t arr98 = m_ldp32(m, o19 + 0x98u);
        uint32_t cap90 = m_ld32(m, o19 + 0x90u);
        uint32_t elem  = (cap90 > (uint32_t)idx)
                             ? (uint32_t)((int64_t)arr98 + (int64_t)idx * 0x88ll)
                             : arr98;
        uint64_t p80 = m_ld64(m, elem + 0x80u);
        if (p80 != 0ull && m_ld8(m, (uint32_t)p80 + 0x670u) != 0u) {
            uint64_t p18 = m_ld64(m, o19 + 0x18u);
            if (p18 != 0ull) {
                uint64_t x20 = m_ld64(m, (uint32_t)p18 + 8u);
                uint32_t cnt = m_ld32(m, o19 + 0x70u);
                if (x20 != 0ull && cnt != 0u) {
                    uint32_t x22 = m_ldp32(m, o19 + 0x78u) + 0x32u;
                    for (uint32_t i = cnt; i != 0u; i--, x22 += 0x40u) {
                        int32_t s_m2 = (int32_t)(int16_t)m_ld16(m, x22 - 2u);
                        if (s_m2 == -1) continue;
                        int32_t s_0  = (int32_t)(int16_t)m_ld16(m, x22);
                        if (s_0 == -1) continue;

                        c->x[0] = sp;
                        t35_call(c, 0x02f46990ull, 0x02f4e650ull);

                        c->x[0] = x20;
                        c->x[1] = sp;
                        c->x[2] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, x22);
                        t35_call(c, 0x02f56a30ull, 0x02f4e660ull);

                        c->x[0] = m_ld64(m, o19 + 0x18u);
                        c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)m_ld16(m, x22);
                        c->x[2] = sp;
                        t35_call_hle(c, hle_game_02f57fe0, 0x02f57fe0ull, 0x02f4e670ull);
                    }
                }
            }
        }
        m_st32(m, o19 + 0x5cu, 0u);
        m_st32(m, o19 + 0x64u, 3u);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

ACNH_HOT void hle_game_02f4e4f0(Cpu *c) {
    t35_springbone_dispatch_impl(c, 0u);
}

// Helper for 0x02f55e20 hysteresis step (0-ULP exact ARM64 fcmp semantics)
static uint32_t t35_hysteresis_step(uint32_t st, float s0, float s2, float s1, float s3) {
    if (st == 0u) {
        s2 = s2 + s3;
        if (s2 > s0) return 0u;
    } else if (st == 2u) {
        s1 = s1 - s3;
        if (s2 > s0) return 0u;
    } else {
        if (st == 1u) {
            s1 = s1 + s3;
            s2 = s2 - s3;
        }
        if (s2 > s0) return 0u;
    }
    return (s1 < s0) ? 2u : 1u;
}

// 8. 0x02f55e20 (69 insns): EyeDir hysteresis updater
ACNH_HOT void hle_game_02f55e20(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t o19 = (uint32_t)c->x[0];
    uint64_t p8  = m_ld64(m, o19 + 8u);
    if (p8 == 0ull) return;

    uint64_t sp = saved_sp - 0x20ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = p8;
    c->x[1] = sp + 0x0cull; // x29 - 4
    c->x[2] = sp + 0x08ull;
    c->x[3] = 0ull;
    t35_call(c, 0x02f51df0ull, 0x02f55e48ull);

    float s0_a = m_ldf32(m, sp32 + 0x0cu);
    float s2_a = m_ldf32(m, o19 + 0x1cu);
    float s1_a = m_ldf32(m, o19 + 0x20u);
    float s3_a = m_ldf32(m, o19 + 0x2cu);
    uint32_t st_a = m_ld32(m, o19 + 0x14u);
    m_st32(m, o19 + 0x14u, t35_hysteresis_step(st_a, s0_a, s2_a, s1_a, s3_a));

    float s0_b = m_ldf32(m, sp32 + 0x08u);
    float s3_b = m_ldf32(m, o19 + 0x30u);
    float s2_b = m_ldf32(m, o19 + 0x24u);
    float s1_b = m_ldf32(m, o19 + 0x28u);
    uint32_t st_b = m_ld32(m, o19 + 0x18u);
    m_st32(m, o19 + 0x18u, t35_hysteresis_step(st_b, s0_b, s2_b, s1_b, s3_b));

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 9. 0x02f55f40 (45 insns, pure leaf): EyeDir enum mapper
ACNH_HOT void hle_game_02f55f40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0 = (uint32_t)c->x[0];
    if ((m_ld8(m, o0 + 0x10u) & 1u) != 0u) {
        uint32_t w14 = m_ld32(m, o0 + 0x14u);
        if (w14 == 0u) { c->x[0] = 1ull; return; }
        if (w14 == 2u) { c->x[0] = 2ull; return; }
        uint32_t w18 = m_ld32(m, o0 + 0x18u);
        c->x[0] = (w18 == 2u) ? 3ull : ((w18 == 0u) ? 4ull : 0ull);
    } else {
        uint32_t w18 = m_ld32(m, o0 + 0x18u);
        if (w18 == 0u) { c->x[0] = 4ull; return; }
        if (w18 == 2u) { c->x[0] = 3ull; return; }
        uint32_t w14 = m_ld32(m, o0 + 0x14u);
        c->x[0] = (w14 == 2u) ? 2ull : ((w14 == 0u) ? 1ull : 0ull);
    }
}

// Shared helper for AS blackboard cold "%s.as" formatting path (0x02f29820/b60/c70/d90/fb0)
static void t35_as_bb_cold_fmt(Cpu *c, uint64_t sp, uint32_t o19, uint64_t lr1, uint64_t lr2) {
    uint8_t *m = c->mem;
    uint32_t sp32 = (uint32_t)sp;
    uint64_t vt0  = m_ld64(m, 0x042d0670u) + 0x10ull;
    m_st64(m, sp32 + 8u,    vt0);
    m_st64(m, sp32 + 0x10u, sp + 0x1cull);
    m_st32(m, sp32 + 0x18u, 0x100u);

    c->x[0] = sp + 8ull;
    t35_call_hle(c, hle_game_02990780, 0x02990780ull, lr1);

    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t buf = m_ldp32(m, sp32 + 0x10u);
    m_st8(m, buf, nul);
    m_st64(m, sp32 + 8u, m_ld64(m, 0x042d07a0u) + 0x10ull);

    uint32_t p10 = m_ldp32(m, o19 + 0x10u);
    uint32_t p8  = m_ldp32(m, p10 + 8u);
    int64_t  o24 = (int64_t)(int32_t)m_ld32(m, p8 + 0x24u);
    int64_t  o8  = (int64_t)(int32_t)m_ld32(m, p8 + 8u);
    uint64_t str_arg = (uint64_t)((int64_t)p8 + o24 + o8);

    c->x[0] = sp + 8ull;
    c->x[1] = 0x039b23d4ull; // "%s.as"
    c->x[2] = str_arg;
    t35_call(c, 0x02990820ull, lr2);
}

// Fast-path element address calculator for AS blackboard getters.
// Returns 1 and writes elem_va when w8 >= 0x60000000; returns 0 when w8 < 0x60000000.
ACNH_ALWAYS_INLINE int t35_as_bb_fast_addr(const uint8_t *m, uint32_t o0, uint32_t p1,
                                           int32_t w2, uint32_t *out_addr) {
    int32_t w8 = (int32_t)m_ld32(m, p1 + 8u);
    if (w8 < 0x60000000) return 0;
    uint32_t base  = m_ldp32(m, o0 + 0x88u);
    uint32_t idx   = (uint32_t)(w8 - 0x60000000);
    uint32_t cap   = m_ld32(m, o0 + 0x80u);
    uint32_t entry = (cap > idx) ? (uint32_t)((int64_t)base + (int64_t)(int32_t)idx * 0x32ll) : base;
    uint32_t off   = (uint32_t)m_ld8(m, (uint32_t)((int64_t)entry + (int64_t)w2) + 0x20u);
    *out_addr = entry + off;
    return 1;
}

// 10. 0x02f29d90 (65 insns): AS blackboard int getter
ACNH_HOT void hle_game_02f29d90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint32_t o19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint64_t p1  = m_ld64(m, o19);
    if (__builtin_expect(p1 != 0ull, 1)) {
        uint32_t addr;
        if (t35_as_bb_fast_addr(m, o0, (uint32_t)p1, w2, &addr)) {
            c->x[0] = (uint64_t)m_ld32(m, addr);
            return;
        }
        c->x[0] = m_ld64(m, o19 + 0x10u);
        c->x[1] = p1;
        t35_tailcall(c, 0x02f2f250ull);
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x140ull;
    c->sp = sp;
    t35_as_bb_cold_fmt(c, sp, o19, 0x02f29e20ull, 0x02f29e6cull);
    c->x[0]  = 0ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 11. 0x018047d0 (34 insns): HumanHead ModelCallback
ACNH_HOT void hle_game_018047d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x21 = c->x[0];
    uint64_t x19 = c->x[1];
    uint32_t o21 = (uint32_t)x21;
    int64_t  idx0 = (int64_t)(int16_t)m_ld16(m, o21 + 0x398u);
    if (idx0 == -1ll) return;
    int32_t  idx1 = (int32_t)(int16_t)m_ld16(m, o21 + 0x39au);
    if (idx1 == -1) return;

    uint64_t sp = saved_sp - 0x70ull;
    c->sp = sp;

    uint32_t arr38 = m_ldp32(m, (uint32_t)x19 + 0x38u);
    uint32_t uptr  = m_ldp32(m, (uint32_t)((int64_t)arr38 + (idx0 << 3)));
    uint64_t obj   = m_ld64(m, uptr);
    uint64_t vfn60 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x60u);

    c->x[0] = obj;
    c->x[1] = sp + 0x10ull;
    c->x[2] = sp;
    c->x[3] = (uint64_t)(uint32_t)idx1;
    t35_call(c, vfn60, 0x01804828ull);

    m_st32(m, (uint32_t)sp + 0x1cu, m_ld32(m, o21 + 0x3a0u));

    c->x[0] = x19;
    c->x[1] = x21 + 0x398ull;
    c->x[2] = sp + 0x10ull;
    c->x[3] = sp;
    t35_call_hle(c, hle_game_02ab6b50, 0x02ab6b50ull, 0x01804844ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 12. 0x02ab6b50 (11 insns): ModelUnit setBoneSRT vtable trampoline
ACNH_HOT void hle_game_02ab6b50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0 = (uint32_t)c->x[0];
    uint32_t o1 = (uint32_t)c->x[1];
    uint64_t x2 = c->x[2];
    uint64_t x3 = c->x[3];
    int64_t  idx0 = (int64_t)(int16_t)m_ld16(m, o1);
    int32_t  idx1 = (int32_t)(int16_t)m_ld16(m, o1 + 2u);
    uint32_t arr38 = m_ldp32(m, o0 + 0x38u);
    uint32_t uptr  = m_ldp32(m, (uint32_t)((int64_t)arr38 + (idx0 << 3)));
    uint64_t obj   = m_ld64(m, uptr);
    uint64_t vfn48 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x48u);
    c->x[0] = obj;
    c->x[1] = x2;
    c->x[2] = x3;
    c->x[3] = (uint64_t)(uint32_t)idx1;
    t35_tailcall(c, vfn48);
}

// ============================================================================
// BATCH 2: HumanModel P2 COLD Bombs & Leaves (25 PCs)
// ============================================================================

// 13. 0x02f29820 (71 insns): AS blackboard string getter
ACNH_HOT void hle_game_02f29820(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint32_t o19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint64_t p1  = m_ld64(m, o19);
    if (__builtin_expect(p1 != 0ull, 1)) {
        uint32_t addr;
        if (t35_as_bb_fast_addr(m, o0, (uint32_t)p1, w2, &addr)) {
            c->x[0] = m_ld64(m, addr);
            return;
        }
        c->x[0] = m_ld64(m, o19 + 0x10u);
        c->x[1] = p1;
        t35_tailcall(c, 0x02f2f200ull);
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x140ull;
    c->sp = sp;
    t35_as_bb_cold_fmt(c, sp, o19, 0x02f298b0ull, 0x02f298fcull);
    uint64_t emp = m_ld64(m, 0x042d07a8u);
    t35_call_ss_term(c, emp, 0x02f29914ull);
    c->x[0]  = m_ld64(m, (uint32_t)emp + 8u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 14. 0x02f29c70 (71 insns): AS blackboard string getter (twin)
ACNH_HOT void hle_game_02f29c70(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint32_t o19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint64_t p1  = m_ld64(m, o19);
    if (__builtin_expect(p1 != 0ull, 1)) {
        uint32_t addr;
        if (t35_as_bb_fast_addr(m, o0, (uint32_t)p1, w2, &addr)) {
            c->x[0] = m_ld64(m, addr);
            return;
        }
        c->x[0] = m_ld64(m, o19 + 0x10u);
        c->x[1] = p1;
        t35_tailcall(c, 0x02f2f200ull);
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x140ull;
    c->sp = sp;
    t35_as_bb_cold_fmt(c, sp, o19, 0x02f29d00ull, 0x02f29d4cull);
    uint64_t emp = m_ld64(m, 0x042d07a8u);
    t35_call_ss_term(c, emp, 0x02f29d64ull);
    c->x[0]  = m_ld64(m, (uint32_t)emp + 8u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 15. 0x02f29b60 (67 insns): AS blackboard bool getter
ACNH_HOT void hle_game_02f29b60(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint32_t o19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint64_t p1  = m_ld64(m, o19);
    if (__builtin_expect(p1 != 0ull, 1)) {
        uint32_t addr;
        if (t35_as_bb_fast_addr(m, o0, (uint32_t)p1, w2, &addr)) {
            c->x[0] = (m_ld32(m, addr) != 0u) ? 1ull : 0ull;
            return;
        }
        c->x[0] = m_ld64(m, o19 + 0x10u);
        c->x[1] = p1;
        t35_tailcall(c, 0x02f2f2d0ull);
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x140ull;
    c->sp = sp;
    t35_as_bb_cold_fmt(c, sp, o19, 0x02f29bf8ull, 0x02f29c44ull);
    c->x[0]  = 0ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 16. 0x02f29fb0 (66 insns): AS blackboard vec3 pointer getter
ACNH_HOT void hle_game_02f29fb0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint32_t o19 = (uint32_t)c->x[1];
    int32_t  w2  = (int32_t)c->x[2];
    uint64_t p1  = m_ld64(m, o19);
    if (__builtin_expect(p1 != 0ull, 1)) {
        uint32_t addr;
        if (t35_as_bb_fast_addr(m, o0, (uint32_t)p1, w2, &addr)) {
            c->x[0] = (uint64_t)addr;
            return;
        }
        c->x[0] = m_ld64(m, o19 + 0x10u);
        c->x[1] = p1;
        t35_tailcall(c, 0x02f2f310ull);
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp = saved_sp - 0x140ull;
    c->sp = sp;
    t35_as_bb_cold_fmt(c, sp, o19, 0x02f2a040ull, 0x02f2a08cull);
    c->x[0]  = m_ld64(m, 0x042d06b0u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 17. 0x01047040 (5 insns): ModelComp queryAnimEventA -> 02662620
ACNH_HOT void hle_game_01047040(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    c->x[0] = p;
    if (p == 0ull) return;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)c->x[1]);
    t35_tailcall(c, 0x02662620ull);
}

// 18. 0x01047060 (5 insns): ModelComp queryAnimEventB -> 02662800
ACNH_HOT void hle_game_01047060(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    c->x[0] = p;
    if (p == 0ull) return;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)c->x[1]);
    t35_tailcall(c, 0x02662800ull);
}

// 19. 0x01046f20 (4 insns): ModelComp hasAnim -> 02662020
ACNH_HOT void hle_game_01046f20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    c->x[0] = p;
    if (p == 0ull) return;
    t35_tailcall(c, 0x02662020ull);
}

// 20. 0x01046dc0 (19 insns): ModelComp setAnimBlendAndFlag
ACNH_HOT void hle_game_01046dc0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    uint32_t o20 = (uint32_t)x20;
    uint64_t p   = m_ld64(m, o20 + 0x890u);
    if (p == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];

    c->sp = saved_sp - 0x20ull;
    c->x[0] = p;
    c->x[1] = (uint64_t)w19;
    v_setf32_zero_hi(c, 0u, (float)w1); // ucvtf s0, w1
    t35_call(c, 0x02661e10ull, 0x01046de8ull);

    c->x[0]  = m_ld64(m, o20 + 0x890u);
    c->x[1]  = (uint64_t)w19;
    c->x[2]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
    t35_tailcall(c, 0x02661720ull);
}

// 21. 0x01805fc0 (28 insns): HumanModel playAnimIfExists
ACNH_HOT void hle_game_01805fc0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x23 = c->x[0];
    uint64_t x22 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];
    uint32_t w21 = (uint32_t)c->x[4];

    c->sp = saved_sp - 0x40ull;
    t35_call_hle(c, hle_game_01046f20, 0x01046f20ull, 0x01805fecull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = x23;
    c->x[1] = x22;
    c->x[2] = (uint64_t)w20;
    c->x[3] = (uint64_t)w19;
    c->x[4] = (uint64_t)(w21 & 1u);
    t35_tailcall(c, 0x01046aa0ull);
}

// 22. 0x01805630 (29 insns): HumanModel playAnimIfNotPlaying
ACNH_HOT void hle_game_01805630(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x23 = c->x[0];
    uint64_t x22 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    uint32_t w19 = (uint32_t)c->x[3];
    uint32_t w21 = (uint32_t)c->x[4];

    c->sp   = saved_sp - 0x40ull;
    c->x[2] = (uint64_t)w19;
    t35_call_hle(c, hle_game_01046c90, 0x01046c90ull, 0x01805660ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = x23;
    c->x[1] = x22;
    c->x[2] = (uint64_t)w20;
    c->x[3] = (uint64_t)w19;
    c->x[4] = (uint64_t)(w21 & 1u);
    t35_tailcall(c, 0x01046aa0ull);
}

// 23. 0x018055b0 (30 insns): HumanModel playDefaultAnimIfSet
ACNH_HOT void hle_game_018055b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;
    uint8_t  ch  = m_ld8(m, m_ldp32(m, o19 + 0x950u));
    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    if (ch == nul) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x20 = x19 + 0x948ull;
    c->sp   = saved_sp - 0x20ull;
    c->x[0] = x19;
    c->x[1] = x20;
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_01046c90, 0x01046c90ull, 0x018055fcull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x19;
        c->x[1] = x20;
        c->x[2] = 0xaull;
        c->x[3] = 0ull;
        c->x[4] = 0ull;
        t35_call(c, 0x01046aa0ull, 0x01805618ull);
    }
    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 24. 0x01806040 (36 insns): HumanModel playStopAnim
ACNH_HOT void hle_game_01806040(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    uint8_t  ch  = m_ld8(m, m_ldp32(m, (uint32_t)x19 + 8u));
    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    if (ch == nul) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    c->sp   = saved_sp - 0x20ull;
    c->x[0] = x20;
    c->x[1] = x19;
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_01046c90, 0x01046c90ull, 0x01806088ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    c->x[0] = x20;
    c->x[1] = x19;
    t35_call_hle(c, hle_game_01046f20, 0x01046f20ull, 0x018060a0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = 0xaull;
        c->x[3] = 0ull;
        c->x[4] = 0ull;
        t35_call(c, 0x01046aa0ull, 0x018060bcull);
    }
    t35_call(c, 0x01e5aba0ull, 0x018060c0ull);
    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 25. 0x017d4000 (73 insns): HumanModelComp getEquipActor
ACNH_HOT void hle_game_017d4000(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t o0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];

    uint32_t slot_off = (w2 == 1u) ? 0xbb8u : ((w2 != 0u) ? 0xbc0u : 0xbb0u);
    uint64_t p8 = m_ld64(m, o0 + slot_off);
    if (p8 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t p8_32 = (uint32_t)p8;
    uint32_t bit   = m_ld32(m, p8_32 + 0x10u) & 1u;
    uint32_t id    = m_ld32(m, p8_32 + (bit << 5) + 0x28u);
    if (id == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    // x29 = sp + 0x30; [x29 - 8] = sp + 0x28
    m_st32(m, sp32 + 0x28u, w1);
    m_st32(m, sp32 + 0x2cu, w2);
    m_st32(m, sp32 + 0x18u, id);

    c->x[0] = sp + 8ull;
    c->x[1] = sp + 0x18ull;
    c->x[2] = sp + 0x28ull;
    c->x[3] = 0ull;
    t35_call(c, 0x0103fb30ull, 0x017d406cull);

    uint64_t res = 0ull;
    uint64_t obj = m_ld64(m, sp32 + 8u);
    if (obj != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x11u) != 0u) {
        res = m_ld64(m, (uint32_t)obj + 0x60u);
        t35_init_rtti_guard(c, 0x042d3448u, 0x042d1908u, 0x042d3450u, 0x017d40f4ull, 0x017d411cull);
        if (res != 0ull) {
            uint64_t vfn10 = m_ld64(m, m_ldp32(m, (uint32_t)res) + 0x10u);
            c->x[0] = res;
            c->x[1] = m_ld64(m, 0x042d3450u);
            t35_call(c, vfn10, 0x017d40b4ull);
            if ((c->x[0] & 1ull) == 0ull) {
                res = 0ull;
            }
        }
    }

    c->x[0] = sp + 8ull;
    t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x017d40d4ull);

    c->x[0]  = res;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Helper: query anim slot (bit 1 of [x19 + 0xdc0] if [x19 + 0x890] != 0)
ACNH_ALWAYS_INLINE uint32_t t35_human_anim_slot(const uint8_t *m, uint32_t o19) {
    if (m_ld64(m, o19 + 0x890u) == 0ull) return 0u;
    return (m_ld32(m, o19 + 0xdc0u) & 2u) ? 1u : 0u;
}

// 26. 0x017d36d0 (547 insns): HumanModelComp P2 anim/Stop updater
ACNH_HOT void hle_game_017d36d0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;

    uint64_t sp   = saved_sp - 0x110ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    // x29 = sp + 0x100; [x29 - 0x78] = sp + 0x88; [x29 - 0x68] = sp + 0x98; [x29 - 0x60] = sp + 0xa0
    m_st64(m, sp32 + 0x88u, 0ull);
    m_st64(m, sp32 + 0x90u, 0ull);
    m_st64(m, sp32 + 0x98u, 0ull);
    m_st64(m, sp32 + 0xa0u, 0ull);

    uint32_t slot = t35_human_anim_slot(m, o19);
    m_st32(m, sp32 + 0x10u, 0x28u);
    m_st32(m, sp32 + 0x68u, slot);
    c->x[0] = x19;
    c->x[1] = sp + 0x10ull;
    c->x[2] = sp + 0x88ull;
    c->x[3] = (uint64_t)slot;
    t35_call_hle(c, hle_game_01047040, 0x01047040ull, 0x017d375cull);
    uint32_t hit = (uint32_t)(c->x[0] & 1ull);
    if (hit == 0u) {
        m_st32(m, sp32 + 0x10u, 0x28u);
        m_st32(m, sp32 + 0x68u, 2u);
        c->x[0] = x19;
        c->x[1] = sp + 0x10ull;
        c->x[2] = sp + 0x88ull;
        c->x[3] = 2ull;
        t35_call_hle(c, hle_game_01047040, 0x01047040ull, 0x017d3780ull);
        hit = (uint32_t)(c->x[0] & 1ull);
    }

    if (hit != 0u) {
        uint32_t p48 = m_ldp32(m, o19 + 0x48u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, p48 + 0x230u);
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_017d4000, 0x017d4000ull, 0x017d3798ull);
        uint64_t x20 = c->x[0];
        if (x20 != 0ull) {
            uint64_t blk = m_ld64(m, sp32 + 0xa0u);
            uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
            int played_exists = 0;
            if (blk != 0ull) {
                c->x[0] = m_ld64(m, sp32 + 0x98u);
                c->x[1] = blk;
                c->x[2] = 0ull;
                t35_call_hle(c, hle_game_02f29820, 0x02f29820ull, 0x017d37b4ull);
                m_st64(m, sp32 + 0x10u, ss_vt);
                m_st64(m, sp32 + 0x18u, c->x[0]);

                uint64_t blk2 = m_ld64(m, sp32 + 0xa0u);
                if (blk2 != 0ull) {
                    c->x[0] = m_ld64(m, sp32 + 0x98u);
                    c->x[1] = blk2;
                    c->x[2] = 1ull;
                    t35_call_hle(c, hle_game_02f29b60, 0x02f29b60ull, 0x017d37d8ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = x20;
                        c->x[1] = sp + 0x10ull;
                        c->x[2] = 0xaull;
                        c->x[3] = 0ull;
                        c->x[4] = 0ull;
                        t35_call_hle(c, hle_game_01805fc0, 0x01805fc0ull, 0x017d37f4ull);
                        played_exists = 1;
                    }
                }
            } else {
                m_st64(m, sp32 + 0x10u, ss_vt);
                m_st64(m, sp32 + 0x18u, 0ull);
            }
            if (!played_exists) {
                c->x[0] = x20;
                c->x[1] = sp + 0x10ull;
                c->x[2] = 0xaull;
                c->x[3] = 0ull;
                c->x[4] = 0ull;
                t35_call_hle(c, hle_game_01805630, 0x01805630ull, 0x017d3820ull);
            }
            m_st32(m, sp32 + 0x68u, 6u);
            m_st32(m, o19 + 0xd1cu, m_ld32(m, o19 + 0xd1cu) | (1u << 6));
        }
    }

    // Second half: check bit 6 of [x19 + 0xd1c]
    m_st32(m, sp32 + 0x10u, 6u);
    if ((m_ld32(m, o19 + 0xd1cu) & (1u << 6)) == 0u) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    m_st64(m, sp32 + 0x68u, 0ull);
    m_st64(m, sp32 + 0x70u, 0ull);
    m_st64(m, sp32 + 0x78u, 0ull);
    m_st64(m, sp32 + 0x80u, 0ull);

    uint32_t slot2 = t35_human_anim_slot(m, o19);
    m_st32(m, sp32 + 0x10u, 0x13u);
    m_st32(m, sp32, slot2);
    c->x[0] = x19;
    c->x[1] = sp + 0x10ull;
    c->x[2] = sp + 0x68ull;
    c->x[3] = (uint64_t)slot2;
    t35_call_hle(c, hle_game_01047060, 0x01047060ull, 0x017d38fcull);
    uint32_t hit2 = (uint32_t)(c->x[0] & 1ull);
    if (hit2 == 0u) {
        m_st32(m, sp32 + 0x10u, 0x13u);
        m_st32(m, sp32, 2u);
        c->x[0] = x19;
        c->x[1] = sp + 0x10ull;
        c->x[2] = sp + 0x68ull;
        c->x[3] = 2ull;
        t35_call_hle(c, hle_game_01047060, 0x01047060ull, 0x017d3920ull);
        hit2 = (uint32_t)(c->x[0] & 1ull);
    }

    if (hit2 != 0u) {
        uint32_t p48 = m_ldp32(m, o19 + 0x48u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, p48 + 0x230u);
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_017d4000, 0x017d4000ull, 0x017d3938ull);
        uint64_t x20 = c->x[0];
        if (x20 == 0ull) {
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        uint64_t blk = m_ld64(m, sp32 + 0x80u);
        uint64_t str_ptr = 0ull;
        if (blk != 0ull) {
            c->x[0] = m_ld64(m, sp32 + 0x78u);
            c->x[1] = blk;
            c->x[2] = 0ull;
            t35_call_hle(c, hle_game_02f29c70, 0x02f29c70ull, 0x017d3954ull);
            str_ptr = c->x[0];
        }
        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x18u, str_ptr);
        c->x[0] = x20;
        c->x[1] = sp + 0x10ull;
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_01046c90, 0x01046c90ull, 0x017d3a74ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        c->x[0] = x20;
        t35_call_hle(c, hle_game_018055b0, 0x018055b0ull, 0x017d3a80ull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = x20;
            c->x[1] = 0xaull;
            c->x[2] = 0ull;
            t35_call_hle(c, hle_game_01046dc0, 0x01046dc0ull, 0x017d3a94ull);
        }
        m_st32(m, sp32, 6u);
        m_st32(m, o19 + 0xd1cu, m_ld32(m, o19 + 0xd1cu) & ~(1u << 6));
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    // hit2 == 0: play default anim or construct "<anim>_Stop" / "<prefix>_Stop"
    uint32_t p48 = m_ldp32(m, o19 + 0x48u);
    c->x[0] = x19;
    c->x[1] = (uint64_t)m_ld32(m, p48 + 0x230u);
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_017d4000, 0x017d4000ull, 0x017d396cull);
    uint64_t x20 = c->x[0];
    if (x20 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x20;
    t35_call_hle(c, hle_game_018055b0, 0x018055b0ull, 0x017d3978ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x20;
        c->x[1] = 0ull;
        t35_call_hle(c, hle_game_01046e10, 0x01046e10ull, 0x017d3988ull);
        uint64_t x21 = c->x[0];

        // Construct FixedSafeString<0x40> at sp + 0x10
        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d0670u) + 0x10ull);
        m_st64(m, sp32 + 0x18u, sp + 0x24ull);
        m_st32(m, sp32 + 0x20u, 0x40u);
        c->x[0] = sp + 0x10ull;
        t35_call_hle(c, hle_game_02990780, 0x02990780ull, 0x017d39b4ull);

        uint8_t nul_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));
        m_st8(m, m_ldp32(m, sp32 + 0x18u), nul_ch);
        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d1298u) + 0x10ull);

        uint64_t dst22 = m_ld64(m, sp32 + 0x18u);
        t35_call_ss_term(c, x21, 0x017d39ecull);
        uint64_t src23 = m_ld64(m, (uint32_t)x21 + 8u);
        if (dst22 != src23) {
            t35_call_ss_term(c, x21, 0x017d3a08ull);
            uint32_t sptr = m_ldp32(m, (uint32_t)x21 + 8u);
            uint32_t len  = t35_sead_strlen3(m, sptr, nul_ch);
            int32_t  cap  = (int32_t)m_ld32(m, sp32 + 0x20u);
            int32_t  n    = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
            if (n > 0) {
                memcpy(m + (uint32_t)dst22, m + (uint32_t)src23, (size_t)n);
            }
            m_st8(m, (uint32_t)((int64_t)dst22 + (int64_t)n), nul_ch);
        }

        // Build SafeString("_Stop") at sp + 0x00 and append to sp + 0x10
        m_st64(m, sp32,      m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 8u, 0x03992105ull); // "_Stop"
        uint64_t dst_buf = m_ld64(m, sp32 + 0x18u);
        t35_call_ss_term(c, sp + 0x10ull, 0x017d3b14ull);
        uint32_t len26 = t35_sead_strlen3(m, m_ldp32(m, sp32 + 0x18u), nul_ch);
        uint32_t len27 = ((int32_t)len26 < 0) ? 0u : len26;

        t35_call_ss_term(c, sp, 0x017d3b80ull);
        uint32_t add_len = t35_sead_strlen3(m, m_ldp32(m, sp32 + 8u), nul_ch);
        int32_t  cap1    = (int32_t)m_ld32(m, sp32 + 0x20u);
        int32_t  avail1  = cap1 - (int32_t)len27;
        int32_t  w28     = ((int32_t)add_len < avail1) ? (int32_t)add_len : (avail1 - 1);
        if (w28 >= 1) {
            t35_call_ss_term(c, sp, 0x017d3c08ull);
            uint32_t s8 = m_ldp32(m, sp32 + 8u);
            memcpy(m + (uint32_t)dst_buf + len27, m + s8, (size_t)w28);
            int32_t end_pos = w28 + (int32_t)len27;
            if (end_pos > (int32_t)len26) {
                m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)end_pos), nul_ch);
            }
        }

        c->x[0] = x20;
        c->x[1] = sp + 0x10ull;
        t35_call_hle(c, hle_game_01046f20, 0x01046f20ull, 0x017d3c34ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x20;
            c->x[1] = sp + 0x10ull;
            t35_call_hle(c, hle_game_01806040, 0x01806040ull, 0x017d3c44ull);
        } else {
            // Try prefix before first '_' + "_Stop"
            t35_call_ss_term(c, x21, 0x017d3c58ull);
            uint32_t s_cur = m_ldp32(m, (uint32_t)x21 + 8u);
            uint32_t slen  = t35_sead_strlen3(m, s_cur, nul_ch);
            int32_t  under = -1;
            if ((int32_t)slen >= 1) {
                for (uint32_t k = 0u; k < slen; k++) {
                    if (m_ld8(m, s_cur + k) == 0x5fu) { // '_'
                        under = (int32_t)k;
                        break;
                    }
                }
            }
            if (under >= 1) {
                uint64_t d22 = m_ld64(m, sp32 + 0x18u);
                t35_call_ss_term(c, x21, 0x017d3cf8ull);
                uint64_t s1 = m_ld64(m, (uint32_t)x21 + 8u);
                if (d22 != s1) {
                    int32_t cap2 = (int32_t)m_ld32(m, sp32 + 0x20u);
                    int32_t n    = (cap2 > under) ? under : (cap2 - 1);
                    if (n > 0) {
                        memcpy(m + (uint32_t)d22, m + (uint32_t)s1, (size_t)n);
                    }
                    m_st8(m, (uint32_t)((int64_t)d22 + (int64_t)n), nul_ch);
                }
            } else {
                uint64_t d22 = m_ld64(m, sp32 + 0x18u);
                t35_call_ss_term(c, x21, 0x017d3d34ull);
                uint64_t s23 = m_ld64(m, (uint32_t)x21 + 8u);
                if (d22 != s23) {
                    t35_call_ss_term(c, x21, 0x017d3d50ull);
                    uint32_t sptr = m_ldp32(m, (uint32_t)x21 + 8u);
                    uint32_t len  = t35_sead_strlen3(m, sptr, nul_ch);
                    int32_t  cap2 = (int32_t)m_ld32(m, sp32 + 0x20u);
                    int32_t  n    = ((int32_t)len < cap2) ? (int32_t)len : (cap2 - 1);
                    if (n > 0) {
                        memcpy(m + (uint32_t)d22, m + (uint32_t)s23, (size_t)n);
                    }
                    m_st8(m, (uint32_t)((int64_t)d22 + (int64_t)n), nul_ch);
                }
            }

            uint64_t d21 = m_ld64(m, sp32 + 0x18u);
            t35_call_ss_term(c, sp + 0x10ull, 0x017d3ddcull);
            uint32_t len22 = t35_sead_strlen3(m, m_ldp32(m, sp32 + 0x18u), nul_ch);
            uint32_t len23 = ((int32_t)len22 < 0) ? 0u : len22;
            uint32_t stopl = t35_sead_strlen2(m, 0x03992105u, nul_ch);
            int32_t  cap3  = (int32_t)m_ld32(m, sp32 + 0x20u);
            int32_t  av3   = cap3 - (int32_t)len23;
            int32_t  w24   = ((int32_t)stopl < av3) ? (int32_t)stopl : (av3 - 1);
            if (w24 >= 1) {
                memcpy(m + (uint32_t)d21 + len23, m + 0x03992105u, (size_t)w24);
                int32_t end_pos = w24 + (int32_t)len23;
                if (end_pos > (int32_t)len22) {
                    m_st8(m, (uint32_t)((int64_t)d21 + (int64_t)end_pos), nul_ch);
                }
            }

            c->x[0] = x20;
            c->x[1] = sp + 0x10ull;
            t35_call_hle(c, hle_game_01046f20, 0x01046f20ull, 0x017d3ee0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = x20;
                c->x[1] = sp + 0x10ull;
                c->x[2] = 0xaull;
                c->x[3] = 0ull;
                c->x[4] = 0ull;
                t35_call_hle(c, hle_game_01805fc0, 0x01805fc0ull, 0x017d3efcull);
            }
        }
    }

    m_st32(m, sp32 + 0x10u, 6u);
    m_st32(m, o19 + 0xd1cu, m_ld32(m, o19 + 0xd1cu) & ~(1u << 6));

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 27. 0x017d1030 (72 insns): HumanModelComp calcP2 equip-anim state
ACNH_HOT void hle_game_017d1030(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint32_t o19 = (uint32_t)x19;
    uint64_t sp  = saved_sp - 0x30ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    uint64_t vfn350 = m_ld64(m, m_ldp32(m, o19) + 0x350u);
    c->x[0] = x19;
    c->x[8] = sp + 8ull; // indirect return pointer in x8!
    t35_call(c, vfn350, 0x017d1054ull);

    uint32_t out_val = 0u;
    // Check bit 3 of [x19 + 0xd1c]
    m_st32(m, sp32 + 0x1cu, 3u);
    if ((m_ld32(m, o19 + 0xd1cu) & (1u << 3)) == 0u) {
        uint32_t slot = t35_human_anim_slot(m, o19);
        m_st32(m, sp32 + 0x1cu, slot);
        c->x[0] = x19;
        c->x[1] = (uint64_t)slot;
        t35_call_hle(c, hle_game_01046e10, 0x01046e10ull, 0x017d10d8ull);
        uint32_t h58 = m_ld32(m, (uint32_t)c->x[0] + 0x58u);
        m_st32(m, sp32 + 0x18u, h58);
        c->x[0] = sp + 0x18ull;
        t35_call_hle(c, hle_game_017e58c0, 0x017e58c0ull, 0x017d10e8ull);
        int suppressed = 0;
        if (c->x[0] != 0ull) {
            m_st32(m, sp32 + 0x1cu, 8u);
            t35_call_hle(c, hle_game_017caf10, 0x017caf10ull, 0x017d10f8ull);
            if (c->x[0] != 0ull) {
                uint8_t b = m_ld8(m, (uint32_t)c->x[0] + 1u); // bit 8 => byte 1, bit 0
                if ((b & 1u) != 0u) {
                    suppressed = 1;
                }
            }
        }
        if (!suppressed) {
            c->x[0] = sp + 8ull;
            t35_call_hle(c, hle_game_017d3620, 0x017d3620ull, 0x017d113cull);
            out_val = (uint32_t)c->x[0];
        }
    }

    m_st32(m, o19 + 0xdf0u, out_val);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 28. 0x017d3620 (43 insns): HumanModelComp getItemAnimType
ACNH_HOT void hle_game_017d3620(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint64_t sp  = saved_sp - 0x50ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    t35_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d3638ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 0x18ull;
    c->x[1] = x19;
    t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d3648ull);

    c->x[0] = sp + 0x18ull;
    t35_call(c, 0x01a9d0b0ull, 0x017d3650ull);
    uint32_t kind = (uint32_t)c->x[0];
    m_st32(m, sp32 + 0x3cu, kind); // x29 - 4
    if (kind == 0x1bu) {
        c->x[0]  = 0x13ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 0x18ull;
    c->x[1] = 1ull;
    t35_call_hle(c, hle_game_01a9f140, 0x01a9f140ull, 0x017d3670ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    int32_t  k_s = (int32_t)m_ld32(m, sp32 + 0x3cu);
    uint64_t str_ptr;
    if ((uint32_t)k_s <= 0x40u) {
        t35_call_hle(c, hle_game_017e30f0, 0x017e30f0ull, 0x017d36a8ull);
        str_ptr = m_ld64(m, (uint32_t)((int64_t)c->x[0] + ((int64_t)k_s << 3)));
    } else {
        str_ptr = 0x039d4e28ull;
    }

    m_st64(m, sp32 + 8u,  m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x10u, str_ptr);
    c->x[0] = sp + 8ull;
    t35_call(c, 0x017d95a0ull, 0x017d36c4ull);
    int32_t r = (int32_t)c->x[0];
    c->x[0]  = (r < 0) ? 0ull : (uint64_t)(uint32_t)r;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 29. 0x01a9c290 (67 insns): ItemParam ctor / BCSV lookup
ACNH_HOT void hle_game_01a9c290(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint32_t o19 = (uint32_t)x19;
    uint32_t o20 = (uint32_t)x20;
    uint64_t sp  = saved_sp - 0x60ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    uint64_t vt = m_ld64(m, 0x042f3f38u) + 0x10ull;
    m_st64(m, o19, vt);
    t35_copy_item8(m, o19 + 8u, o20);
    m_st64(m, o19 + 0x10u, 0ull);

    c->x[0] = x19 + 8ull;
    t35_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01a9c2d8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t mgr_slot = m_ldp32(m, 0x042f3f40u);
        uint32_t mgr      = m_ldp32(m, mgr_slot);
        uint32_t item_id  = (uint32_t)m_ld16(m, o20);
        uint32_t base_id  = (uint32_t)m_ld16(m, mgr + 0x1f8u);
        uint32_t idx      = item_id - base_id;
        uint32_t cap      = m_ld32(m, mgr + 0x1d8u);
        if (idx < cap) {
            uint32_t tbl = m_ldp32(m, mgr + 0x1e0u);
            uint64_t x24 = m_ld64(m, (uint32_t)((int64_t)tbl + ((int64_t)(int32_t)idx << 3)));
            if (x24 != 0ull) {
                m_st64(m, sp32 + 8u, vt);
                t35_copy_item8(m, sp32 + 0x10u, o20);
                m_st64(m, sp32 + 0x18u, 0ull);

                c->x[0] = sp + 0x10ull;
                t35_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01a9c334ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st64(m, sp32 + 0x18u, x24);
                }

                c->x[0] = sp + 8ull;
                t35_call_hle(c, hle_game_01a9c3a0, 0x01a9c3a0ull, 0x01a9c344ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    uint32_t mgr2 = m_ldp32(m, mgr_slot);
                    c->x[0] = x20;
                    t35_call(c, 0x01f58a90ull, 0x01a9c354ull);
                    uint32_t id2  = ((uint32_t)c->x[0] & 0xffffu) - (uint32_t)m_ld16(m, mgr2 + 0x1f8u);
                    if (id2 < m_ld32(m, mgr2 + 0x1d8u)) {
                        uint32_t tbl2 = m_ldp32(m, mgr2 + 0x1e0u);
                        uint64_t p    = m_ld64(m, (uint32_t)((int64_t)tbl2 + ((int64_t)(int32_t)id2 << 3)));
                        if (p != 0ull) {
                            m_st64(m, o19 + 0x10u, p);
                        }
                    }
                } else {
                    m_st64(m, o19 + 0x10u, x24);
                }
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 30. 0x01f58d00 (41 insns): Item::isValid
ACNH_HOT void hle_game_01f58d00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0  = (uint32_t)c->x[0];
    uint64_t x19 = m_ld64(m, m_ldp32(m, 0x042d3b88u));
    uint32_t w8  = (uint32_t)m_ld8(m, o0 + 3u);
    uint32_t w9  = (uint32_t)m_ld16(m, o0);
    uint32_t w10 = w8 & 3u;
    uint32_t w1;
    if (w10 == 0u) {
        w1 = w9;
    } else if (w9 == 0x16a1u) {
        w1 = 0x16a1u;
    } else if (w10 == 3u) {
        w1 = 0x1225u;
    } else if (w10 == 2u) {
        w1 = 0x1180u;
    } else {
        uint64_t saved_lr = c->x[30];
        uint64_t saved_sp = c->sp;
        c->sp   = saved_sp - 0x20ull;
        c->x[0] = (uint64_t)((w8 >> 2) & 0xfu);
        t35_call(c, 0x01ab4420ull, 0x01f58d54ull);
        w1       = (uint32_t)c->x[0];
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
    }
    c->x[0] = x19;
    c->x[1] = (uint64_t)w1;
    t35_tailcall(c, 0x01a1e8c0ull);
}

// 31. 0x017e30f0 (105 insns): HumanModel getItemTypeTable (singleton)
ACNH_HOT void hle_game_017e30f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t ptr_slot = m_ldp32(m, 0x042e9260u);
    uint64_t tbl      = m_ld64(m, ptr_slot);
    if (__builtin_expect(tbl != 0ull, 1)) {
        c->x[0] = tbl;
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    t35_call(c, 0x0298b870ull, 0x017e3118ull);
    uint64_t x19 = c->x[0];
    t35_call(c, 0x029a25a0ull, 0x017e3120ull);

    if (m_ld64(m, ptr_slot) == 0ull) {
        uint32_t gva = m_ldp32(m, 0x042e9268u);
        if ((t35_ldarb(m, gva) & 1u) == 0u) {
            c->x[0] = (uint64_t)gva;
            t35_call(c, 0x0320e3e0ull, 0x017e3198ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t x20 = m_ld64(m, 0x042e9270u);
                uint32_t o20 = (uint32_t)x20;
                m_st64(m, o20,      m_ld64(m, 0x042d0670u) + 0x10ull);
                m_st64(m, o20 + 8u, x20 + 0x14ull);
                m_st32(m, o20 + 0x10u, 0x23fu);
                c->x[0] = x20;
                t35_call_hle(c, hle_game_02990780, 0x02990780ull, 0x017e31c8ull);

                uint64_t dst = m_ld64(m, o20 + 8u);
                m_st64(m, o20, m_ld64(m, 0x042e9280u) + 0x10ull);
                if (dst != 0x0399210bull) {
                    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
                    uint32_t len = t35_sead_strlen2(m, 0x0399210bu, nul);
                    int32_t  cap = (int32_t)m_ld32(m, o20 + 0x10u);
                    int32_t  n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                    if (n > 0) {
                        memcpy(m + (uint32_t)dst, m + 0x0399210bu, (size_t)n);
                    }
                    m_st8(m, (uint32_t)((int64_t)dst + (int64_t)n), nul);
                }
                m_st64(m, o20, m_ld64(m, 0x042e9288u) + 0x10ull);
                c->x[0] = m_ld64(m, 0x042e9268u);
                t35_call(c, 0x0320e3f0ull, 0x017e3288ull);
            }
        }

        uint64_t ss20 = m_ld64(m, 0x042e9270u);
        t35_call_ss_term(c, ss20, 0x017e3150ull);
        uint64_t s1  = m_ld64(m, (uint32_t)ss20 + 8u);
        uint64_t out = m_ld64(m, 0x042e9278u);
        c->x[0] = out;
        c->x[1] = s1;
        c->x[2] = 0x41ull;
        t35_call(c, 0x0298b970ull, 0x017e3168ull);
        m_st64(m, ptr_slot, out);
    }

    c->x[0] = x19;
    t35_call(c, 0x029a25c0ull, 0x017e3174ull);

    c->x[0]  = m_ld64(m, ptr_slot);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 32. 0x01a9f140 (67 insns): ItemParam::isEquipType8
ACNH_HOT void hle_game_01a9f140(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    uint64_t x19 = c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint64_t sp  = saved_sp - 0x30ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    if ((w1 & 1u) == 0u) {
        uint64_t p10 = m_ld64(m, (uint32_t)x19 + 0x10u);
        if (p10 != 0ull) {
            c->x[0] = p10;
            t35_call_hle(c, hle_game_02665ea0, 0x02665ea0ull, 0x01a9f164ull);
            uint32_t idx = (uint32_t)c->x[0];
            uint32_t g8  = m_ldp32(m, 0x042f0a60u);
            if (idx < m_ld32(m, g8)) {
                uint32_t arr = m_ldp32(m, g8 + 8u);
                if (m_ld16(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 1))) == 0x4eu) {
                    c->x[0]  = 0ull;
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
            }
        }
    }

    m_st16(m, sp32, 0u);
    c->x[0] = x19;
    c->x[1] = sp;
    t35_call(c, 0x01a9e440ull, 0x01a9f1b0ull);

    uint32_t res = 0u;
    for (uint32_t b = 1u; b < 0xdu; b++) {
        uint8_t byte = m_ld8(m, sp32 + (b >> 3));
        if ((byte & (1u << (b & 7u))) != 0u) {
            res = (b == 8u) ? 1u : 0u;
            break;
        }
    }
    c->x[0]  = (uint64_t)res;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 33. 0x01a9dba0 (80 insns): ItemParam::getBoolCol_42739ab0
ACNH_HOT void hle_game_01a9dba0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x60ull;

    t35_call(c, 0x01a9d360ull, 0x01a9dbc0ull);
    uint64_t x19 = c->x[0];
    if (x19 == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    uint32_t o19 = (uint32_t)x19;
    if (m_ld32(m, o19) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t flag_va  = m_ldp32(m, 0x042f0568u);
    uint32_t cache_va = m_ldp32(m, 0x042f0570u);

    for (;;) {
        int32_t off;
        if (m_ld8(m, flag_va) == 0u) {
            m_st8(m, flag_va, 1u);
            m_st64(m, cache_va,        0xffffffffffffffffull);
            m_st64(m, cache_va + 8u,   0xffffffffffffffffull);
            m_st64(m, cache_va + 0x10u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x18u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x20u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x28u, 0xffffffffffffffffull);
            off = -1;
        } else {
            off = (int32_t)m_ld32(m, cache_va + 0x20u);
        }

        if (off >= 0) {
            uint64_t addr = x19 + (uint64_t)(int64_t)off;
            c->x[0]  = (addr != 0ull && m_ld8(m, (uint32_t)addr) != 0u) ? 1ull : 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        if (off != -1) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }

        // Inline BCSV 0x02665e80 / 0x02665e60 / 0x02665e50
        uint32_t rel = m_ld32(m, o19);
        if (rel == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        uint32_t hdr = o19 - rel;
        if (hdr == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        uint32_t cols = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0xcu : 0x1cu);
        if (cols == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        uint32_t cnt = (uint32_t)m_ld16(m, hdr + 8u);
        m_st32(m, cache_va + 0x20u, 0xfffffffeu);
        if (cnt == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        int found = 0;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (m_ld32(m, cols + (i << 3)) == 0x42739ab0u) {
                uint32_t coff = m_ld32(m, cols + (i << 3) + 4u);
                if (coff == 0xffffffffu) coff = 0u;
                m_st32(m, cache_va + 0x20u, coff);
                found = 1;
                break;
            }
        }
        if (!found || m_ld32(m, o19) == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }
}

// Shared helper for 0x01a9e240 (bit 8), 0x01a9e2b0 (bit 9), 0x01a9e320 (bit 10)
static void t35_item_has_flag_bit(Cpu *c, uint32_t bit, uint64_t lr1, uint64_t lr2) {
    const uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t35_call(c, 0x01a9d360ull, lr1);
    if (c->x[0] == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    t35_call(c, 0x01ab92d0ull, lr2);
    if (c->x[0] == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    uint8_t b = m_ld8(m, (uint32_t)c->x[0] + (bit >> 3));
    c->x[0]  = ((b & (1u << (bit & 7u))) != 0u) ? 1ull : 0ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 34. 0x01a9e240 (28 insns): ItemParam::hasFlagBit8
ACNH_HOT void hle_game_01a9e240(Cpu *c) {
    t35_item_has_flag_bit(c, 8u, 0x01a9e250ull, 0x01a9e260ull);
}

// 35. 0x01a9e2b0 (28 insns): ItemParam::hasFlagBit9
ACNH_HOT void hle_game_01a9e2b0(Cpu *c) {
    t35_item_has_flag_bit(c, 9u, 0x01a9e2c0ull, 0x01a9e2d0ull);
}

// 36. 0x01a9e320 (28 insns): ItemParam::hasFlagBit10
ACNH_HOT void hle_game_01a9e320(Cpu *c) {
    t35_item_has_flag_bit(c, 10u, 0x01a9e330ull, 0x01a9e340ull);
}

// 37. 0x017599f0 (25 insns, pure leaf + vtable tailcall): ModelComp setBoneVis
ACNH_HOT void hle_game_017599f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t o0 = (uint32_t)c->x[0];
    uint64_t p0 = m_ld64(m, o0);
    if (p0 == 0ull) return;
    uint64_t p30 = m_ld64(m, o0 + 0x30u);
    if (p30 == 0ull) return;

    uint32_t cap = m_ld32(m, o0 + 0x28u);
    int32_t  w1  = (int32_t)c->x[1];
    uint32_t elem = (cap > (uint32_t)w1)
                        ? (uint32_t)((int64_t)p30 + ((int64_t)w1 << 2))
                        : (uint32_t)p30;
    uint32_t w9 = m_ld32(m, elem);
    if ((w9 & 0xffffu) == 0xffffu || (w9 >> 16) == 0xffffu) {
        return;
    }

    uint32_t arr38 = m_ldp32(m, (uint32_t)p0 + 0x38u);
    int64_t  idx0  = (int64_t)(int16_t)(w9 & 0xffffu);
    uint32_t uptr  = m_ldp32(m, (uint32_t)((int64_t)arr38 + (idx0 << 3)));
    uint64_t obj   = m_ld64(m, uptr);
    uint64_t vfn   = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x1c8u);

    c->x[0] = obj;
    c->x[1] = (uint64_t)(uint32_t)((int32_t)w9 >> 16);
    c->x[2] = c->x[2] & 1ull;
    t35_tailcall(c, vfn);
}

// ============================================================================
// BATCH 3: HumanBase / HumanModel P3 Bombs (23 PCs)
// ============================================================================

// Exact ARM64 fsqrt + NaN libm fallback helper (0-ULP bit-exact)
ACNH_ALWAYS_INLINE float t35_fsqrt_checked(Cpu *c, float x, uint64_t fallback_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(r != r, 0)) {
        v_setf32_zero_hi(c, 0, x);
        t35_call(c, 0x0320e570ull, fallback_lr);
        r = v_get_f32(c, 0);
    }
    return r;
}

// 38. 0x0101ce00 (7 insns, pure leaf): Vec3::setFromPtrs
ACNH_HOT void hle_game_0101ce00(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t d = (uint32_t)c->x[0];
    m_st32(m, d,      m_ld32(m, (uint32_t)c->x[1]));
    m_st32(m, d + 4u, m_ld32(m, (uint32_t)c->x[2]));
    m_st32(m, d + 8u, m_ld32(m, (uint32_t)c->x[3]));
}

// 39. 0x01044be0 (27 insns): ModelComp::updateWithTempFlags
ACNH_HOT void hle_game_01044be0(Cpu *c) {
    uint8_t *m     = c->mem;
    uint64_t x0    = c->x[0];
    uint32_t x0_32 = (uint32_t)x0;
    uint64_t p890  = m_ld64(m, x0_32 + 0x890u);
    uint64_t x19   = (p890 != 0ull) ? (p890 + 0xb8ull) : m_ld64(m, x0_32 + 0x8a0u);
    if (x19 == 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, x0_32) + 0x1b8u);
        t35_tailcall(c, vfn);
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint32_t x19_32   = (uint32_t)x19;
    m_st16(m, x19_32 + 0x179u, 0u);
    m_st8(m,  x19_32 + 0x17bu, 0u);

    uint64_t vfn = m_ld64(m, m_ldp32(m, x0_32) + 0x1b8u);
    t35_call(c, vfn, 0x01044c1cull);

    m_st16(m, x19_32 + 0x179u, 0x0101u);
    m_st8(m,  x19_32 + 0x17bu, 1u);
    c->x[30] = saved_lr;
}

// 40. 0x018051e0 (33 insns, pure leaf): Vec3 step-lerp helper
ACNH_HOT void hle_game_018051e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0_32   = (uint32_t)c->x[0];
    uint32_t x1_32   = (uint32_t)c->x[1];
    uint32_t x2_32   = (uint32_t)c->x[2];

    float x2_0 = m_ldf32(m, x2_32);
    float x2_1 = m_ldf32(m, x2_32 + 4u);
    float x2_2 = m_ldf32(m, x2_32 + 8u);

    if (m_ld8(m, x0_32 + 0x15u) != 0u) {
        uint32_t diff = m_ld32(m, x0_32 + 0x10u) - m_ld32(m, x0_32 + 8u);
        if (diff != 0u) {
            float x1_0 = m_ldf32(m, x1_32);
            float x1_1 = m_ldf32(m, x1_32 + 4u);
            float x1_2 = m_ldf32(m, x1_32 + 8u);
            float d0   = x2_0 - x1_0;
            float d1   = x2_1 - x1_1;
            float d2   = x2_2 - x1_2;
            if (d0 != 0.0f || d1 != 0.0f || d2 != 0.0f) {
                float inv = 1.0f / (float)diff;
                v_setf32_zero_hi(c, 0, x1_0 + inv * d0);
                v_setf32_zero_hi(c, 1, x1_1 + inv * d1);
                v_setf32_zero_hi(c, 2, x1_2 + inv * d2);
                return;
            }
        }
    }
    v_setf32_zero_hi(c, 0, x2_0);
    v_setf32_zero_hi(c, 1, x2_1);
    v_setf32_zero_hi(c, 2, x2_2);
}

// 41. 0x01aae7f0 (35 insns): ItemParam::isToolCategoryMask
ACNH_HOT void hle_game_01aae7f0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t p10      = m_ld64(m, (uint32_t)c->x[0] + 0x10u);
    uint64_t saved_lr = c->x[30];
    uint32_t w8;

    if (p10 == 0ull) {
        w8 = 0x71u;
    } else {
        c->x[0] = p10;
        t35_call_hle(c, hle_game_02665ea0, 0x02665ea0ull, 0x01aae808ull);
        uint32_t idx = (uint32_t)c->x[0];
        uint32_t tbl = m_ldp32(m, 0x042f0a60u);
        if (idx < m_ld32(m, tbl)) {
            uint32_t arr = m_ldp32(m, tbl + 8u);
            uint32_t v   = (uint32_t)m_ld16(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 1)));
            w8 = (v <= 0x77u) ? v : 0u;
        } else {
            w8 = 0u;
        }
    }

    uint32_t sh = w8 - 0x3bu;
    if (sh > 0x22u) {
        c->x[0] = 0ull;
    } else {
        c->x[0] = (0x0000000400000167ull >> sh) & 1ull;
    }
    c->x[30] = saved_lr;
}

// 42. 0x017d42a0 (84 insns): HumanModelComp::setScaleClamp
ACNH_HOT void hle_game_017d42a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    float    s8       = v_get_f32(c, 0);
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    m_st32(m, sp32 + 0x18u, 0x1du); // x29 - 8
    m_st32(m, sp32 + 0x1cu, 0u);    // x29 - 4

    c->x[0] = x19;
    c->x[1] = sp + 0x18ull;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t35_call_hle(c, hle_game_01047060, 0x01047060ull, 0x017d42d0ull);

    if (((uint32_t)c->x[0] & 1u) != 0u) {
        m_st32(m, x19_32 + 0xd3cu, 0x3a83126fu); // 0.001f
        uint64_t vfn = m_ld64(m, m_ldp32(m, x19_32) + 0x4b8u);
        c->x[0] = x19;
        v_set_u32_zero_hi(c, 0, m_ld32(m, x19_32 + 0xd30u));
        t35_call(c, vfn, 0x017d42f4ull);
        m_st32(m, x19_32 + 0xd1cu, m_ld32(m, x19_32 + 0xd1cu) | (1u << 4));
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    float s9 = u32_to_f32(0x3a83126fu); // 0.001f ([0x039d6404])
    m_stf32(m, x19_32 + 0xd3cu, t35_fmax_s(s8, s9));
    uint64_t vfn = m_ld64(m, m_ldp32(m, x19_32) + 0x4b8u);
    c->x[0] = x19;
    v_set_u32_zero_hi(c, 0, m_ld32(m, x19_32 + 0xd30u));
    t35_call(c, vfn, 0x017d436cull);

    uint32_t flags = m_ld32(m, x19_32 + 0xd1cu);
    if (s8 <= s9) {
        flags |= (1u << 4);
    } else {
        flags &= ~(1u << 4);
    }
    m_st32(m, x19_32 + 0xd1cu, flags);
    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 43. 0x017d7200 (73 insns): HumanModelComp::getAttachedBodyComp
ACNH_HOT void hle_game_017d7200(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x0_32    = (uint32_t)c->x[0];
    uint32_t w1       = (uint32_t)c->x[1];
    uint32_t w2       = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint32_t ptr_off = (w2 == 1u) ? 0xbb8u : ((w2 == 0u) ? 0xbb0u : 0xbc0u);
    uint64_t holder  = m_ld64(m, x0_32 + ptr_off);
    if (holder == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t h32    = (uint32_t)holder;
    uint32_t flip   = m_ld32(m, h32 + 0x10u) & 1u;
    uint32_t handle = m_ld32(m, h32 + (flip << 5) + 0x28u);
    if (handle == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t sp   = saved_sp - 0x40ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    m_st32(m, sp32 + 0x28u, w1);
    m_st32(m, sp32 + 0x2cu, w2);
    m_st32(m, sp32 + 0x18u, handle);

    c->x[0] = sp + 8ull;
    c->x[1] = sp + 0x18ull;
    c->x[2] = sp + 0x28ull;
    c->x[3] = 0ull;
    t35_call(c, 0x0103fb30ull, 0x017d726cull);

    uint64_t x19 = 0ull;
    uint64_t act = m_ld64(m, sp32 + 8u);
    if (act != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x11u) != 0u) {
        x19 = m_ld64(m, (uint32_t)act + 0x68u);
        t35_init_rtti_guard(c, 0x042d17c0u, 0x042d15e8u, 0x042d17c8u, 0x017d72f4ull, 0x017d731cull);
        if (x19 != 0ull) {
            uint64_t vfn10 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x10u);
            c->x[0] = x19;
            c->x[1] = m_ld64(m, 0x042d17c8u);
            t35_call(c, vfn10, 0x017d72b4ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                x19 = 0ull;
            }
        }
    }

    c->x[0] = sp + 8ull;
    t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x017d72d4ull);

    c->x[0]  = x19;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 44. 0x017c95d0 (119 insns): Camera::getYawAngle (indirect result in x8)
ACNH_HOT void hle_game_017c95d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x21      = c->x[0];
    uint32_t w20      = (uint32_t)c->x[1];
    uint64_t x19      = c->x[8];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = sp + 0x20ull;
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = x21;
    c->x[3] = 0ull;
    t35_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x017c9608ull);

    uint64_t cam_mgr = m_ld64(m, sp32 + 0x20u);
    if (cam_mgr != 0ull) {
        t35_init_rtti_guard(c, 0x042d1d70u, 0x042d1620u, 0x042d1d78u, 0x017c973cull, 0x017c976cull);
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)cam_mgr) + 0x20u);
        c->x[0] = cam_mgr;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t35_call(c, vfn20, 0x017c9634ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st8(m, sp32 + 0x2au, 0u);
        }
    }

    uint64_t obj1 = m_ld64(m, sp32 + 0x20u);
    if (obj1 == 0ull || m_ld8(m, sp32 + 0x28u) == 0u || m_ld8(m, sp32 + 0x2au) == 0u) {
        m_st32(m, (uint32_t)x19, m_ld32(m, m_ldp32(m, 0x042d1430u)));
        goto cleanup_outer;
    }

    c->x[0] = obj1;
    t35_call(c, 0x01133b10ull, 0x017c9658ull);
    m_st32(m, sp32 + 0x38u, (uint32_t)c->x[0]); // x29 - 0x18

    c->x[0] = sp + 0x10ull;
    c->x[1] = sp + 0x38ull;
    c->x[2] = x21;
    c->x[3] = 0ull;
    t35_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x017c9670ull);

    uint64_t cam_act = m_ld64(m, sp32 + 0x10u);
    if (cam_act != 0ull) {
        t35_init_rtti_guard(c, 0x042d1dd8u, 0x042d1620u, 0x042d1de0u, 0x017c9780ull, 0x017c97a8ull);
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)cam_act) + 0x20u);
        c->x[0] = cam_act;
        c->x[1] = m_ld64(m, 0x042d1de0u);
        t35_call(c, vfn20, 0x017c96a0ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st8(m, sp32 + 0x1au, 0u);
        }
    }

    uint64_t obj2 = m_ld64(m, sp32 + 0x10u);
    if (obj2 == 0ull || m_ld8(m, sp32 + 0x18u) == 0u || m_ld8(m, sp32 + 0x1au) == 0u) {
        m_st32(m, (uint32_t)x19, m_ld32(m, m_ldp32(m, 0x042d1430u)));
    } else {
        uint32_t voff = ((w20 & 1u) != 0u) ? 0x108u : 0x100u;
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)obj2) + voff);
        c->x[0] = obj2;
        c->x[8] = x19;
        t35_call(c, vfn, 0x017c9724ull);
    }

    c->x[0] = sp + 0x10ull;
    t35_call(c, 0x01040040ull, 0x017c9714ull);

cleanup_outer:
    c->x[0] = sp + 0x20ull;
    t35_call(c, 0x01040040ull, 0x017c96e8ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 45. 0x0101c780 (15 insns): Angle::fromXZDiff (indirect result in x8)
ACNH_HOT void hle_game_0101c780(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x0_32    = (uint32_t)c->x[0];
    uint32_t x1_32    = (uint32_t)c->x[1];
    uint32_t x19_32   = (uint32_t)c->x[8];
    uint64_t saved_lr = c->x[30];

    float dz = m_ldf32(m, x1_32 + 8u) - m_ldf32(m, x0_32 + 8u);
    float dx = m_ldf32(m, x1_32)      - m_ldf32(m, x0_32);
    v_setf32_zero_hi(c, 0, dx);
    v_setf32_zero_hi(c, 1, dz);
    t35_call_hle(c, hle_game_0101c520, 0x0101c520ull, 0x0101c7acull);

    m_st32(m, x19_32, (uint32_t)c->x[0]);
    c->x[30] = saved_lr;
}

// 46. 0x02f00280 (145 insns): Vec3::angleRadians (0-ULP bit-exact)
ACNH_HOT void hle_game_02f00280(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t x20_32   = (uint32_t)c->x[0];
    uint32_t x19_32   = (uint32_t)c->x[1];
    uint64_t saved_lr = c->x[30];

    float a0  = m_ldf32(m, x20_32);
    float a1  = m_ldf32(m, x20_32 + 4u);
    float a2  = m_ldf32(m, x20_32 + 8u);
    float al2 = (a0 * a0 + a1 * a1) + a2 * a2;
    float al  = t35_fsqrt_checked(c, al2, 0x02f00300ull);
    float s11 = 0.0f, s10 = 0.0f, s9 = 0.0f;
    if (al > 0.0f) {
        float inv = 1.0f / al;
        s11 = inv * m_ldf32(m, x20_32);
        s10 = inv * m_ldf32(m, x20_32 + 4u);
        s9  = inv * m_ldf32(m, x20_32 + 8u);
    }
    if (al == 0.0f) {
        v_set_u32_zero_hi(c, 0, 0u);
        c->x[30] = saved_lr;
        return;
    }

    float b0  = m_ldf32(m, x19_32);
    float b1  = m_ldf32(m, x19_32 + 4u);
    float b2  = m_ldf32(m, x19_32 + 8u);
    float bl2 = (b0 * b0 + b1 * b1) + b2 * b2;
    float bl  = t35_fsqrt_checked(c, bl2, 0x02f00374ull);
    float bs3 = 0.0f, bs2 = 0.0f, bs1 = 0.0f;
    if (bl > 0.0f) {
        float inv = 1.0f / bl;
        bs3 = inv * m_ldf32(m, x19_32);
        bs2 = inv * m_ldf32(m, x19_32 + 4u);
        bs1 = inv * m_ldf32(m, x19_32 + 8u);
    }
    if (bl == 0.0f) {
        v_set_u32_zero_hi(c, 0, 0u);
        c->x[30] = saved_lr;
        return;
    }

    float dot = (s9 * bs1) + ((s10 * bs2) + (s11 * bs3));
    if (dot >= 1.0f) {
        v_set_u32_zero_hi(c, 0, 0u);
        c->x[30] = saved_lr;
        return;
    }
    if (dot <= -1.0f) {
        v_set_u32_zero_hi(c, 0, m_ld32(m, 0x039d5b98u)); // pi (0x40490fdb)
        c->x[30] = saved_lr;
        return;
    }

    float s1_cl = t35_fmin_s(dot, 1.0f);
    float d     = (dot < -1.0f) ? -1.0f : s1_cl;
    uint32_t ang_u;

    if (d >= 0.0f) {
        float om = 1.0f - (d * d);
        float sq = t35_fsqrt_checked(c, om, 0x02f00428ull);
        float k_inv_sqrt2 = u32_to_f32(0x3f3504f3u);
        if (d > k_inv_sqrt2) {
            v_setf32_zero_hi(c, 0, sq / d);
            t35_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x02f00440ull);
            ang_u = (uint32_t)c->x[0];
        } else {
            v_setf32_zero_hi(c, 0, d / sq);
            t35_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x02f00480ull);
            ang_u = 0x40000000u - (uint32_t)c->x[0];
        }
    } else {
        float k_neg_inv_sqrt2 = u32_to_f32(0xbf3504f3u);
        if (d < k_neg_inv_sqrt2) {
            float om = 1.0f - (d * d);
            float sq = t35_fsqrt_checked(c, om, 0x02f003f0ull);
            v_setf32_zero_hi(c, 0, t35_fneg_s(sq) / d);
            t35_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x02f003fcull);
            ang_u = 0x80000000u - (uint32_t)c->x[0];
        } else {
            float om = 1.0f - (d * d);
            float sq = t35_fsqrt_checked(c, om, 0x02f00464ull);
            v_setf32_zero_hi(c, 0, t35_fneg_s(d) / sq);
            t35_call_hle(c, hle_game_0298b400, 0x0298b400ull, 0x02f0046cull);
            ang_u = (uint32_t)c->x[0] + 0x40000000u;
        }
    }

    float f0  = (float)(ang_u + 0x7fffffffu) * u32_to_f32(0x30000000u);
    float pi  = m_ldf32(m, 0x039d5b98u);
    float res = (f0 + (-1.0f)) * pi;
    v_setf32_zero_hi(c, 0, res);
    c->x[30] = saved_lr;
}

// 47. 0x017cf3f0 (295 insns): HumanModelComp::calcBodyPitchDeg
ACNH_HOT void hle_game_017cf3f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x130ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    uint32_t bone_id = m_ld32(m, x19_32 + 0xbe0u);
    if ((bone_id > 0xfffeffffu) || ((bone_id & 0xffffu) == 0xffffu)) {
        uint64_t mdl = m_ld64(m, x19_32 + 0x8a8u);
        if (mdl != 0ull) {
            t35_call_hle(c, hle_game_017cc070, 0x017cc070ull, 0x017cf438ull);
            uint64_t bname = m_ld64(m, (uint32_t)c->x[0] + 0x20u);
            m_st64(m, sp32 + 0xb0u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 0xb8u, bname);
            c->x[0] = mdl;
            c->x[1] = sp + 0xb0ull;
            t35_call_hle(c, hle_game_02ab6ad0, 0x02ab6ad0ull, 0x017cf458ull);
            bone_id = (uint32_t)c->x[0];
        } else {
            bone_id = 0xffffffffu;
        }
    }

    memcpy(m + sp32 + 0xb0u, m + 0x039d5680u, 16u);
    memcpy(m + sp32 + 0xc0u, m + 0x039d59a0u, 16u);
    memcpy(m + sp32 + 0xd0u, m + 0x039d50f0u, 16u);

    float s0 = 1.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    float s4 = 0.0f, s5 = 0.0f, s6 = 0.0f, s7 = 0.0f, s16 = 0.0f;

    if (((bone_id & 0xffffu) != 0xffffu) && ((bone_id & 0xffff0000u) != 0xffff0000u)) {
        uint32_t mdl  = m_ldp32(m, x19_32 + 0x8a8u);
        uint32_t arr  = m_ldp32(m, mdl + 0x38u);
        int64_t  u_i  = (int64_t)(int16_t)(bone_id & 0xffffu);
        uint32_t slot = m_ldp32(m, (uint32_t)((int64_t)arr + (u_i << 3)));
        uint64_t unit = m_ld64(m, slot);
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)unit) + 0x70u);

        c->x[0] = unit;
        c->x[1] = sp + 0xb0ull;
        c->x[2] = (uint64_t)(uint32_t)((int32_t)bone_id >> 16);
        t35_call(c, vfn, 0x017cf514ull);

        float m00 = m_ldf32(m, sp32 + 0xb0u);
        float m01 = m_ldf32(m, sp32 + 0xb4u);
        float m02 = m_ldf32(m, sp32 + 0xb8u);
        float m10 = m_ldf32(m, sp32 + 0xc0u);
        float m11 = m_ldf32(m, sp32 + 0xc4u);
        float m12 = m_ldf32(m, sp32 + 0xc8u);
        float m20 = m_ldf32(m, sp32 + 0xd0u);
        float m21 = m_ldf32(m, sp32 + 0xd4u);
        float m22 = m_ldf32(m, sp32 + 0xd8u);
        s16 = m00 * 0.0f;
        s7  = m01 * 0.0f;
        s6  = m10 * 0.0f;
        s5  = m11 * 0.0f;
        s4  = m20 * 0.0f;
        s3  = m21 * 0.0f;
        s1  = m02;
        s2  = m12;
        s0  = m22;
    }

    uint64_t zero_vec_va = m_ld64(m, 0x042d06b0u);
    uint32_t zv32 = (uint32_t)zero_vec_va;
    float zv0 = m_ldf32(m, zv32);
    float zv1 = m_ldf32(m, zv32 + 4u);
    float zv2 = m_ldf32(m, zv32 + 8u);

    float fx = (s1 + (s16 + s7)) + zv0;
    float fy = (s2 + (s6  + s5)) + zv1;
    float fz = (s0 + (s4  + s3)) + zv2;
    m_stf32(m, sp32 + 0xbcu, fx);
    m_stf32(m, sp32 + 0xccu, fy);
    m_stf32(m, sp32 + 0xdcu, fz);
    m_stf32(m, sp32 + 0xa0u, fx);
    m_stf32(m, sp32 + 0xa4u, fy);
    m_stf32(m, sp32 + 0xa8u, fz);

    c->x[0] = m_ld64(m, 0x042d7368u);
    c->x[1] = sp + 0xa0ull;
    t35_call_hle(c, hle_game_0101cbd0, 0x0101cbd0ull, 0x017cf5a0ull);

    c->x[0] = zero_vec_va;
    c->x[1] = sp + 0xa0ull;
    c->x[8] = sp + 0x40ull;
    t35_call_hle(c, hle_game_0101c780, 0x0101c780ull, 0x017cf5b0ull);

    uint32_t ang  = m_ld32(m, sp32 + 0x40u);
    uint32_t tbl  = m_ldp32(m, 0x042d1428u);
    float    frac = (float)(ang & 0xffffffu) * u32_to_f32(0x33800000u);
    uint32_t ent  = tbl + ((ang >> 20) & 0xff0u);
    float    sc_s1 = m_ldf32(m, tbl)      + m_ldf32(m, tbl + 4u)  * 0.0f;
    float    sc_s2 = m_ldf32(m, tbl + 8u) + m_ldf32(m, tbl + 12u) * 0.0f;
    float    sin_y = m_ldf32(m, ent)      + frac * m_ldf32(m, ent + 4u);
    float    cos_y = m_ldf32(m, ent + 8u) + frac * m_ldf32(m, ent + 12u);

    float r_s16 = sc_s1 * sc_s1;
    float r_s5  = sc_s2 * sc_s2;
    float r_s7  = sc_s1 * sc_s2;
    float r_s6  = sc_s1 * sin_y;
    float r_s4  = sc_s2 * cos_y;
    float r_s0  = sc_s1 * cos_y;
    float r_s17 = t35_fneg_s(sin_y);
    float r_s1  = r_s16 + (r_s5 * sin_y);
    float r_s3  = (r_s7 * sin_y) - r_s7;
    float r_s2  = (sc_s2 * r_s6) - r_s7;
    float r_s0b = r_s5 + (sc_s1 * r_s6);

    m_stf32(m, sp32 + 0x70u, r_s4);
    m_stf32(m, sp32 + 0x74u, r_s2);
    m_stf32(m, sp32 + 0x78u, r_s1);
    m_st32(m,  sp32 + 0x7cu, 0u);
    m_stf32(m, sp32 + 0x80u, r_s0);
    m_stf32(m, sp32 + 0x84u, r_s0b);
    m_stf32(m, sp32 + 0x88u, r_s3);
    m_st32(m,  sp32 + 0x8cu, 0u);
    m_stf32(m, sp32 + 0x90u, r_s17);
    m_stf32(m, sp32 + 0x94u, r_s0);
    m_stf32(m, sp32 + 0x98u, r_s4);
    m_st32(m,  sp32 + 0x9cu, 0u);

    c->x[0] = sp + 0x40ull;
    c->x[1] = sp + 0x70ull;
    t35_call_hle(c, hle_game_01058f00, 0x01058f00ull, 0x017cf678ull);

    c->x[0] = x19;
    c->x[1] = 1ull;
    c->x[2] = sp + 0x30ull;
    t35_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017cf688ull);

    c->x[0] = x19;
    c->x[1] = 0xaull;
    c->x[2] = sp + 0x20ull;
    t35_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x017cf698ull);

    float p30_0 = m_ldf32(m, sp32 + 0x30u);
    float p30_1 = m_ldf32(m, sp32 + 0x34u);
    float p30_2 = m_ldf32(m, sp32 + 0x38u);
    float u_x   = p30_0 - p30_0;
    float u_y   = (p30_1 + 1.0f) - p30_1;
    float u_z   = p30_2 - p30_2;
    m_stf32(m, sp32 + 0x10u, u_x);
    m_stf32(m, sp32 + 0x14u, u_y);
    m_stf32(m, sp32 + 0x18u, u_z);
    float u_l2 = (u_z * u_z) + ((u_x * u_x) + (u_y * u_y));
    float u_l  = t35_fsqrt_checked(c, u_l2, 0x017cf86cull);
    if (u_l > 0.0f) {
        float inv = 1.0f / u_l;
        u_x = inv * u_x;
        u_y = inv * u_y;
        u_z = inv * u_z;
        m_stf32(m, sp32 + 0x10u, u_x);
        m_stf32(m, sp32 + 0x14u, u_y);
        m_stf32(m, sp32 + 0x18u, u_z);
    }

    {
        float sx  = u_x * 30.0f;
        float sy  = u_y * 30.0f;
        float sz  = u_z * 30.0f;
        float m10 = m_ldf32(m, sp32 + 0x50u);
        float m11 = m_ldf32(m, sp32 + 0x54u);
        float m12 = m_ldf32(m, sp32 + 0x58u);
        float m13 = m_ldf32(m, sp32 + 0x5cu);
        float m20 = m_ldf32(m, sp32 + 0x60u);
        float m21 = m_ldf32(m, sp32 + 0x64u);
        float m22 = m_ldf32(m, sp32 + 0x68u);
        float m23 = m_ldf32(m, sp32 + 0x6cu);
        float ty  = m13 + (((sx * m10) + (sy * m11)) + (sz * m12));
        float tz  = m23 + (((sx * m20) + (sy * m21)) + (sz * m22));
        m_st32(m,  sp32 + 0x10u, 0u);
        m_stf32(m, sp32 + 0x14u, ty);
        m_stf32(m, sp32 + 0x18u, tz);
    }

    float v_x = m_ldf32(m, sp32 + 0x20u) - m_ldf32(m, sp32 + 0x30u);
    float v_y = m_ldf32(m, sp32 + 0x24u) - m_ldf32(m, sp32 + 0x34u);
    float v_z = m_ldf32(m, sp32 + 0x28u) - m_ldf32(m, sp32 + 0x38u);
    m_stf32(m, sp32,      v_x);
    m_stf32(m, sp32 + 4u, v_y);
    m_stf32(m, sp32 + 8u, v_z);
    float v_l2 = ((v_x * v_x) + (v_y * v_y)) + (v_z * v_z);
    float v_l  = t35_fsqrt_checked(c, v_l2, 0x017cf880ull);
    if (v_l > 0.0f) {
        float inv = 1.0f / v_l;
        v_x = inv * v_x;
        v_y = inv * v_y;
        v_z = inv * v_z;
        m_stf32(m, sp32,      v_x);
        m_stf32(m, sp32 + 4u, v_y);
        m_stf32(m, sp32 + 8u, v_z);
    }

    {
        float sx  = v_x * 30.0f;
        float sy  = v_y * 30.0f;
        float sz  = v_z * 30.0f;
        float m10 = m_ldf32(m, sp32 + 0x50u);
        float m11 = m_ldf32(m, sp32 + 0x54u);
        float m12 = m_ldf32(m, sp32 + 0x58u);
        float m13 = m_ldf32(m, sp32 + 0x5cu);
        float m20 = m_ldf32(m, sp32 + 0x60u);
        float m21 = m_ldf32(m, sp32 + 0x64u);
        float m22 = m_ldf32(m, sp32 + 0x68u);
        float m23 = m_ldf32(m, sp32 + 0x6cu);
        float ty  = m13 + (((sx * m10) + (sy * m11)) + (sz * m12));
        float tz  = m23 + (((sx * m20) + (sy * m21)) + (sz * m22));
        m_st32(m,  sp32,      0u);
        m_stf32(m, sp32 + 4u, ty);
        m_stf32(m, sp32 + 8u, tz);
    }

    c->x[0] = sp + 0x10ull;
    c->x[1] = sp;
    t35_call_hle(c, hle_game_02f00280, 0x02f00280ull, 0x017cf81cull);

    float rad     = v_get_f32(c, 0);
    float rad2deg = u32_to_f32(0x42652ee0u); // 57.295776f
    float deg_pos = rad * rad2deg;
    float deg_neg = t35_fneg_s(deg_pos);
    float deg_abs = (deg_pos < 0.0f || deg_pos != deg_pos) ? deg_neg : deg_pos;
    float z_cur   = m_ldf32(m, sp32 + 8u);
    float z_ref   = m_ldf32(m, sp32 + 0x18u);
    float res     = (z_cur < z_ref) ? t35_fneg_s(deg_abs) : deg_abs;

    v_setf32_zero_hi(c, 0, res);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 48. 0x0101ae40 (29 insns): GroundInfo::copyAssign (inlines 9i leaf 0x0101a440)
ACNH_HOT void hle_game_0101ae40(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint32_t d  = (uint32_t)x0;
    uint32_t s  = (uint32_t)c->x[1];
    memcpy(m + d + 8u,    m + s + 8u,    0x24u);
    memcpy(m + d + 0x38u, m + s + 0x38u, 0x10u);
    c->x[0] = x0;
}

// 49. 0x0101aec0 (6 insns): GroundInfo::clear (inlines 2i leaf 0x0101a470)
ACNH_HOT void hle_game_0101aec0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t d = (uint32_t)c->x[0];
    m_st64(m, d + 8u,    0ull);
    m_st64(m, d + 0x10u, 0ull);
    m_st64(m, d + 0x18u, 0ull);
    m_st64(m, d + 0x20u, 0ull);
    m_st32(m, d + 0x28u, 0u);
    m_st64(m, d + 0x38u, 0ull);
    m_st64(m, d + 0x40u, 0ull);
}

// 50. 0x0101ace0 (27 insns): GroundInfo::ctor (inlines 0x0101aaf0 & 0x0101a350)
ACNH_HOT void hle_game_0101ace0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t zv  = m_ldp32(m, 0x042d06b0u);
    uint64_t z01 = m_ld64(m, zv);
    uint32_t z2  = m_ld32(m, zv + 8u);

    m_st64(m, x19,        m_ld64(m, 0x042d1408u) + 0x10ull);
    m_st64(m, x19 + 8u,   z01);
    m_st32(m, x19 + 0x10u, z2);
    m_st64(m, x19 + 0x14u, z01);
    m_st32(m, x19 + 0x1cu, z2);
    m_st64(m, x19 + 0x20u, z01);
    m_st32(m, x19 + 0x28u, z2);

    m_st64(m, x19 + 0x30u, m_ld64(m, 0x042d13d0u) + 0x10ull);
    m_st64(m, x19 + 0x38u, z01);
    m_st32(m, x19 + 0x40u, z2);
    m_st32(m, x19 + 0x44u, 0u);
}

// 51. 0x011573e0 (151 insns): FieldGroundMgr::queryHeightAndNormal
ACNH_HOT void hle_game_011573e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x21_mgr  = c->x[0];
    uint64_t x19      = c->x[1];
    uint64_t x23      = c->x[2];
    uint32_t mgr32    = (uint32_t)x21_mgr;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x100ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    if (x23 != 0ull) {
        uint32_t x23_32 = (uint32_t)x23;
        c->x[0] = x23;
        t35_call_hle(c, hle_game_0101aec0, 0x0101aec0ull, 0x0115741cull);
        t35_call_hle(c, hle_game_0118ba40, 0x0118ba40ull, 0x01157420ull);
        uint32_t w8 = (((uint32_t)c->x[0] & 1u) != 0u) ? 0u : 7u;
        m_st32(m, x23_32 + 0x78u, 0u);
        m_st64(m, x23_32 + 0x70u, 0ull);
        m_st32(m, x23_32 + 0x5cu, 0u);
        m_st32(m, x23_32 + 0x48u, w8);
        m_st64(m, x23_32 + 0x54u, 0ull);
        m_st64(m, x23_32 + 0x4cu, 0ull);
    }

    uint64_t lock_va = x21_mgr + 8ull;
    c->x[0] = lock_va;
    t35_call_hle(c, hle_game_029a2a80, 0x029a2a80ull, 0x01157450ull);

    float    s8   = u32_to_f32(0xc3fa0000u); // -500.0f
    uint64_t head = m_ld64(m, mgr32 + 0x50u);
    uint64_t sent = x21_mgr + 0x48ull;
    if (head != sent) {
        int64_t  off25 = (int64_t)(int32_t)m_ld32(m, mgr32 + 0x5cu);
        uint64_t end27 = (uint64_t)((int64_t)sent - off25);
        uint64_t cur22 = (uint64_t)((int64_t)head - off25);
        uint32_t zv32  = m_ldp32(m, 0x042d06b0u);
        uint64_t x21_a = sp + 0x78ull;

        while (cur22 != end27) {
            c->x[0] = sp + 0x10ull;
            t35_call_hle(c, hle_game_0101ace0, 0x0101ace0ull,
                         (x23 != 0ull) ? 0x011574a8ull : 0x0115759cull);

            uint64_t z01 = m_ld64(m, zv32);
            uint32_t z2  = m_ld32(m, zv32 + 8u);
            m_st64(m, sp32 + 0x58u, 7ull);
            m_st32(m, sp32 + 0x60u, 0u);
            m_st64(m, sp32 + 0x64u, z01);
            m_st32(m, sp32 + 0x6cu, z2);
            m_st8(m,  sp32 + 0x70u, 0u);

            c->x[0] = x21_a;
            t35_call_hle(c, hle_game_0152b260, 0x0152b260ull,
                         (x23 != 0ull) ? 0x011574ccull : 0x011575c0ull);
            m_st32(m, sp32 + 0x88u, 0u);

            uint64_t vfn38 = m_ld64(m, m_ldp32(m, (uint32_t)cur22) + 0x38u);
            c->x[0] = cur22;
            c->x[1] = x19;
            c->x[2] = sp + 0x10ull;
            c->x[3] = 0ull;
            t35_call(c, vfn38, (x23 != 0ull) ? 0x011574ecull : 0x011575e0ull);
            float h = v_get_f32(c, 0);

            if (x23 != 0ull) {
                if (s8 < h) {
                    uint32_t x23_32 = (uint32_t)x23;
                    c->x[0] = x23;
                    c->x[1] = sp + 0x10ull;
                    t35_call_hle(c, hle_game_0101ae40, 0x0101ae40ull, 0x01157504ull);
                    memcpy(m + x23_32 + 0x48u, m + sp32 + 0x58u, 0x19u);
                    c->x[0] = x23 + 0x68ull;
                    c->x[1] = x21_a;
                    t35_call(c, 0x0152b400ull, 0x01157548ull);
                    m_st32(m, x23_32 + 0x78u, m_ld32(m, sp32 + 0x88u));
                    s8 = h;
                }
            } else {
                if (s8 < h) s8 = h;
            }

            c->x[0] = x21_a;
            t35_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull,
                         (x23 != 0ull) ? 0x0115755cull : 0x011575f0ull);

            c->x[0] = sp + 0x10ull;
            t35_call_hle(c, hle_game_0101adc0, 0x0101adc0ull,
                         (x23 != 0ull) ? 0x01157564ull : 0x011575f8ull);

            uint64_t nxt_node = m_ld64(m, (uint32_t)((int64_t)cur22 + off25) + 8u);
            cur22 = (uint64_t)((int64_t)nxt_node - off25);
        }
    }

    c->x[0] = lock_va;
    t35_call_hle(c, hle_game_029a2a90, 0x029a2a90ull, 0x01157614ull);

    v_setf32_zero_hi(c, 0, s8);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 52. 0x01da4210 (8 insns, pure leaf): Player::getPlayerIdxRef
ACNH_HOT void hle_game_01da4210(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w0      = (uint32_t)c->x[0];
    uint64_t arr     = m_ld64(m, 0x042e4e28u);
    uint64_t invalid = m_ld64(m, 0x042d1d60u);
    c->x[0] = (w0 < 8u) ? (uint64_t)((int64_t)arr + (int64_t)(int32_t)w0) : invalid;
}

// 53. 0x01dacd40 (47 insns): Player::getEffectivePos (returns s0, s1, s2)
ACNH_HOT void hle_game_01dacd40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = x19;
    t35_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dacd60ull);
    uint32_t act = (uint32_t)c->x[0];
    int use_swim = (act == 0x36u);
    if (!use_swim) {
        c->x[0] = x19;
        t35_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dacd84ull);
        use_swim = ((uint32_t)c->x[0] == 0x37u);
    }

    if (use_swim) {
        c->x[0] = x19 + 0x1019ull;
        t35_call(c, 0x01e99510ull, 0x01dacda4ull);
        m_st32(m, sp32,      v_get_u32(c, 0));
        m_st32(m, sp32 + 4u, v_get_u32(c, 1));
        m_st32(m, sp32 + 8u, v_get_u32(c, 2));

        v_set_u32_zero_hi(c, 0, 0u);
        c->x[0] = sp;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01dacdc0ull);
        c->v[1] = c->v[0];
        m_st32(m, sp32 + 4u, v_get_u32(c, 0));
    } else {
        uint32_t body = m_ldp32(m, x19_32 + 0x68u);
        uint64_t p01  = m_ld64(m, body + 0x278u);
        uint32_t p2   = m_ld32(m, body + 0x280u);
        m_st64(m, sp32,      p01);
        m_st32(m, sp32 + 8u, p2);
        v_set_u32_zero_hi(c, 1, m_ld32(m, sp32 + 4u));
    }

    v_set_u32_zero_hi(c, 0, m_ld32(m, sp32));
    v_set_u32_zero_hi(c, 2, m_ld32(m, sp32 + 8u));
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 54. 0x01e8b600 (57 insns): PlayerSnapshot::mapStateEnum
ACNH_HOT void hle_game_01e8b600(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t w0       = (uint32_t)c->x[0];
    uint64_t saved_lr = c->x[30];

    if (__builtin_expect((t35_ldarb(m, 0x045cca78u) & 1u) == 0u, 0)) {
        c->x[0] = 0x045cca78ull;
        t35_call(c, 0x0320e3e0ull, 0x01e8b66cull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, 0x045cced8u, 0x0000000000000004ull);
            m_st64(m, 0x045ccee0u, 0x0000003600000037ull);
            m_st64(m, 0x045ccee8u, 0x000000390000003bull);
            m_st64(m, 0x045ccef0u, 0x0000003a0000003cull);
            m_st64(m, 0x045ccef8u, 0x0000000200000078ull);
            m_st64(m, 0x045ccf00u, 0x000000080000003full);
            m_st64(m, 0x045ccf08u, 0x0000006200000009ull);
            m_st64(m, 0x045ccf10u, 0x0000006b000000c5ull);
            m_st64(m, 0x045ccf18u, 0x000000e6000000bdull);
            c->x[0] = 0x045cca78ull;
            t35_call(c, 0x0320e3f0ull, 0x01e8b6e0ull);
        }
    }

    if (w0 > 0x11u) {
        c->x[0] = 4ull;
    } else {
        c->x[0] = (uint64_t)m_ld32(m, 0x045cced8u + (w0 << 2));
    }
    c->x[30] = saved_lr;
}

// 55. 0x01e8bcb0 (99 insns): PlayerSnapshotMgr::commitSnapshot
ACNH_HOT void hle_game_01e8bcb0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19_32   = (uint32_t)c->x[0];
    uint64_t x20      = c->x[1];
    uint32_t x20_32   = (uint32_t)x20;
    uint32_t x21_32   = (uint32_t)c->x[2];
    uint64_t saved_lr = c->x[30];

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e8bcd8ull);
    if (((uint32_t)c->x[0] & 1u) == 0u || m_ld8(m, x20_32) > 7u) {
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e8bcf4ull);
    uint32_t idx_va = x19_32 + 0xbe4u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        int8_t sb = (int8_t)m_ld8(m, x20_32);
        if ((uint8_t)sb < 8u) idx_va = (uint32_t)((int64_t)x19_32 + ((int64_t)sb << 2) + 0xbe4ll);
    }
    uint32_t next_buf = (~m_ld32(m, idx_va)) & 1u;

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e8bd30ull);
    uint32_t slot_va = x19_32 + 0x664u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        int8_t sb = (int8_t)m_ld8(m, x20_32);
        if ((uint8_t)sb < 8u) slot_va = (uint32_t)((int64_t)x19_32 + (int64_t)sb * 0xb0ll + 0x664ll);
    }
    uint32_t dst_va = slot_va + next_buf * 0x58u;
    memcpy(m + dst_va, m + x21_32, 0x54u);

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e8bdf8ull);
    uint32_t idx_va2 = x19_32 + 0xbe4u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        int8_t sb = (int8_t)m_ld8(m, x20_32);
        if ((uint8_t)sb < 8u) idx_va2 = (uint32_t)((int64_t)x19_32 + ((int64_t)sb << 2) + 0xbe4ll);
    }
    m_st32(m, idx_va2, next_buf);
    m_st8(m, dst_va + 0x54u, 1u);
    c->x[30] = saved_lr;
}

// 56. 0x01da7b20 (243 insns): Player::calcP3_publishSnapshot
ACNH_HOT void hle_game_01da7b20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xe0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    uint32_t zv32 = m_ldp32(m, 0x042d06b0u);
    uint64_t z01  = m_ld64(m, zv32);
    uint32_t z2   = m_ld32(m, zv32 + 8u);

    m_st16(m, sp32 + 0x18u, 0u);
    m_st32(m, sp32 + 0x1cu, 0u);
    m_st64(m, sp32 + 0x20u, z01);
    m_st32(m, sp32 + 0x28u, z2);
    m_st64(m, sp32 + 0x2cu, z01);
    m_st32(m, sp32 + 0x34u, z2);
    m_st64(m, sp32 + 0x38u, z01);
    m_st32(m, sp32 + 0x40u, z2);
    m_st32(m, sp32 + 0x44u, 0u);
    m_st32(m, sp32 + 0x48u, 0u);
    m_st32(m, sp32 + 0x4cu, 0u);
    m_st32(m, sp32 + 0x50u, 0u);
    m_st64(m, sp32 + 0x54u, 0ull);
    m_st64(m, sp32 + 0x5cu, z01);
    m_st32(m, sp32 + 0x64u, z2);

    m_st16(m, sp32 + 0x18u, m_ld16(m, m_ldp32(m, 0x042d7b20u)));
    uint32_t w8_f40 = m_ld32(m, x19_32 + 0xf40u);
    m_st32(m, sp32 + 0x68u, w8_f40);

    float s0_f = m_ldf32(m, m_ldp32(m, 0x042fbb50u)) * u32_to_f32(0xbea66666u);
    m_stf32(m, sp32 + 0x44u, ((w8_f40 | 1u) == 3u) ? s0_f : 0.0f);

    if (x20 != 0ull) {
        uint32_t x20_32 = (uint32_t)x20;
        c->x[0] = (uint64_t)m_ld32(m, x20_32 + 0x1cu);
        t35_call_hle(c, hle_game_01da4210, 0x01da4210ull, 0x01da7bf8ull);
        uint64_t idx_ref = c->x[0];

        c->x[0] = sp + 0x78ull;
        c->x[1] = idx_ref;
        t35_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01da7c04ull);

        c->x[0] = (uint64_t)m_ld32(m, x19_32 + 0x180u);
        t35_call_hle(c, hle_game_01e8b600, 0x01e8b600ull, 0x01da7c0cull);
        m_st32(m, sp32 + 0x1cu, (uint32_t)c->x[0]);

        uint32_t x20p = x20_32 + 8u;
        uint32_t v0   = m_ld32(m, x20p);
        uint32_t v1   = m_ld32(m, x20p + 4u);
        uint32_t v2   = m_ld32(m, x20p + 8u);
        m_st32(m, sp32 + 0x20u, v0);
        m_st32(m, sp32 + 0x24u, v1);
        m_st32(m, sp32 + 0x28u, v2);
        m_st32(m, sp32 + 0x2cu, v0);
        m_st32(m, sp32 + 0x30u, v1);
        m_st32(m, sp32 + 0x34u, v2);
        m_st32(m, sp32 + 0x38u, v0);
        m_st32(m, sp32 + 0x3cu, v1);
        m_st32(m, sp32 + 0x40u, v2);

        uint32_t rot_y = m_ld32(m, x20p + 0x10u);
        m_st32(m, sp32 + 0x48u, 0u);
        m_st32(m, sp32 + 0x4cu, rot_y);
        m_st32(m, sp32 + 0x50u, 0u);
        m_st64(m, sp32 + 0x54u, 0ull);
        m_st64(m, sp32 + 0x5cu, m_ld64(m, zv32));
        m_st32(m, sp32 + 0x64u, m_ld32(m, zv32 + 8u));

        uint32_t mgr_slot = m_ldp32(m, 0x042d3e00u);
        c->x[0] = m_ld64(m, mgr_slot);
        c->x[1] = sp + 0x78ull;
        c->x[2] = sp + 0x18ull;
        t35_call_hle(c, hle_game_01e8bcb0, 0x01e8bcb0ull, 0x01da7c88ull);

        c->x[0] = m_ld64(m, mgr_slot);
        c->x[1] = sp + 0x78ull;
        c->x[2] = x20 + 8ull;
        t35_call_hle(c, hle_game_01e8be40, 0x01e8be40ull, 0x01da7c98ull);
        goto done;
    }

    uint64_t body68 = m_ld64(m, x19_32 + 0x68u);
    if (body68 == 0ull) goto done;

    float s8_gnd = 0.0f;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave Q17: On strictly flat land (p3_flat_streak >= 2, identical flat-ground normal/dy/state
    // invariants as t12_sys.c s_player_walk_flat), skip redundant odd-frame 0x017bccf0 ground probe
    // while preserving 100% exact BCSV clamp_gnd lookup & 30 Hz Player height on slopes/stairs/bridges!
    {
        bool skipped_probe = false;
        T35PlayerWalkFlat *pw = &s_player_walk_flat[t35_core_idx()];
        bool can_track = false;
        uint32_t xf32 = (uint32_t)body68;
        uint32_t fid = acnh_perf_get_frame_count32();
        uint32_t cur_heap_ep = t35_heap_epoch();
        uint32_t act_st = 0u;
        uint32_t cur_py_u = 0u;
        float    cur_py = 0.0f;
        bool     dy_ok = false;

        if (t35_va_ok(x19, 0x12f8ull) &&
            m_ldp32(m, x19_32) == 0x040e3578u &&
            m_ld32(m, x19_32 + 0xf40u) == 1u &&
            m_ld32(m, x19_32 + 0x12ecu) == 2u &&
            m_ld32(m, x19_32 + 0x178u) == 0u &&
            t35_va_ok(body68, 0x2ccull) &&
            acnh_perf_dense_island_active() &&
            acnh_perf_cpu_gov_level() >= 3u &&
            !acnh_perf_is_cam_cut_cooldown() &&
            !t35_ev_active(m)) {
            uint64_t p70 = m_ld64(m, x19_32 + 0x70u);
            uint64_t pa0 = m_ld64(m, x19_32 + 0xa0u);
            bool pa0_ok = true;
            if (pa0 != 0ull && t35_va_ok(pa0, 0x4fecull) &&
                (m_ld8(m, (uint32_t)pa0 + 0x178u) & 1u) != 0u) {
                float pnx = m_ldf32(m, (uint32_t)pa0 + 0x4fe0u);
                float pny = m_ldf32(m, (uint32_t)pa0 + 0x4fe4u);
                float pnz = m_ldf32(m, (uint32_t)pa0 + 0x4fe8u);
                if (!isfinite(pnx) || !isfinite(pny) || !isfinite(pnz) ||
                    fabsf(pnx) >= 0.005f || fabsf(pny - 1.0f) >= 0.005f || fabsf(pnz) >= 0.005f) {
                    pa0_ok = false;
                }
            }
            if (pa0_ok && t35_va_ok(p70, 0x284ull)) {
                can_track = true;
                act_st    = m_ld32(m, (uint32_t)p70 + 0x280u);
                cur_py_u  = m_ld32(m, xf32 + 0x27cu);
                cur_py    = u32_to_f32(cur_py_u);
                float prev_py = u32_to_f32(pw->p3_last_py_bits);
                dy_ok = (pw->mem == m && pw->heap_epoch == cur_heap_ep &&
                         pw->p3_owner_va == x19_32 &&
                         pw->p3_xf_va == xf32 && pw->p3_act_st == act_st &&
                         isfinite(cur_py) && isfinite(prev_py) && isfinite(pw->p3_last_gnd_y) &&
                         fabsf(cur_py - prev_py) < 0.005f &&
                         fabsf(cur_py - pw->p3_last_gnd_y) < 0.005f);
                if (dy_ok && pw->p3_flat_streak >= 2u &&
                    (fid & 1u) != 0u && (fid - pw->p3_last_frame) == 1u) {
                    s8_gnd              = pw->p3_last_gnd_y;
                    pw->p3_last_py_bits = cur_py_u;
                    pw->p3_last_frame   = fid;
                    skipped_probe       = true;
                }
            }
        }
        if (!skipped_probe) {
            v_set_u32_zero_hi(c, 0, 0u);
            c->x[0] = body68 + 0x278ull;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            t35_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01da7cc4ull);
            s8_gnd = v_get_f32(c, 0);
            if (can_track) {
                bool gnd_flat = (isfinite(s8_gnd) && fabsf(cur_py - s8_gnd) < 0.005f &&
                                 (!dy_ok || fabsf(s8_gnd - pw->p3_last_gnd_y) < 0.005f));
                if (gnd_flat && dy_ok && (fid - pw->p3_last_frame) <= 2u) {
                    if (fid != pw->p3_last_frame && pw->p3_flat_streak < 0xffffffffu) {
                        pw->p3_flat_streak++;
                    }
                } else {
                    pw->p3_flat_streak = gnd_flat ? 1u : 0u;
                }
                pw->mem             = m;
                pw->heap_epoch      = t35_heap_epoch();
                pw->p3_owner_va     = x19_32;
                pw->p3_xf_va        = xf32;
                pw->p3_act_st       = act_st;
                pw->p3_last_py_bits = cur_py_u;
                pw->p3_last_gnd_y   = s8_gnd;
                pw->p3_last_frame   = fid;
            } else {
                pw->p3_flat_streak = 0u;
            }
        }
    }
#else
    v_set_u32_zero_hi(c, 0, 0u);
    c->x[0] = body68 + 0x278ull;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01da7cc4ull);
    s8_gnd = v_get_f32(c, 0);
#endif

    c->x[0] = x19;
    t35_call_hle(c, hle_game_01dacd40, 0x01dacd40ull, 0x01da7cd0ull);
    m_st32(m, sp32 + 0x20u, v_get_u32(c, 0));
    m_st32(m, sp32 + 0x24u, v_get_u32(c, 1));
    m_st32(m, sp32 + 0x28u, v_get_u32(c, 2));

    uint32_t b32 = m_ldp32(m, x19_32 + 0x68u);
    m_st32(m, sp32 + 0x2cu, m_ld32(m, b32 + 0x278u));
    m_st32(m, sp32 + 0x30u, m_ld32(m, b32 + 0x27cu));
    m_st32(m, sp32 + 0x34u, m_ld32(m, b32 + 0x280u));

    c->x[0] = x19;
    t35_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01da7cf8ull);
    m_st32(m, sp32 + 0x1cu, (uint32_t)c->x[0]);

    c->x[0] = x19;
    t35_call_hle(c, hle_game_017bc0b0, 0x017bc0b0ull, 0x01da7d0cull);
    c->x[1] = 1ull;
    c->x[2] = sp + 0x38ull;
    t35_call_hle(c, hle_game_017cf9a0, 0x017cf9a0ull, 0x01da7d18ull);

    m_st32(m, sp32 + 0x3cu, m_ld32(m, sp32 + 0x24u));

    c->x[0] = x19;
    t35_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01da7d28ull);
    c->x[0] = (uint64_t)(uint32_t)c->x[0];
    t35_call_hle(c, hle_game_01dd7d50, 0x01dd7d50ull, 0x01da7d30ull);

    uint64_t row = c->x[0];
    int clamp_gnd = 1;
    if (row != 0ull && m_ld32(m, (uint32_t)row) != 0u) {
        uint32_t row32    = (uint32_t)row;
        uint32_t flag_va  = m_ldp32(m, 0x042fbb58u);
        uint32_t cache_va = m_ldp32(m, 0x042fbb60u);
        for (;;) {
            int32_t off;
            if (m_ld8(m, flag_va) == 0u) {
                m_st8(m, flag_va, 1u);
                for (uint32_t k = 0u; k < 0x90u; k += 8u) {
                    m_st64(m, cache_va + k, 0xffffffffffffffffull);
                }
                off = -1;
            } else {
                off = (int32_t)m_ld32(m, cache_va + 0x84u);
                if (off >= 0) {
                    uint64_t ptr = row + (uint64_t)(int64_t)off;
                    if (ptr != 0ull && m_ld8(m, (uint32_t)ptr) == 0u) {
                        clamp_gnd = 0;
                    }
                    break;
                }
                if (off != -1) break;
            }

            uint32_t rel = m_ld32(m, row32);
            if (rel == 0u) break;
            uint32_t hdr = row32 - rel;
            if (hdr == 0u) break;
            uint32_t cols = hdr + ((m_ld8(m, hdr + 0xau) == 0u) ? 0xcu : 0x1cu);
            if (cols == 0u) break;
            uint32_t cnt = (uint32_t)m_ld16(m, hdr + 8u);
            m_st32(m, cache_va + 0x84u, 0xfffffffeu);
            if (cnt == 0u) break;
            int found = 0;
            for (uint32_t i = 0u; i < cnt; i++) {
                if (m_ld32(m, cols + (i << 3)) == 0xaa0070b7u) {
                    uint32_t co = m_ld32(m, cols + (i << 3) + 4u);
                    if (co == 0xffffffffu) co = 0u;
                    m_st32(m, cache_va + 0x84u, co);
                    found = 1;
                    break;
                }
            }
            if (!found || m_ld32(m, row32) == 0u) break;
        }
    }

    if (clamp_gnd) {
        float y = m_ldf32(m, sp32 + 0x24u);
        if (y < s8_gnd) m_stf32(m, sp32 + 0x24u, s8_gnd);
    }

    uint32_t b32_2 = m_ldp32(m, x19_32 + 0x68u);
    m_st32(m, sp32 + 0x48u, m_ld32(m, b32_2 + 0x2b0u));
    m_st32(m, sp32 + 0x4cu, m_ld32(m, b32_2 + 0x2b4u));
    m_st32(m, sp32 + 0x50u, m_ld32(m, b32_2 + 0x2b8u));
    m_st32(m, sp32 + 0x54u, m_ld32(m, b32_2 + 0x2dcu));

    float vx  = m_ldf32(m, b32_2 + 0x294u);
    float vz  = m_ldf32(m, b32_2 + 0x29cu);
    float spd = t35_fsqrt_checked(c, vx * vx + vz * vz, 0x01da7e94ull);
    m_stf32(m, sp32 + 0x58u, spd);

    m_st32(m, sp32 + 0x5cu, m_ld32(m, x19_32 + 0x12dcu));
    m_st32(m, sp32 + 0x60u, m_ld32(m, x19_32 + 0x12e0u));
    m_st32(m, sp32 + 0x64u, m_ld32(m, x19_32 + 0x12e4u));

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    c->x[1] = x19 + 0x15e8ull;
    c->x[2] = sp + 0x18ull;
    t35_call_hle(c, hle_game_01e8bcb0, 0x01e8bcb0ull, 0x01da7ec8ull);

done:
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 57. 0x026629f0 (222 insns): ASController::calcFootIkBlend
ACNH_HOT void hle_game_026629f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x0_32    = (uint32_t)c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint64_t x21      = c->x[3];
    uint32_t x21_32   = (uint32_t)x21;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];

    uint64_t p70 = m_ld64(m, x0_32 + 0x70u);
    if (p70 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t p70_32 = (uint32_t)p70;
    int32_t  slot_i = (int32_t)m_ld32(m, x21_32 + 0x48u);
    int32_t  cnt18  = (int32_t)m_ld32(m, p70_32 + 0x18u);

    uint64_t sp   = saved_sp - 0x1f0ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp = sp;

    if (slot_i < 0 || cnt18 <= slot_i) {
        uint64_t vt0 = m_ld64(m, 0x042d0670u) + 0x10ull;
        m_st64(m, sp32 + 0x30u, vt0);
        m_st64(m, sp32 + 0x38u, sp + 0x44ull);
        m_st32(m, sp32 + 0x40u, 0x100u);
        c->x[0] = sp + 0x30ull;
        t35_call_hle(c, hle_game_02990780, 0x02990780ull, 0x02662ce4ull);

        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
        m_st8(m, m_ldp32(m, sp32 + 0x38u), nul);
        m_st64(m, sp32 + 0x30u, m_ld64(m, 0x042d07a0u) + 0x10ull);

        uint32_t p50 = m_ldp32(m, p70_32 + 0x50u);
        uint32_t p10 = m_ldp32(m, p50 + 0x10u);
        uint32_t p8  = m_ldp32(m, p10 + 8u);
        int64_t  o24 = (int64_t)(int32_t)m_ld32(m, p8 + 0x24u);
        int64_t  o8  = (int64_t)(int32_t)m_ld32(m, p8 + 8u);
        c->x[0] = sp + 0x30ull;
        c->x[1] = 0x039b23d4ull;
        c->x[2] = (uint64_t)((int64_t)(uint64_t)p8 + o24 + o8);
        t35_call(c, 0x02990820ull, 0x02662d34ull);
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t arr20 = m_ldp32(m, p70_32 + 0x20u);
    uint32_t ent_s = ((uint32_t)cnt18 > (uint32_t)slot_i)
                         ? (uint32_t)((int64_t)arr20 + ((int64_t)slot_i << 4))
                         : arr20;
    uint32_t s_obj = m_ldp32(m, ent_s);
    uint64_t x22   = m_ld64(m, s_obj + 0x98u);
    if (x22 == 0ull) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    uint32_t x22_32 = (uint32_t)x22;
    int32_t  n25    = (int32_t)m_ld32(m, x22_32 + 0xa0u);
    if (n25 < 1) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    float    s8_w  = m_ldf32(m, s_obj + 0xb4u);
    uint32_t zv32  = m_ldp32(m, 0x042d06b0u);
    uint32_t a0    = m_ld32(m, zv32);
    uint32_t a1    = m_ld32(m, zv32 + 4u);
    uint32_t a2    = m_ld32(m, zv32 + 8u);
    uint32_t b0    = a0, b1 = a1, b2 = a2;
    uint8_t  nul   = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    float    k_01  = u32_to_f32(0x3dcccccd);
    float    k_eps = u32_to_f32(0x34000000);
    uint32_t found = 0u;
    uint32_t cnt_u = (uint32_t)n25;

    for (uint32_t i = 0u; i < cnt_u; i++) {
        uint32_t cap20 = m_ld32(m, x22_32 + 0x20u);
        uint32_t arr28 = m_ldp32(m, x22_32 + 0x28u);
        uint32_t x24   = (i < cap20) ? (arr28 + i * 0x28u) : arr28;
        if (x24 == 0u) continue;
        uint32_t d0 = m_ldp32(m, x24);
        if (m_ld32(m, d0 + 4u) != m_ld32(m, x21_32)) continue;
        uint32_t d8 = m_ldp32(m, x24 + 8u);
        if (d8 == 0u) continue;

        float s14 = m_ldf32(m, d8 + 0x10u);
        float s12 = m_ldf32(m, d8 + 0x14u);

        c->x[0] = x22;
        c->x[1] = (uint64_t)x24;
        c->x[2] = (uint64_t)m_ld32(m, x21_32 + 4u);
        t35_call_hle(c, hle_game_02f29c70, 0x02f29c70ull, 0x02662b20ull);
        m_st64(m, sp32 + 0x30u, ss_vt);
        m_st64(m, sp32 + 0x38u, c->x[0]);

        c->x[0] = x22;
        c->x[1] = (uint64_t)x24;
        c->x[2] = (uint64_t)m_ld32(m, x21_32 + 8u);
        t35_call_hle(c, hle_game_02f29fb0, 0x02f29fb0ull, 0x02662b34ull);
        uint32_t vptr = (uint32_t)c->x[0];
        float s11 = m_ldf32(m, vptr);
        float s15 = m_ldf32(m, vptr + 4u);
        float s13 = m_ldf32(m, vptr + 8u);

        t35_call_ss_term(c, sp + 0x30ull, 0x02662b4cull);
        t35_call_ss_term(c, sp + 0x30ull, 0x02662b5cull);
        uint64_t s_a = m_ld64(m, sp32 + 0x38u);
        t35_call_ss_term(c, x21 + 0x10ull, 0x02662b70ull);
        uint64_t s_b = m_ld64(m, x21_32 + 0x18u);

        int eq = 0;
        if (s_a == s_b) {
            eq = 1;
        } else {
            uint32_t pa = m_ldp32(m, sp32 + 0x38u);
            uint32_t pb = (uint32_t)s_b;
            for (uint32_t k = 0u; k <= 0x80000u; k += 3u) {
                uint8_t c0a = m_ld8(m, pa + k), c0b = m_ld8(m, pb + k);
                if (c0a != c0b) break;
                if (c0a == nul) { eq = 1; break; }
                uint8_t c1a = m_ld8(m, pa + k + 1u), c1b = m_ld8(m, pb + k + 1u);
                if (c1a != c1b) break;
                if (c1a == nul) { eq = 1; break; }
                uint8_t c2a = m_ld8(m, pa + k + 2u), c2b = m_ld8(m, pb + k + 2u);
                if (c2a != c2b) break;
                if (c2a == nul) { eq = 1; break; }
            }
        }

        int pass = 0;
        if (s14 >= 0.5f) {
            pass = 1;
        } else if (s8_w > k_01) {
            float df = s8_w - s14;
            float ad = (df < 0.0f || df != df) ? t35_fneg_s(df) : df;
            if (ad <= k_eps) pass = 1;
        }
        if (pass) {
            uint32_t r0 = f32_to_u32(s12 * s11);
            uint32_t r1 = f32_to_u32(s12 * s15);
            uint32_t r2 = f32_to_u32(s12 * s13);
            if (eq) {
                a0 = r0; a1 = r1; a2 = r2;
            } else {
                b0 = r0; b1 = r1; b2 = r2;
            }
            found = 1u;
        }
    }

    if (found != 0u) {
        uint32_t x20_32 = (uint32_t)x20;
        uint32_t x19_32 = (uint32_t)x19;
        m_st32(m, x20_32,      a0);
        m_st32(m, x20_32 + 4u, a1);
        m_st32(m, x20_32 + 8u, a2);
        m_st32(m, x19_32,      b0);
        m_st32(m, x19_32 + 4u, b1);
        m_st32(m, x19_32 + 8u, b2);
        c->x[0] = 1ull;
    } else {
        c->x[0] = 0ull;
    }
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 58. 0x02ab6e20 (20 insns): ModelUnit::getBoneParentHandle
ACNH_HOT void hle_game_02ab6e20(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t x0_32    = (uint32_t)c->x[0];
    uint32_t x1_32    = (uint32_t)c->x[1];
    uint64_t saved_lr = c->x[30];

    uint32_t w19  = (uint32_t)m_ld16(m, x1_32);
    uint32_t w20  = (uint32_t)m_ld16(m, x1_32 + 2u);
    int64_t  idx0 = (int64_t)(int16_t)w19;
    uint32_t arr  = m_ldp32(m, x0_32 + 0x38u);
    uint32_t slot = m_ldp32(m, (uint32_t)((int64_t)arr + (idx0 << 3)));
    uint64_t unit = m_ld64(m, slot);
    uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)unit) + 0xd0u);

    c->x[0] = unit;
    c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)w20;
    t35_call(c, vfn, 0x02ab6e54ull);

    uint64_t res = (uint64_t)w19;
    res = (res & ~0x00000000ffff0000ull) | (((uint64_t)w20 & 0xffffull) << 16);
    res = (res & ~0x0000ffff00000000ull) | (((uint64_t)(uint32_t)c->x[0] & 0xffffull) << 32);
    c->x[0]  = res;
    c->x[30] = saved_lr;
}

// Helper for 0x011a9970 player slot lookup
static uint32_t t35_11a9970_slot(Cpu *c, uint32_t x20_32, uint64_t x19, uint64_t lr) {
    const uint8_t *m = c->mem;
    c->x[0] = x19;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, lr);
    uint32_t base = x20_32 + 0x1a8u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        int8_t sb = (int8_t)m_ld8(m, (uint32_t)x19);
        if ((uint8_t)sb < 8u) {
            return (uint32_t)((int64_t)base + (int64_t)sb * 0xb0ll);
        }
    }
    return base;
}

// Helper for 0x011a9970 "cvrt" flag computation
static uint32_t t35_11a9970_cvrt_flags(Cpu *c, uint32_t ss_va, float s8,
                                       uint64_t lr1, uint64_t lr2) {
    const uint8_t *m = c->mem;
    t35_call_ss_term(c, (uint64_t)ss_va, lr1);
    t35_call_ss_term(c, (uint64_t)ss_va, lr2);
    uint64_t sptr = m_ld64(m, ss_va + 8u);
    uint32_t w8;
    if (sptr == 0x0391f8aeull) {
        w8 = 3u;
    } else {
        uint32_t p  = (uint32_t)sptr;
        uint8_t  c0 = m_ld8(m, p);
        if (c0 != (uint8_t)'c') {
            w8 = 1u;
        } else {
            uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
            if (c0 == nul) {
                w8 = 3u;
            } else {
                uint8_t c1 = m_ld8(m, p + 1u);
                if (c1 != (uint8_t)'v') {
                    w8 = 1u;
                } else if (c1 == nul) {
                    w8 = 3u;
                } else {
                    uint8_t c2 = m_ld8(m, p + 2u);
                    if (c2 != (uint8_t)'r') {
                        w8 = 1u;
                    } else if (c2 == nul) {
                        w8 = 3u;
                    } else {
                        w8 = (m_ld8(m, p + 3u) == (uint8_t)'t') ? 3u : 1u;
                    }
                }
            }
        }
    }
    return (s8 == 0.0f) ? (w8 | 4u) : w8;
}

// 59. 0x011a9970 (646 insns): Effect/ToolActorMgr::requestToolEffect
ACNH_HOT void hle_game_011a9970(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x20      = c->x[0];
    uint64_t x26      = c->x[1];
    uint64_t x23      = c->x[2];
    uint64_t x21      = c->x[3];
    uint64_t x19      = c->x[4];
    uint32_t w22      = (uint32_t)c->x[5];
    V128     v9_sv    = c->v[0];
    V128     v10_sv   = c->v[1];
    V128     v8_sv    = c->v[2];
    float    s10_f    = v_get_f32(c, 1);
    float    s8_f     = v_get_f32(c, 2);
    uint32_t x20_32   = (uint32_t)x20;
    uint32_t x21_32   = (uint32_t)x21;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x190ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = x26;
    t35_call(c, 0x01f58a90ull, 0x011a99c4ull);
    uint32_t w24 = (uint32_t)c->x[0];

    c->x[0] = x19;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x011a99d0ull);
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 0xf8ull;
    c->x[1] = m_ld64(m, 0x042d76e8u);
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x011a99e8ull);

    uint32_t ret_val = 0u;
    uint64_t mgr_act = m_ld64(m, sp32 + 0xf8u);
    if (mgr_act != 0ull) {
        t35_init_rtti_guard(c, 0x042d76f0u, 0x042d1620u, 0x042d76f8u, 0x011aa2ecull, 0x011aa314ull);
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)mgr_act) + 0x20u);
        c->x[0] = mgr_act;
        c->x[1] = m_ld64(m, 0x042d76f8u);
        t35_call(c, vfn20, 0x011a9a18ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st8(m, sp32 + 0x101u, 0u);
        }
    }

    uint64_t outer_obj = m_ld64(m, sp32 + 0xf8u);
    if (outer_obj == 0ull || m_ld8(m, sp32 + 0x100u) == 0u || m_ld8(m, sp32 + 0x101u) == 0u) {
        goto cleanup_outer;
    }

    if (m_ld8(m, x20_32 + 0x728u) != 0u) {
        c->x[0] = outer_obj;
        c->x[1] = x19;
        c->x[2] = 0ull;
        t35_call(c, 0x011a61d0ull, 0x011a9a4cull);
        m_st32(m, sp32 + 0x10u, (uint32_t)c->x[0]);

        c->x[0] = sp + 0x20ull;
        c->x[1] = sp + 0x10ull;
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x011a9a60ull);

        uint64_t sub = m_ld64(m, sp32 + 0x20u);
        if (sub != 0ull) {
            t35_init_rtti_guard(c, 0x042d3640u, 0x042d1620u, 0x042d3648u, 0x011aa324ull, 0x011aa34cull);
            uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x20u);
            c->x[0] = sub;
            c->x[1] = m_ld64(m, 0x042d3648u);
            t35_call(c, vfn20, 0x011a9a90ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                m_st8(m, sp32 + 0x29u, 0u);
            }
        }
        uint64_t sub2 = m_ld64(m, sp32 + 0x20u);
        if (sub2 != 0ull && m_ld8(m, sp32 + 0x28u) != 0u && m_ld8(m, sp32 + 0x29u) != 0u) {
            m_st8(m, (uint32_t)sub2 + 0x33cu, m_ld8(m, (uint32_t)sub2 + 0x33cu) | 1u);
            c->v[0] = v9_sv;
            c->v[1] = v10_sv;
            c->v[2] = v8_sv;
            c->x[0] = m_ld64(m, sp32 + 0x20u);
            c->x[1] = x23;
            c->x[2] = x21;
            c->x[3] = x19;
            c->x[4] = (uint64_t)(w22 & 1u);
            t35_call(c, 0x011a2db0ull, 0x011a9b28ull);
        }
        c->x[0] = sp + 0x20ull;
        t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9b30ull);
        ret_val = 1u;
        goto cleanup_outer;
    }

    c->x[0] = outer_obj;
    c->x[1] = x19;
    t35_call(c, 0x011aa390ull, 0x011a9b48ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        m_st8(m, sp32 + 0x11cu, 0u);
        c->x[0] = m_ld64(m, sp32 + 0xf8u);
        c->x[1] = x19;
        c->x[2] = sp + 0x11cull;
        t35_call(c, 0x011a61d0ull, 0x011a9b60ull);
        m_st32(m, sp32 + 0x118u, (uint32_t)c->x[0]);
        if (m_ld8(m, sp32 + 0x11cu) == 0u) {
            ret_val = 1u;
            goto cleanup_outer;
        }

        c->x[0] = sp + 0x10ull;
        c->x[1] = sp + 0x118ull;
        c->x[2] = 0ull;
        t35_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x011a9b7cull);

        uint64_t sub = m_ld64(m, sp32 + 0x10u);
        if (sub != 0ull) {
            t35_init_rtti_guard(c, 0x042d3640u, 0x042d1620u, 0x042d3648u, 0x011aa35cull, 0x011aa384ull);
            uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0x20u);
            c->x[0] = sub;
            c->x[1] = m_ld64(m, 0x042d3648u);
            t35_call(c, vfn20, 0x011a9bacull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                m_st8(m, sp32 + 0x19u, 0u);
            }
        }
        uint64_t sub2 = m_ld64(m, sp32 + 0x10u);
        if (sub2 == 0ull || m_ld8(m, sp32 + 0x18u) == 0u || m_ld8(m, sp32 + 0x19u) == 0u) {
            c->x[0] = sp + 0x10ull;
            t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9cc0ull);
            ret_val = 0u;
            goto cleanup_outer;
        }

        m_st8(m, (uint32_t)sub2 + 0x33cu, m_ld8(m, (uint32_t)sub2 + 0x33cu) | 1u);
        c->v[0] = v9_sv;
        c->v[1] = v10_sv;
        c->v[2] = v8_sv;
        c->x[0] = m_ld64(m, sp32 + 0x10u);
        c->x[1] = x23;
        c->x[2] = x21;
        c->x[3] = x19;
        c->x[4] = (uint64_t)(w22 & 1u);
        t35_call(c, 0x011a2db0ull, 0x011a9c44ull);

        uint32_t sl0 = t35_11a9970_slot(c, x20_32, x19, 0x011a9c4cull);
        if (m_ld32(m, sl0) == w24) {
            c->x[0] = sp + 0x10ull;
            t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9cc0ull);
            ret_val = 1u;
            goto cleanup_outer;
        }

        uint32_t sl1 = t35_11a9970_slot(c, x20_32, x19, 0x011a9f64ull);
        m_st32(m, sl1, w24);
        uint32_t sl2 = t35_11a9970_slot(c, x20_32, x19, 0x011a9f94ull);
        m_st32(m, sl2 + 0xa0u, m_ld32(m, x21_32));
        m_st32(m, sl2 + 0xa4u, m_ld32(m, x21_32 + 4u));
        m_st32(m, sl2 + 0xa8u, m_ld32(m, x21_32 + 8u));
        uint32_t sl3 = t35_11a9970_slot(c, x20_32, x19, 0x011a9fd8ull);
        c->x[0] = x19;
        t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x011aa004ull);
        m_st8(m, sl3 + 0xacu, (((uint32_t)c->x[0] & 1u) != 0u) ? m_ld8(m, (uint32_t)x19) : 0xffu);
        uint32_t sl4 = t35_11a9970_slot(c, x20_32, x19, 0x011aa01cull);
        c->x[1] = (uint64_t)(sl4 + 8u);
        c->x[2] = (uint64_t)w24;
        t35_call(c, 0x011aa7b0ull, 0x011aa04cull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            c->x[0] = sp + 0x10ull;
            t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9cc0ull);
            ret_val = 0u;
            goto cleanup_outer;
        }

        c->x[0] = sp + 8ull;
        t35_call(c, 0x011a6560ull, 0x011aa058ull);
        uint32_t w25 = m_ld32(m, m_ldp32(m, 0x042d7778u));
        m_st32(m, sp32 + 8u,  w24);
        m_st32(m, sp32 + 0xcu, w25);

        c->x[0] = sp + 0x20ull;
        t35_call_hle(c, hle_game_01034ad0, 0x01034ad0ull, 0x011aa070ull);
        c->x[0] = sp + 0x20ull;
        c->x[1] = x23;
        t35_call(c, 0x01034d60ull, 0x011aa07cull);
        c->x[0] = sp + 0x20ull;
        c->x[1] = (uint64_t)m_ld32(m, x21_32 + 4u);
        t35_call(c, 0x01034d90ull, 0x011aa088ull);
        c->v[0] = v9_sv;
        c->x[0] = sp + 0x20ull;
        t35_call(c, 0x01034d80ull, 0x011aa094ull);

        uint32_t sl5 = t35_11a9970_slot(c, x20_32, x19, 0x011aa09cull);
        c->x[0] = sp + 0x20ull;
        c->x[1] = (uint64_t)(sl5 + 8u);
        t35_call(c, 0x01034dc0ull, 0x011aa0ccull);

        m_st32(m, sp32 + 0x24u, w25);
        c->x[0] = sp + 0x20ull;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)w24;
        t35_call(c, 0x01034da0ull, 0x011aa0e0ull);

        uint32_t sl6 = t35_11a9970_slot(c, x20_32, x19, 0x011aa0e8ull);
        uint32_t f2  = t35_11a9970_cvrt_flags(c, sl6 + 8u, s8_f, 0x011aa118ull, 0x011aa128ull);
        c->x[0] = sp + 0x20ull;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)f2;
        t35_call(c, 0x01034da0ull, 0x011aa278ull);

        c->x[0] = sp + 0x20ull;
        c->x[1] = 2ull;
        c->x[2] = 0ull;
        t35_call(c, 0x01034da0ull, 0x011aa288ull);

        c->x[0] = m_ld64(m, sp32 + 0xf8u);
        c->x[1] = x19;
        c->x[2] = sp + 8ull;
        c->x[3] = sp + 0x20ull;
        t35_call(c, 0x011a5af0ull, 0x011aa29cull);
        uint32_t ok = (uint32_t)c->x[0];
        if (ok != 0u) {
            c->x[0] = sp + 0x20ull;
            t35_call_hle(c, hle_game_01034f20, 0x01034f20ull, 0x011aa2a8ull);
            ret_val = 1u;
        } else {
            c->x[0] = m_ld64(m, sp32 + 0xf8u);
            c->x[1] = x19;
            t35_call(c, 0x011a5ec0ull, 0x011aa2c0ull);
            c->x[0] = x20;
            c->x[1] = x19;
            t35_call(c, 0x011aa550ull, 0x011aa2ccull);
            c->x[0] = sp + 0x20ull;
            t35_call_hle(c, hle_game_01034f20, 0x01034f20ull, 0x011aa2d4ull);
            ret_val = 0u;
        }
        c->x[0] = sp + 0x10ull;
        t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9cc0ull);
        goto cleanup_outer;
    }

    c->x[0] = x20;
    c->x[1] = x19;
    t35_call(c, 0x011aa550ull, 0x011a9c88ull);

    uint32_t sl1 = t35_11a9970_slot(c, x20_32, x19, 0x011a9c90ull);
    m_st32(m, sl1, w24);
    uint32_t sl2 = t35_11a9970_slot(c, x20_32, x19, 0x011a9cdcull);
    m_st32(m, sl2 + 0xa0u, m_ld32(m, x21_32));
    m_st32(m, sl2 + 0xa4u, m_ld32(m, x21_32 + 4u));
    m_st32(m, sl2 + 0xa8u, m_ld32(m, x21_32 + 8u));
    uint32_t sl3 = t35_11a9970_slot(c, x20_32, x19, 0x011a9d20ull);
    c->x[0] = x19;
    t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x011a9d4cull);
    m_st8(m, sl3 + 0xacu, (((uint32_t)c->x[0] & 1u) != 0u) ? m_ld8(m, (uint32_t)x19) : 0xffu);
    uint32_t sl4 = t35_11a9970_slot(c, x20_32, x19, 0x011a9d64ull);
    c->x[1] = (uint64_t)(sl4 + 8u);
    c->x[2] = (uint64_t)w24;
    t35_call(c, 0x011aa7b0ull, 0x011a9d94ull);
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        goto cleanup_outer;
    }

    c->x[0] = sp + 0x10ull;
    t35_call(c, 0x011a6560ull, 0x011a9da0ull);
    uint32_t w27 = m_ld32(m, m_ldp32(m, 0x042d7778u));
    m_st32(m, sp32 + 0x10u, w24);
    m_st32(m, sp32 + 0x14u, w27);

    uint32_t w26_flag = 0u;
    if (s10_f != 1.0f) {
        c->x[0] = sp + 0x20ull;
        c->x[1] = x26;
        t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x011a9dc8ull);
        c->x[0] = sp + 0x20ull;
        t35_call_hle(c, hle_game_01a9f670, 0x01a9f670ull, 0x011a9dd0ull);
        if ((uint32_t)c->x[0] == 0x41u) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3188u));
            c->x[1] = (uint64_t)w24;
            t35_call(c, 0x015b2b70ull, 0x011a9decull);
            w26_flag = (uint32_t)c->x[0];
        }
    }

    c->x[0] = sp + 0x20ull;
    t35_call_hle(c, hle_game_01034ad0, 0x01034ad0ull, 0x011a9e40ull);
    c->x[0] = sp + 0x20ull;
    c->x[1] = x23;
    t35_call(c, 0x01034d60ull, 0x011a9e4cull);
    c->x[0] = sp + 0x20ull;
    c->x[1] = (uint64_t)m_ld32(m, x21_32 + 4u);
    t35_call(c, 0x01034d90ull, 0x011a9e58ull);
    c->v[0] = v9_sv;
    c->x[0] = sp + 0x20ull;
    t35_call(c, 0x01034d80ull, 0x011a9e64ull);

    uint32_t sl5 = t35_11a9970_slot(c, x20_32, x19, 0x011a9e6cull);
    c->x[0] = sp + 0x20ull;
    c->x[1] = (uint64_t)(sl5 + 8u);
    t35_call(c, 0x01034dc0ull, 0x011a9e9cull);

    m_st32(m, sp32 + 0x24u, w27);
    c->x[0] = sp + 0x20ull;
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)w24;
    t35_call(c, 0x01034da0ull, 0x011a9eb0ull);

    uint32_t sl6 = t35_11a9970_slot(c, x20_32, x19, 0x011a9eb8ull);
    uint32_t f2  = t35_11a9970_cvrt_flags(c, sl6 + 8u, s8_f, 0x011a9ee8ull, 0x011a9ef8ull);
    c->x[0] = sp + 0x20ull;
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)f2;
    t35_call(c, 0x01034da0ull, 0x011aa1bcull);

    c->x[0] = sp + 0x20ull;
    c->x[1] = 2ull;
    c->x[2] = 0ull;
    t35_call(c, 0x01034da0ull, 0x011aa1ccull);

    if ((w26_flag & 1u) != 0u) {
        c->x[0] = sp + 0x20ull;
        c->x[1] = 2ull;
        c->x[2] = ((w22 & 1u) != 0u) ? 1ull : 2ull;
        t35_call(c, 0x01034da0ull, 0x011aa1ecull);
    }

    c->x[0] = m_ld64(m, sp32 + 0xf8u);
    c->x[1] = x19;
    c->x[2] = sp + 0x10ull;
    c->x[3] = sp + 0x20ull;
    t35_call(c, 0x011a5af0ull, 0x011aa200ull);
    if ((uint32_t)c->x[0] != 0u) {
        ret_val = 1u;
    } else {
        c->x[0] = m_ld64(m, sp32 + 0xf8u);
        c->x[1] = x19;
        t35_call(c, 0x011a5ec0ull, 0x011aa218ull);
        c->x[0] = x20;
        c->x[1] = x19;
        t35_call(c, 0x011aa550ull, 0x011aa224ull);
        ret_val = 0u;
    }
    c->x[0] = sp + 0x20ull;
    t35_call_hle(c, hle_game_01034f20, 0x01034f20ull, 0x011aa230ull);

cleanup_outer:
    c->x[0] = sp + 0xf8ull;
    t35_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x011a9e00ull);
    c->x[0]  = (uint64_t)ret_val;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 60. 0x017d8e10 (441 insns): HumanModelComp::updateEquipItemTransform
// Uses explicit fmaf() ONLY for exact ARM64 `fmla vD.4s, vN.4s, vM.s[i]` 3x4 matrix multiply!
ACNH_HOT void hle_game_017d8e10(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t x20    = c->x[1];
    uint32_t x20_32 = (uint32_t)x20;
    if ((int16_t)m_ld16(m, x20_32) == -2) {
        return;
    }

    uint64_t x19      = c->x[0];
    uint64_t x21      = c->x[2];
    uint64_t x25      = c->x[3];
    uint64_t x24      = c->x[4];
    uint32_t w26      = (uint32_t)c->x[5];
    uint32_t w23_in   = (uint32_t)c->x[6];
    uint32_t w22      = (uint32_t)c->x[7];
    V128     v8_sv    = c->v[0];
    V128     v11_sv   = c->v[1];
    V128     v9_sv    = c->v[2];
    V128     v10_sv   = c->v[3];
    uint32_t x19_32   = (uint32_t)x19;
    uint32_t x21_32   = (uint32_t)x21;
    uint32_t x25_32   = (uint32_t)x25;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x23_mtx  = m_ld64(m, (uint32_t)saved_sp);
    uint64_t sp       = saved_sp - 0xd0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp = sp;

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d8e78ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        c->x[0] = sp;
        c->x[1] = x20;
        t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d8e88ull);
        c->x[0] = sp;
        t35_call_hle(c, hle_game_01aae7f0, 0x01aae7f0ull, 0x017d8e90ull);
        if (((uint32_t)c->x[0] & 1u) != 0u && ((w26 & 1u) == 0u)) {
            uint32_t act  = m_ldp32(m, x19_32 + 0x48u);
            uint32_t body = m_ldp32(m, act + 0x68u);
            m_st32(m, sp32 + 0x30u, m_ld32(m, x25_32)      + m_ld32(m, body + 0x2b0u));
            m_st32(m, sp32 + 0x58u, m_ld32(m, x25_32 + 4u) + m_ld32(m, body + 0x2b4u));
            m_st32(m, sp32 + 0x50u, m_ld32(m, x25_32 + 8u) + m_ld32(m, body + 0x2b8u));

            c->x[0] = sp;
            c->x[1] = sp + 0x30ull;
            c->x[2] = sp + 0x58ull;
            c->x[3] = sp + 0x50ull;
            t35_call_hle(c, hle_game_0101ce00, 0x0101ce00ull, 0x017d8ee4ull);

            uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d3ee8u));
            c->x[0] = sp + 0x48ull;
            c->x[1] = x24;
            t35_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x017d8efcull);

            c->v[0] = v8_sv;
            c->v[1] = v11_sv;
            c->v[2] = v10_sv;
            c->x[0] = mgr;
            c->x[1] = x20;
            c->x[2] = x21;
            c->x[3] = sp;
            c->x[4] = sp + 0x48ull;
            c->x[5] = (uint64_t)(w23_in & 1u);
            t35_call_hle(c, hle_game_011a9970, 0x011a9970ull, 0x017d8f24ull);
            goto finish_reset;
        }
    }

    c->x[0] = x20;
    t35_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x017d8f34ull);
    int item_valid = (((uint32_t)c->x[0] & 1u) != 0u);
    if (item_valid) {
        c->x[0] = sp + 0x30ull;
        c->x[1] = x20;
        t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x017d8f44ull);
        if (m_ld8(m, x19_32 + 0x48d0u) != 0u) {
            c->x[0] = sp + 0x30ull;
            t35_call_hle(c, hle_game_01a9f670, 0x01a9f670ull, 0x017d8f58ull);
            if ((uint32_t)c->x[0] == 0x38u) {
                c->v[0] = v8_sv;
                c->x[0] = x19;
                t35_call_hle(c, hle_game_017d42a0, 0x017d42a0ull, 0x017d8f74ull);

                uint64_t vfn308 = m_ld64(m, m_ldp32(m, x19_32) + 0x308u);
                c->x[0] = x19;
                c->x[8] = sp;
                t35_call(c, vfn308, 0x017d8f88ull);

                m_st32(m, sp32 + 0x58u, 0u);
                uint64_t vfn2b0 = m_ld64(m, m_ldp32(m, x19_32) + 0x2b0u);
                c->x[0] = x19;
                c->x[1] = sp;
                c->x[2] = sp + 0x58ull;
                t35_call(c, vfn2b0, 0x017d8fa4ull);

                uint32_t act = m_ldp32(m, x19_32 + 0x48u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)m_ld32(m, act + 0x230u);
                c->x[2] = 2ull;
                t35_call_hle(c, hle_game_017d7200, 0x017d7200ull, 0x017d8fb8ull);
                if (c->x[0] != 0ull) {
                    uint32_t b2 = (uint32_t)c->x[0];
                    memcpy(m + b2 + 0x344u, m + 0x039d5610u, 16u);
                    memcpy(m + b2 + 0x354u, m + 0x039d5620u, 16u);
                    memcpy(m + b2 + 0x364u, m + 0x039d51b0u, 16u);
                }
                goto finish_reset;
            }
        }
    }

    uint32_t id_va   = m_ldp32(m, 0x042d17b0u);
    uint32_t x23_32  = (uint32_t)x23_mtx;
    int      is_iden = 1;
    for (uint32_t k = 0u; k < 12u; k++) {
        if (m_ldf32(m, x23_32 + (k << 2)) != m_ldf32(m, id_va + (k << 2))) {
            is_iden = 0;
            break;
        }
    }

    if (is_iden) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e60u));
        c->v[0] = v8_sv;
        c->v[1] = v9_sv;
        c->x[1] = x19;
        c->x[2] = x20;
        c->x[3] = x21;
        c->x[4] = (uint64_t)(w22 & 1u);
        t35_call(c, 0x014be330ull, 0x017d9210ull);
    } else {
        float m0[4] = { 1.0f, 0.0f, 0.0f, m_ldf32(m, x21_32) };
        float m1[4] = { 0.0f, 1.0f, 0.0f, m_ldf32(m, x21_32 + 4u) };
        float m2[4] = { 0.0f, 0.0f, 1.0f, m_ldf32(m, x21_32 + 8u) };

        if ((w22 & 1u) != 0u) {
            uint32_t act    = m_ldp32(m, x19_32 + 0x48u);
            uint32_t id_val = m_ld32(m, act + 0x230u);
            uint32_t ang_out_off;
            if (!item_valid) {
                m_st32(m, sp32 + 0x58u, id_val);
                c->x[0] = sp + 0x58ull;
                c->x[1] = 0ull;
                c->x[8] = sp + 0x30ull;
                t35_call_hle(c, hle_game_017c95d0, 0x017c95d0ull, 0x017d9110ull);
                ang_out_off = 0x30u;
            } else {
                m_st32(m, sp32 + 0x50u, id_val);
                c->x[0] = sp + 0x50ull;
                c->x[1] = 0ull;
                c->x[8] = sp + 0x58ull;
                t35_call_hle(c, hle_game_017c95d0, 0x017c95d0ull, 0x017d926cull);
                ang_out_off = 0x58u;
            }

            uint32_t ang  = m_ld32(m, sp32 + ang_out_off);
            uint32_t tbl  = m_ldp32(m, 0x042d1428u);
            float    frac = (float)(ang & 0xffffffu) * u32_to_f32(0x33800000u);
            uint32_t ent  = tbl + ((ang >> 20) & 0xff0u);
            float    sc_s1 = m_ldf32(m, tbl)      + m_ldf32(m, tbl + 4u)  * 0.0f;
            float    sc_s3 = m_ldf32(m, tbl + 8u) + m_ldf32(m, tbl + 12u) * 0.0f;
            float    sin_y = m_ldf32(m, ent)      + frac * m_ldf32(m, ent + 4u);
            float    cos_y = m_ldf32(m, ent + 8u) + frac * m_ldf32(m, ent + 12u);

            float r_s4   = sc_s1 * sc_s3;
            float r_s5   = sc_s3 * cos_y;
            float r_s2   = sc_s1 * cos_y;
            float r_s6   = sc_s1 * sin_y;
            float r_s18  = (sc_s3 * r_s6) - r_s4;
            float r_s3sq = sc_s3 * sc_s3;
            float r_s6b  = r_s3sq + (sc_s1 * r_s6);
            float r_s1b  = (sc_s1 * sc_s1) + (r_s3sq * sin_y);
            float r_s0b  = (r_s4 * sin_y) - r_s4;

            float v2[4]  = { r_s5, r_s18, r_s1b, 0.0f };
            float v16[4] = { r_s2, r_s6b, r_s0b, 0.0f };
            float v17[4] = { t35_fneg_s(sin_y), r_s2, r_s5, 0.0f };

            float n0[4], n1[4], n2[4];
            for (int k = 0; k < 4; k++) {
                float a0 = fmaf(v17[k], m0[2], fmaf(v16[k], m0[1], v2[k] * m0[0]));
                float a1 = fmaf(v17[k], m1[2], fmaf(v16[k], m1[1], v2[k] * m1[0]));
                float a2 = fmaf(v17[k], m2[2], fmaf(v16[k], m2[1], v2[k] * m2[0]));
                n0[k] = ((k == 3) ? m0[3] : 0.0f) + a0;
                n1[k] = ((k == 3) ? m1[3] : 0.0f) + a1;
                n2[k] = ((k == 3) ? m2[3] : 0.0f) + a2;
            }
            for (int k = 0; k < 4; k++) { m0[k] = n0[k]; m1[k] = n1[k]; m2[k] = n2[k]; }
        }

        float r0[4], r1[4], r2[4];
        for (int k = 0; k < 4; k++) {
            r0[k] = m_ldf32(m, x23_32 + (uint32_t)(k << 2));
            r1[k] = m_ldf32(m, x23_32 + 0x10u + (uint32_t)(k << 2));
            r2[k] = m_ldf32(m, x23_32 + 0x20u + (uint32_t)(k << 2));
        }
        for (int k = 0; k < 4; k++) {
            float o0 = ((k == 3) ? m0[3] : 0.0f) + fmaf(r2[k], m0[2], fmaf(r1[k], m0[1], r0[k] * m0[0]));
            float o1 = ((k == 3) ? m1[3] : 0.0f) + fmaf(r2[k], m1[2], fmaf(r1[k], m1[1], r0[k] * m1[0]));
            float o2 = ((k == 3) ? m2[3] : 0.0f) + fmaf(r2[k], m2[2], fmaf(r1[k], m2[1], r0[k] * m2[0]));
            m_stf32(m, sp32 + (uint32_t)(k << 2),         o0);
            m_stf32(m, sp32 + 0x10u + (uint32_t)(k << 2), o1);
            m_stf32(m, sp32 + 0x20u + (uint32_t)(k << 2), o2);
        }

        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e60u));
        c->v[0] = v8_sv;
        c->x[1] = x19;
        c->x[2] = x20;
        c->x[3] = sp;
        t35_call(c, 0x014be590ull, 0x017d942cull);
    }

finish_reset:
    t35_copy_item8(m, x19_32 + 0x948u, m_ldp32(m, 0x042d25e0u));

    uint32_t zv32 = m_ldp32(m, 0x042d06b0u);
    uint32_t z0   = m_ld32(m, zv32);
    uint32_t z1   = m_ld32(m, zv32 + 4u);
    uint32_t z2   = m_ld32(m, zv32 + 8u);
    m_st32(m, x19_32 + 0x950u, z0);
    m_st32(m, x19_32 + 0x954u, z1);
    m_st32(m, x19_32 + 0x958u, z2);
    m_st32(m, x19_32 + 0x95cu, 0x3f800000u);
    m_st16(m, x19_32 + 0x960u, 0xff00u);
    m_st32(m, x19_32 + 0x968u, m_ld32(m, m_ldp32(m, 0x042d1430u)));
    m_st16(m, x19_32 + 0x970u, 0u);
    m_st32(m, x19_32 + 0x974u, 0x3f800000u);
    m_st64(m, x19_32 + 0x97cu, 0x3f80000000000000ull);
    memcpy(m + x19_32 + 0x984u, m + 0x039d5680u, 16u);
    memcpy(m + x19_32 + 0x994u, m + 0x039d59a0u, 16u);
    memcpy(m + x19_32 + 0x9a4u, m + 0x039d50f0u, 16u);
    m_st32(m, x19_32 + 0x9b4u, 0u);
    m_st8(m,  x19_32 + 0x9b8u, 0u);
    m_st32(m, x19_32 + 0x9c8u, z0);
    m_st32(m, x19_32 + 0x9ccu, z1);
    m_st32(m, x19_32 + 0x9d0u, z2);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// BATCH 4: NPC P2/P3 & Player P2 (10 PCs)
// ============================================================================

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
// Wave Q11 Cut #7: Position integration & model translation sync for distant/off-screen walking
// Villagers taking Mode-A 15 Hz skip in Npc::calcP2 (0x01bec4b0) / Npc::calcP3 (0x01bec630).
//   - If BodyComponent pending velocity flag [xf+0x2c8] != 0, integrates pos += [xf+0x294..0x29c]
//     and clears [xf+0x2c8] = 0 (exact BodyComponent::calcPhase2 semantics; idempotent, never 2x!).
//   - Syncs updated [xf+0x278..0x280] into gsys::Model translation [model+0x244/254/264] so
//     30 Hz submitDraw (0x010455a0) & frustum culling see exact 30 Hz world position!
static inline void t35_sync_walking_villager_pos(uint8_t *m, uint64_t actor_va) {
    if (!t35_va_ok(actor_va, 0x70u)) return;
    uint32_t a32   = (uint32_t)actor_va;
    uint64_t xf_va = m_ld64(m, a32 + 0x68u);
    if (!t35_va_ok(xf_va, 0x2d0u)) return;
    uint32_t xf32 = (uint32_t)xf_va;

    float px = m_ldf32(m, xf32 + 0x278u);
    float py = m_ldf32(m, xf32 + 0x27cu);
    float pz = m_ldf32(m, xf32 + 0x280u);
    if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) return;

    if (m_ld8(m, xf32 + 0x2c8u) != 0u) {
        float vx = m_ldf32(m, xf32 + 0x294u);
        float vy = m_ldf32(m, xf32 + 0x298u);
        float vz = m_ldf32(m, xf32 + 0x29cu);
        if (isfinite(vx) && isfinite(vy) && isfinite(vz) &&
            fabsf(vx) <= 10.0f && fabsf(vy) <= 10.0f && fabsf(vz) <= 10.0f) {
            px += vx;
            py += vy;
            pz += vz;
            m_stf32(m, xf32 + 0x278u, px);
            m_stf32(m, xf32 + 0x27cu, py);
            m_stf32(m, xf32 + 0x280u, pz);
            m_st8(m, xf32 + 0x2c8u, 0u);
        }
    }

    uint64_t mc_va = m_ld64(m, a32 + 0x60u);
    if (t35_va_ok(mc_va, 0x8b0u)) {
        uint64_t mdl_va = m_ld64(m, (uint32_t)mc_va + 0x8a8u);
        if (t35_va_ok(mdl_va, 0x268u)) {
            uint32_t m32 = (uint32_t)mdl_va;
            m_stf32(m, m32 + 0x244u, px);
            m_stf32(m, m32 + 0x254u, py);
            m_stf32(m, m32 + 0x264u, pz);
        }
    }
}

// Wave Q14 Rank 8 + Wave Q17 + Wave T2: Distant (> 55.0u from cam.at) or
// off-camera Villager cosmetic-only skip predicate for Npc::calcP2 (0x01bec4b0) / Npc::calcP3
// (0x01bec630) under gov >= 3 dense outdoor. STRICTLY vt == 0x040d58a0u Villager (NEVER Player!),
// never active speakers/emoters/reactors!
static inline bool t35_villager_far22_or_offcam_cosmetic_skip(
    const uint8_t *m, uint64_t x19, uint32_t mc_flags, uint64_t mc_va) {
    if (acnh_perf_cpu_gov_level() < 3u || !acnh_perf_dense_island_active()) {
        return false;
    }
    uint32_t x19_32 = (uint32_t)x19;
    if (!t35_va_ok(x19, 0x318u) ||
        m_ldp32(m, x19_32) != 0x040d58a0u ||
        m_ld32(m, x19_32 + 0x15cu) == 1u) {
        return false;
    }
    if (t35_va_ok(mc_va, 0xba4u) &&
        (m_ld32(m, (uint32_t)mc_va + 0xb9cu) != 0u ||
         m_ld32(m, (uint32_t)mc_va + 0xba0u) != 0u)) {
        return false;
    }
    if (t35_va_ok(mc_va, 0xdc4u) &&
        (m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) != 0u) {
        return false;
    }
    uint64_t nst_va = m_ld64(m, x19_32 + 0x300u);
    if (nst_va != 0ull && t35_va_ok(nst_va, 0x298u)) {
        uint32_t pri = m_ld32(m, (uint32_t)nst_va + 0x294u);
        if (pri == 3u || pri == 4u) {
            return false;
        }
    }
    uint64_t react_va = m_ld64(m, x19_32 + 0x310u);
    if (react_va != 0ull && t35_va_ok(react_va, 0xcu) &&
        m_ld32(m, (uint32_t)react_va + 8u) != 0u) {
        return false;
    }
    float dist_thresh = 55.0f;
    if (((mc_flags & 0x600u) == 0u &&
         acnh_perf_is_offscreen_cosmetic_skip(m, x19, mc_flags)) ||
        acnh_perf_is_distant_onscreen_villager(m, x19, dist_thresh)) {
        return true;
    }
    return false;
}
#endif

// 0x01bec630 (9 insns): Npc P3 wrapper -> hle_game_017be9c0 + tailcall 0x017efd40
ACNH_HOT ACNH_HOT_O3 void hle_game_01bec630(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19 = c->x[0];
    bool skip_human_p3 = false;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave N N2 + Wave Q11 Cut #7 Mode A + Wave Q14 Rank 8 + Wave Q17: Stationary, distant/off-screen
    // non-speaking Villager (vt == 0x040d58a0u ONLY, NEVER Player!) skips HumanBase::calcP3
    // cosmetic ground-normal/foot-order/XLink emitter work while preserving exact 30 Hz
    // position integration (t35_sync_walking_villager_pos) & reaction task enqueue (0x017efd40)!
    if (t35_va_ok(x19, 0x160u) &&
        m_ldp32(m, (uint32_t)x19) == 0x040d58a0u &&
        m_ld32(m, (uint32_t)x19 + 0x15cu) != 1u) {
        uint64_t mc_va    = m_ld64(m, (uint32_t)x19 + 0x60u);
        uint32_t mc_flags = t35_va_ok(mc_va, 0x900u) ? m_ld32(m, (uint32_t)mc_va + 0x8f8u) : 0x200u;
        if (acnh_perf_villager_mode_a_skipped(x19) ||
            t35_villager_far22_or_offcam_cosmetic_skip(m, x19, mc_flags, mc_va) ||
            acnh_perf_villager_bg_15hz_skip(m, x19, mc_flags, false)) {
            skip_human_p3 = true;
            if (t35_va_ok(mc_va, 0x46bcu)) {
                uint32_t evt_va = (uint32_t)mc_va + 0x46b9u;
                m_st16(m, evt_va, 0u);
                m_st8(m, evt_va + 2u, 0u);
            }
            t35_sync_walking_villager_pos(m, x19);
        }
    }
#endif
    if (!skip_human_p3) {
        t35_call_hle(c, hle_game_017be9c0, 0x017be9c0ull, 0x01bec644ull);
    }
    c->x[0]  = m_ld64(m, (uint32_t)x19 + 0x310u);
    c->x[30] = saved_lr;
    t35_tailcall_hle(c, hle_game_017efd40, 0x017efd40ull);
}

// 0x017efd40 (20 insns): enqueue task slot via 0x014be250
ACNH_HOT void hle_game_017efd40(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19 = c->x[0];
    uint32_t mgr_ptr = m_ldp32(m, 0x042d3e60u);
    c->x[0] = m_ld64(m, mgr_ptr);
    t35_call_hle(c, hle_game_014be250, 0x014be250ull, 0x017efd60ull);
    uint64_t slot = c->x[0];
    if (slot != 0ull) {
        uint64_t vtbl = m_ld64(m, 0x042e94c0u) + 0x10ull;
        uint64_t fn   = m_ld64(m, 0x042e94c8u);
        uint32_t s32  = (uint32_t)slot;
        m_st64(m, s32 + 0x10u, fn);
        m_st64(m, s32 + 0x18u, 0ull);
        m_st64(m, s32,         vtbl);
        m_st64(m, s32 + 8u,    x19 + 0x190ull);
    }
    c->x[0]  = slot;
    c->x[30] = saved_lr;
}

// 0x014be250 (29 insns): mutex-locked fixed pool slot allocator
ACNH_HOT void hle_game_014be250(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20 = c->x[0];
    uint64_t x19 = x20 + 0x218ull;
    c->x[0] = x19;
    t35_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x014be26cull);
    uint32_t cnt_va = (uint32_t)x20 + 0x7c58u;
    int32_t  idx    = (int32_t)m_ld32(m, cnt_va);
    uint64_t res;
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M V5: Claim slot inside cs_lock, unlock immediately, then run non-trivial reset vfn
    // outside cs_lock (slot is exclusively claimed until serial P1 reset; known 2-insn no-op
    // vfns 0x010219e0 / 0x0100a7c0 / 0x0100a7d0 are skipped completely!).
    if ((uint32_t)idx <= 0x4fu) {
        m_st32(m, cnt_va, (uint32_t)idx + 1u);
        res = x20 + ((uint64_t)(uint32_t)idx << 5) + 0x7258ull;
    } else {
        res = 0ull;
    }
    c->x[0] = x19;
    t35_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x014be2b4ull);
    if (res != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)res) + 0x10u);
        if (vfn != 0x010219e0ull && vfn != 0x0100a7c0ull && vfn != 0x0100a7d0ull) {
            c->x[0] = res;
            t35_call(c, vfn, 0x014be2acull);
        }
    }
#else
    if ((uint32_t)idx <= 0x4fu) {
        m_st32(m, cnt_va, (uint32_t)idx + 1u);
        uint64_t elem = x20 + ((uint64_t)(uint32_t)idx << 5) + 0x7258ull;
        uint64_t vfn  = m_ld64(m, m_ldp32(m, (uint32_t)elem) + 0x10u);
        c->x[0] = elem;
        t35_call(c, vfn, 0x014be2acull);
        res = elem;
    } else {
        res = 0ull;
    }
    c->x[0] = x19;
    t35_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x014be2b4ull);
#endif
    c->x[0]  = res;
    c->x[30] = saved_lr;
}

// 0x01bec4b0 (94 insns): Npc P3 update -> hle_game_017be620 + state machine dispatch
ACNH_HOT ACNH_HOT_O3 void hle_game_01bec4b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t frame    = saved_sp - 0x70ull;
    uint32_t f32      = (uint32_t)frame;
    uint32_t x19_32   = (uint32_t)x19;
    c->sp = frame;

    bool skip_human_p2       = false;
    bool skip_mode_a_lookat  = false;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    bool skip_far22_cosmetic = false;
    // Wave N N2 Mode A + Wave Q5 + Wave Q14 Rank 8 + Wave Q17: Stationary background Villager
    // (Mode A) OR distant (> 14.0u from cam.at under !ev) / off-camera Villager (gov >= 3 dense
    // outdoor, STRICTLY vt == 0x040d58a0u — NEVER Player!) skips cosmetic HumanBase::calcP2
    // (blink/env/wind) AND NpcLookAt target/IK dispatch while keeping smooth 30 Hz locomotion
    // position (t35_sync_walking_villager_pos) intact!
    if (t35_va_ok(x19, 0x160u) &&
        m_ldp32(m, x19_32) == 0x040d58a0u &&
        m_ld32(m, x19_32 + 0x15cu) != 1u) {
        if (acnh_perf_villager_mode_a_skipped(x19)) {
            skip_human_p2      = true;
            skip_mode_a_lookat = true;
        } else {
            uint64_t mc_va    = m_ld64(m, x19_32 + 0x60u);
            uint32_t mc_flags = t35_va_ok(mc_va, 0x900u) ? m_ld32(m, (uint32_t)mc_va + 0x8f8u) : 0x200u;
            if (acnh_perf_villager_bg_15hz_skip(m, x19, mc_flags, false)) {
                skip_human_p2      = true;
                skip_mode_a_lookat = true;
            } else if (t35_villager_far22_or_offcam_cosmetic_skip(m, x19, mc_flags, mc_va)) {
                skip_human_p2       = true;
                skip_far22_cosmetic = true;
            }
        }
    }
#endif
    if (!skip_human_p2) {
        t35_call_hle(c, hle_game_017be620, 0x017be620ull, 0x01bec4ccull);
    }

    uint64_t p2f8 = m_ld64(m, x19_32 + 0x2f8u);
    if (p2f8 != 0ull) {
        bool skip_npc_act = false;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
        // Wave Q10-3B + Wave Q17: Skip NpcAct::checkState (0x01c1e950 -> vt[+0x90] ambient
        // socializer 0x01bfe350 or pure-ret 0x01c21780) on odd frames for:
        //   (a) Stationary Mode-A / bg-15Hz silent bystander Villagers, OR
        //   (b) Far (> 14.0u) / off-screen walking Villagers under gov >= 3 && dense_island &&
        //       !ev && !cam_cut (non-speaking, non-emoting, non-reacting).
        // Keeps close (<= 14.0u) walking Villagers, dialogue/emoting/reacting Villagers,
        // cutscenes/cam-cuts, Player, and special NPC (0x01c4d320) strictly at 30 Hz!
        if (__builtin_expect(skip_human_p2 && t35_va_ok(p2f8, 0xab44u), 0)) {
            bool mode_a_stationary_ok = false;
            bool far14_walking_odd_ok = false;
            if (skip_mode_a_lookat) {
                uint64_t xf_va = m_ld64(m, x19_32 + 0x68u);
                if (t35_va_ok(xf_va, 0x2ccu) &&
                    m_ldf32(m, (uint32_t)xf_va + 0x290u) == 0.0f &&
                    m_ld8(m, (uint32_t)xf_va + 0x2c8u) == 0u) {
                    mode_a_stationary_ok = true;
                }
            } else if (skip_far22_cosmetic &&
                       ((acnh_perf_get_frame_count32() & 1u) != 0u) &&
                       (!t35_ev_active(m) ||
                        (acnh_perf_outdoor_dialogue_ev_active() &&
                         acnh_perf_is_distant_onscreen_villager(m, x19, 35.0f))) &&
                       !acnh_perf_is_cam_cut_cooldown()) {
                far14_walking_odd_ok = true;
            }
            if (mode_a_stationary_ok || far14_walking_odd_ok) {
                uint64_t mc_va = m_ld64(m, x19_32 + 0x60u);
                if (t35_va_ok(mc_va, 0xdc4u) &&
                    m_ld32(m, (uint32_t)mc_va + 0xb9cu) == 0u &&
                    m_ld32(m, (uint32_t)mc_va + 0xba0u) == 0u &&
                    (m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) == 0u &&
                    (m_ld8(m, (uint32_t)p2f8 + 0xab42u) & 0x20u) == 0u) {
                    uint32_t st2f8 = m_ld32(m, (uint32_t)p2f8 + 0x7768u) - 3u;
                    uint64_t vt2f8 = m_ld64(m, (uint32_t)p2f8);
                    uint64_t fn90  = t35_va_ok(vt2f8, 0x98u) ? m_ld64(m, (uint32_t)vt2f8 + 0x90u) : 0ull;
                    if (st2f8 < 5u || fn90 == 0x01c21780ull || fn90 == 0x01bfe350ull) {
                        skip_npc_act = true;
                    }
                }
            }
        }
#endif
        if (!skip_npc_act) {
            c->x[0] = p2f8;
            t35_call_hle(c, hle_game_01c1e950, 0x01c1e950ull, 0x01bec4d8ull);
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    if (__builtin_expect(skip_mode_a_lookat || skip_far22_cosmetic, 0)) {
        t35_sync_walking_villager_pos(m, x19);
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
#else
    (void)skip_mode_a_lookat;
#endif

    uint64_t vfn = m_ld64(m, m_ldp32(m, x19_32) + 0x170u);
    c->x[0] = x19;
    t35_call(c, vfn, 0x01bec4e8ull);

    int do_search = 0;
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        uint64_t x20 = m_ld64(m, x19_32 + 0x5a0u);
        if (x20 != 0ull) {
            c->x[0] = x20;
            t35_call_hle(c, hle_game_01cc1b00, 0x01cc1b00ull, 0x01bec4fcull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                uint32_t b6 = m_ld8(m, (uint32_t)x20 + 6u);
                uint32_t b7 = m_ld8(m, (uint32_t)x20 + 7u);
                uint32_t w1 = (b6 >> 2) | (b7 << 6);
                c->x[0] = frame + 0x48ull;
                c->x[1] = (uint64_t)w1;
                t35_call_hle(c, hle_game_01bc5b00, 0x01bc5b00ull, 0x01bec518ull);
                uint8_t v9 = m_ld8(m, f32 + 0x48u);
                uint8_t v8 = m_ld8(m, m_ldp32(m, 0x042d5038u));
                if (v9 != v8) {
                    do_search = 1;
                }
            }
        }
    }

    uint32_t found = 0u;
    if (do_search) {
        c->x[8] = frame + 0x30ull;
        t35_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x01bec564ull);
        c->x[8] = frame + 0x20ull;
        t35_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x01bec56cull);
        c->x[0] = frame + 0x10ull;
        c->x[1] = frame + 0x30ull;
        t35_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01bec578ull);
        m_st8(m,  f32 + 0x18u, m_ld8(m,  f32 + 0x38u));
        m_st32(m, f32 + 0x14u, m_ld32(m, f32 + 0x34u));

        c->x[0] = frame + 0x10ull;
        c->x[1] = frame + 0x20ull;
        t35_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01bec594ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            for (;;) {
                c->x[0] = frame + 0x10ull;
                t35_call_hle(c, hle_game_01e669b0, 0x01e669b0ull, 0x01bec5bcull);
                c->x[1] = c->x[0];
                c->x[0] = frame + 8ull;
                t35_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01bec5c8ull);
                c->x[0] = frame + 8ull;
                t35_call_hle(c, hle_game_01e76cd0, 0x01e76cd0ull, 0x01bec5d0ull);
                if (m_ld8(m, (uint32_t)c->x[0]) == m_ld8(m, f32 + 0x48u)) {
                    c->x[0] = frame + 8ull;
                    t35_call_hle(c, hle_game_01e6f120, 0x01e6f120ull, 0x01bec5e8ull);
                    found = (uint32_t)c->x[0];
                    break;
                }
                c->x[0] = frame + 0x10ull;
                t35_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x01bec5a4ull);
                c->x[0] = frame + 0x10ull;
                c->x[1] = frame + 0x20ull;
                t35_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01bec5b0ull);
                if (((uint32_t)c->x[0] & 1u) == 0u) {
                    break;
                }
            }
        }
    }

    if (found != 0u) {
        c->x[0] = m_ld64(m, x19_32 + 0x300u);
        c->x[1] = 1ull;
        t35_call_hle(c, hle_game_01c8e1a0, 0x01c8e1a0ull, 0x01bec614ull);
        c->x[0] = m_ld64(m, x19_32 + 0x300u);
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)found;
        t35_call_hle(c, hle_game_01c8ccb0, 0x01c8ccb0ull, 0x01bec624ull);
    } else {
        c->x[0] = m_ld64(m, x19_32 + 0x300u);
        c->x[1] = 1ull;
        t35_call_hle(c, hle_game_01c8e3b0, 0x01c8e3b0ull, 0x01bec540ull);
    }

    c->x[0] = m_ld64(m, x19_32 + 0x300u);
    t35_call_hle(c, hle_game_01c8ccd0, 0x01c8ccd0ull, 0x01bec548ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x01c8ccd0 (16 insns): Npc state-machine member-function pointer table tailcall
ACNH_HOT void hle_game_01c8ccd0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0      = c->x[0];
    int64_t  idx     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x294u);
    uint32_t base    = (uint32_t)x0 + 0x10u;
    uint32_t slot    = ((uint32_t)idx < 5u) ? (base + ((uint32_t)idx << 7)) : base;
    int64_t  st      = (int64_t)(int32_t)m_ld32(m, slot);
    uint64_t tbl     = m_ld64(m, 0x042f9878u);
    uint32_t ent     = (uint32_t)((int64_t)tbl + (st << 4));
    uint64_t fn      = m_ld64(m, ent);
    int64_t  delta   = (int64_t)m_ld64(m, ent + 8u);
    uint64_t adj     = (delta < 0) ? ~((~(uint64_t)delta) >> 1) : ((uint64_t)delta >> 1);
    c->x[0] = x0 + adj;
#ifndef GAME_HOT_HLE_STANDALONE
    switch (fn) {
    case 0x01c8a750ull: hle_game_01c8a750(c); return;
    case 0x01c8a760ull: hle_game_01c8a760(c); return;
    case 0x01c8a880ull: hle_game_01c8a880(c); return;
    case 0x01c8b1f0ull: hle_game_01c8b1f0(c); return;
    default: break;
    }
#endif
    t35_tailcall(c, fn);
}

// 0x01c8e1a0 (131 insns): Npc state slot copy + priority bitmask update
ACNH_HOT void hle_game_01c8e1a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t w25      = (uint32_t)c->x[1];
    uint32_t x19_32   = (uint32_t)x19;
    uint32_t base     = x19_32 + 0x10u;
    uint32_t cur_i    = m_ld32(m, x19_32 + 0x294u);
    uint32_t x23      = (cur_i < 5u) ? (base + (cur_i << 7)) : base;
    uint32_t x24      = (w25   < 5u) ? (base + (w25   << 7)) : base;

    m_st32(m, x24,        m_ld32(m, x23));
    m_st32(m, x24 + 4u,   m_ld32(m, x23 + 4u));
    m_st32(m, x24 + 8u,   m_ld32(m, x23 + 8u));
    uint64_t d0c = m_ld64(m, x23 + 0xcu);
    m_st32(m, x24 + 0x14u, m_ld32(m, x23 + 0x14u));
    m_st64(m, x24 + 0xcu,  d0c);

    uint32_t x22     = x23 + 0x18u;
    uint64_t dst_buf = m_ld64(m, x24 + 0x20u);
    t35_call_ss_term(c, (uint64_t)x22, 0x01c8e224ull);
    uint64_t src_buf = m_ld64(m, x23 + 0x20u);
    if (dst_buf != src_buf) {
        t35_call_ss_term(c, (uint64_t)x22, 0x01c8e240ull);
        uint32_t sptr = m_ldp32(m, x23 + 0x20u);
        uint8_t  nul  = m_ld8(m, m_ldp32(m, 0x042d0660u));
        uint32_t len  = t35_sead_strlen3(m, sptr, nul);
        int32_t  cap  = (int32_t)m_ld32(m, x24 + 0x28u);
        int32_t  ncpy = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
        if (ncpy > 0) {
            memmove(m + (uint32_t)dst_buf, m + (uint32_t)src_buf, (size_t)ncpy);
        }
        m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)ncpy), nul);
    }

    m_st32(m, x24 + 0x70u, m_ld32(m, x23 + 0x70u));
    m_st32(m, x24 + 0x74u, m_ld32(m, x23 + 0x74u));
    m_st32(m, x24 + 0x78u, m_ld32(m, x23 + 0x78u));
    m_st8(m,  x24 + 0x7cu, m_ld8(m,  x23 + 0x7cu));
    m_st8(m,  x24 + 0x7du, m_ld8(m,  x23 + 0x7du));
    m_st8(m,  x24 + 0x7eu, m_ld8(m,  x23 + 0x7eu));

    uint32_t mask = (uint32_t)m_ld8(m, x19_32 + 0x290u) | (1u << (w25 & 31u));
    m_st8(m, x19_32 + 0x290u, (uint8_t)mask);

    uint32_t top;
    if ((mask & 0x10u) != 0u) {
        top = 4u;
    } else if ((mask & 0x08u) != 0u) {
        top = 3u;
    } else if ((mask & 0x04u) != 0u) {
        top = 2u;
    } else {
        top = ((mask & 0x02u) != 0u) ? 1u : 0u;
    }
    m_st32(m, x19_32 + 0x294u, top);
    c->x[30] = saved_lr;
}

// 0x01c5f350 (41 insns): Npc component linear vec3 step interpolation
ACNH_HOT void hle_game_01c5f350(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    t35_call_hle(c, hle_game_0102e380, 0x0102e380ull, 0x01c5f364ull);

    int32_t cnt = (int32_t)m_ld32(m, x19_32 + 0x2fcu);
    if (cnt >= 1) {
        float inv = 1.0f / (float)cnt;
        float s1  = m_ldf32(m, x19_32 + 0x2e4u);
        float s2  = m_ldf32(m, x19_32 + 0x2e8u);
        float s3  = m_ldf32(m, x19_32 + 0x2ecu);
        float s4  = m_ldf32(m, x19_32 + 0x2f0u);
        float s5  = m_ldf32(m, x19_32 + 0x2f4u);
        float s6  = m_ldf32(m, x19_32 + 0x2f8u);
        float d4  = inv * (s4 - s1);
        float d5  = inv * (s5 - s2);
        float d6  = inv * (s6 - s3);
        m_stf32(m, x19_32 + 0x2e4u, s1 + d4);
        m_stf32(m, x19_32 + 0x2e8u, s2 + d5);
        m_stf32(m, x19_32 + 0x2ecu, s3 + d6);
        m_st32(m,  x19_32 + 0x2fcu, (uint32_t)(cnt - 1));
    } else {
        m_st64(m, x19_32 + 0x2e4u, m_ld64(m, x19_32 + 0x2f0u));
        m_st32(m, x19_32 + 0x2ecu, m_ld32(m, x19_32 + 0x2f8u));
    }
    c->x[30] = saved_lr;
}

// 0x01c65080 (15 insns): Npc flag check + tailcall hle_game_017d2520
ACNH_HOT void hle_game_01c65080(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t obj      = m_ld64(m, x19_32 + 0x4940u);
    uint64_t vfn      = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x220u);
    c->x[0] = obj;
    t35_call(c, vfn, 0x01c650a0ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        m_st32(m, x19_32 + 0xb9cu, 1u);
    }
    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t35_tailcall_hle(c, hle_game_017d2520, 0x017d2520ull);
}

// 0x017c05d0 (275 insns): Player P2 center + 8-direction ring ground probe
ACNH_HOT void hle_game_017c05d0(Cpu *c) {
    static const uint64_t k_lr_cb70[8] = {
        0x017c064cull, 0x017c06c8ull, 0x017c0740ull, 0x017c07b8ull,
        0x017c0830ull, 0x017c08a8ull, 0x017c0924ull, 0x017c09a0ull
    };
    static const uint64_t k_lr_b280[8] = {
        0x017c0690ull, 0x017c070cull, 0x017c0784ull, 0x017c07fcull,
        0x017c0874ull, 0x017c08ecull, 0x017c0968ull, 0x017c09e4ull
    };
    static const uint64_t k_lr_6d10[8] = {
        0x017c0698ull, 0x017c0714ull, 0x017c078cull, 0x017c0804ull,
        0x017c087cull, 0x017c08f4ull, 0x017c0970ull, 0x017c09ecull
    };
    static const uint64_t k_lr_b3e0[8] = {
        0x017c06a4ull, 0x017c0720ull, 0x017c0798ull, 0x017c0810ull,
        0x017c0888ull, 0x017c0900ull, 0x017c097cull, 0x017c09f8ull
    };

    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    float    s8       = v_get_f32(c, 0);
    uint64_t frame    = saved_sp - 0x70ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    c->x[0] = frame + 0x30ull;
    c->x[1] = x19;
    t35_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x017c05fcull);
    c->x[0] = frame + 0x30ull;
    t35_call_hle(c, hle_game_01186d10, 0x01186d10ull, 0x017c0604ull);
    uint32_t w20 = (uint32_t)c->x[0];
    c->x[0] = frame + 0x30ull;
    t35_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x017c0610ull);
    if ((w20 & 1u) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    float abs_r = (s8 < 0.0f) ? t35_fneg_s(s8) : s8;
    float eps   = m_ldf32(m, 0x039d6484u);
    if (abs_r < eps) {
        c->x[0]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    for (uint32_t i = 0u; i < 8u; i++) {
        uint32_t ang = (i == 0u) ? 0u : (uint32_t)(i * m_ld32(m, 0x044a2d24u));
        m_st32(m, f32 + 0x28u, ang);
        v_setf32_zero_hi(c, 0, 1.0f);
        c->x[0] = frame + 0x28ull;
        c->x[1] = frame + 0x18ull;
        t35_call_hle(c, hle_game_0101cb70, 0x0101cb70ull, k_lr_cb70[i]);

        float d0 = m_ldf32(m, f32 + 0x18u) * s8;
        float d1 = m_ldf32(m, f32 + 0x1cu) * s8;
        float d2 = m_ldf32(m, f32 + 0x20u) * s8;
        m_stf32(m, f32 + 0x18u, d0);
        m_stf32(m, f32 + 0x1cu, d1);
        m_stf32(m, f32 + 0x20u, d2);

        m_stf32(m, f32 + 0x08u, d0 + m_ldf32(m, x19_32));
        m_stf32(m, f32 + 0x0cu, d1 + m_ldf32(m, x19_32 + 4u));
        m_stf32(m, f32 + 0x10u, d2 + m_ldf32(m, x19_32 + 8u));

        c->x[0] = frame + 0x30ull;
        c->x[1] = frame + 0x08ull;
        t35_call_hle(c, hle_game_0152b280, 0x0152b280ull, k_lr_b280[i]);
        c->x[0] = frame + 0x30ull;
        t35_call_hle(c, hle_game_01186d10, 0x01186d10ull, k_lr_6d10[i]);
        w20 = (uint32_t)c->x[0];
        c->x[0] = frame + 0x30ull;
        t35_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, k_lr_b3e0[i]);
        if ((w20 & 1u) == 0u) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x017cc9e0 (119 insns): Player P2 actor ref lock + ground body pos/radius update
ACNH_HOT void hle_game_017cc9e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t w0_in    = (uint32_t)c->x[0];
    uint64_t x19      = c->x[1];
    uint32_t w2_in    = (uint32_t)c->x[2];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0x50ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    m_st32(m, f32 + 0x28u, w0_in);
    m_st32(m, f32 + 0x20u, w2_in);
    c->x[0] = frame + 0x10ull;
    c->x[1] = frame + 0x28ull;
    c->x[2] = frame + 0x20ull;
    c->x[3] = 0ull;
    t35_call(c, 0x0103fb30ull, 0x017cca10ull);

    uint64_t x20 = m_ld64(m, f32 + 0x10u);
    if (x20 != 0ull) {
        t35_init_rtti_guard(c, 0x042e8e40u, 0x042d1620u, 0x042e8e48u,
                            0x017ccb58ull, 0x017ccb80ull);
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x20u);
        c->x[0] = x20;
        c->x[1] = m_ld64(m, 0x042e8e48u);
        t35_call(c, vfn, 0x017cca40ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st8(m, f32 + 0x19u, 0u);
        }

        uint64_t actor = m_ld64(m, f32 + 0x10u);
        if (actor != 0ull && m_ld8(m, f32 + 0x18u) != 0u && m_ld8(m, f32 + 0x19u) != 0u) {
            uint64_t comp68 = m_ld64(m, (uint32_t)actor + 0x68u);
            if (comp68 != 0ull) {
                m_st32(m, f32 + 8u, m_ld32(m, x19_32 + 0xcu));
                m_st64(m, f32,      m_ld64(m, x19_32 + 4u));
                uint64_t vf68 = m_ld64(m, m_ldp32(m, (uint32_t)comp68) + 0xf8u);
                c->x[0] = comp68;
                t35_call(c, vf68, 0x017cca84ull);
                uint32_t dst = (uint32_t)c->x[0];
                m_st32(m, dst,      m_ld32(m, f32));
                m_st32(m, dst + 4u, m_ld32(m, f32 + 4u));
                m_st32(m, dst + 8u, m_ld32(m, f32 + 8u));

                uint64_t comp90 = m_ld64(m, m_ldp32(m, f32 + 0x10u) + 0x90u);
                if (comp90 != 0ull) {
                    t35_init_rtti_guard(c, 0x042d6d90u, 0x042d6da0u, 0x042d6d98u,
                                        0x017ccb90ull, 0x017ccbb8ull);
                    uint64_t vf90 = m_ld64(m, m_ldp32(m, (uint32_t)comp90) + 0x10u);
                    c->x[0] = comp90;
                    c->x[1] = m_ld64(m, 0x042d6d98u);
                    t35_call(c, vf90, 0x017ccad0ull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        c->x[0] = x19;
                        t35_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x017ccadcull);
                        if (((uint32_t)c->x[0] & 1u) != 0u) {
                            c->x[0] = x19;
                            t35_call(c, 0x01e76ce0ull, 0x017ccae8ull);
                            if (((uint32_t)c->x[0] & 1u) == 0u) {
                                c->x[0] = comp90;
                                t35_call(c, 0x01034020ull, 0x017ccaf4ull);
                            }
                        }
                        uint32_t c90 = (uint32_t)comp90;
                        m_st32(m, c90 + 0x178u, m_ld32(m, c90 + 0x178u) | 1u);
                        float s1 = m_ldf32(m, x19_32 + 0x14u);
                        if (s1 < 0.0f) {
                            s1 = m_ldf32(m, m_ldp32(m, f32 + 0x10u) + 0x278u);
                        }
                        float s0 = m_ldf32(m, x19_32 + 0x10u);
                        if (s0 < 0.0f) {
                            s0 = m_ldf32(m, m_ldp32(m, f32 + 0x10u) + 0x274u);
                        }
                        v_setf32_zero_hi(c, 0, s0);
                        v_setf32_zero_hi(c, 1, s1);
                        c->x[0] = comp90;
                        c->x[1] = frame;
                        t35_call(c, 0x01155b60ull, 0x017ccb34ull);
                    }
                }
            }
        }
    }
    // 0x0103fcc0 is a 1-instruction pure `ret`
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// BATCH 5: FishSwim / PutItem P3 / Critter P2 (9 PCs)
// ============================================================================

// Shared Phive bone-mask dirty list propagation loop used by 0x02f58c60 and 0x02f588e0
static void t35_phive_sync_dirty_bits(Cpu *c, uint32_t x19, uint64_t lr1, uint64_t lr2) {
    uint8_t *m        = c->mem;
    uint32_t link     = m_ldp32(m, x19 + 0x40u);
    uint32_t sentinel = x19 + 0x38u;
    if (link == sentinel) {
        return;
    }
    uint32_t w22 = 0u;
    do {
        uint64_t x20    = m_ld64(m, link - 8u);
        uint32_t x20_32 = (uint32_t)x20;
        if (m_ld8(m, x20_32 + 8u) != 0u) {
            uint32_t bit = 1u << (w22 & 31u);
            uint16_t clr = (uint16_t)(~bit);
            uint32_t n   = m_ld32(m, x19 + 0x18u);
            if (n != 0u) {
                uint32_t arr = m_ldp32(m, x19 + 0x20u);
                for (uint32_t i = 0u; i < n; i++) {
                    uint32_t e = arr + (i << 3);
                    m_st16(m, e, (uint16_t)(m_ld16(m, e) & clr));
                }
                n = m_ld32(m, x19 + 0x18u);
                if (n != 0u) {
                    arr = m_ldp32(m, x19 + 0x20u);
                    for (uint32_t i = 0u; i < n; i++) {
                        uint32_t e = arr + (i << 3) + 2u;
                        m_st16(m, e, (uint16_t)(m_ld16(m, e) & clr));
                    }
                }
            }
            uint64_t vf1 = m_ld64(m, m_ldp32(m, x20_32) + 0x18u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)x19;
            t35_call(c, vf1, lr1);
            uint64_t vf2 = m_ld64(m, m_ldp32(m, x20_32) + 0x20u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)x19;
            t35_call(c, vf2, lr2);

            uint32_t n11 = m_ld32(m, x19 + 0x18u);
            if (n11 != 0u) {
                uint32_t arr13 = m_ldp32(m, x19 + 0x20u);
                uint32_t w10   = n11;
                uint32_t x9    = arr13;
                for (uint32_t i = 0u; i < n11; i++) {
                    if ((m_ld16(m, arr13 + (i << 3)) & bit) != 0u) {
                        uint32_t p = m_ld32(m, arr13 + (i << 3) + 4u);
                        while (p != 0xffffffffu) {
                            int64_t  off = (int64_t)(int32_t)p * 8;
                            uint32_t dst = (w10 > p) ? (uint32_t)((int64_t)x9 + off) : x9;
                            m_st16(m, dst, (uint16_t)(m_ld16(m, dst) | bit));
                            w10 = m_ld32(m, x19 + 0x18u);
                            x9  = m_ldp32(m, x19 + 0x20u);
                            uint32_t nxt = (w10 > p) ? (uint32_t)((int64_t)x9 + off) : x9;
                            p = m_ld32(m, nxt + 4u);
                        }
                    }
                }
                if (w10 != 0u) {
                    uint32_t n12  = w10;
                    uint32_t arr9 = x9;
                    uint32_t x13  = x9;
                    for (uint32_t i = 0u; i < n12; i++) {
                        uint32_t e = arr9 + (i << 3);
                        if ((m_ld16(m, e + 2u) & bit) != 0u) {
                            uint32_t p = m_ld32(m, e + 4u);
                            while (p != 0xffffffffu) {
                                int64_t  off = (int64_t)(int32_t)p * 8;
                                uint32_t dst = (w10 > p) ? (uint32_t)((int64_t)x13 + off) : x13;
                                m_st16(m, dst + 2u, (uint16_t)(m_ld16(m, dst + 2u) | bit));
                                w10 = m_ld32(m, x19 + 0x18u);
                                x13 = m_ldp32(m, x19 + 0x20u);
                                uint32_t nxt = (w10 > p) ? (uint32_t)((int64_t)x13 + off) : x13;
                                p = m_ld32(m, nxt + 4u);
                            }
                        }
                    }
                }
            }
            m_st8(m, x20_32 + 8u, 0u);
        }
        link = m_ldp32(m, link + 8u);
        w22++;
    } while (link != sentinel);
}

// 0x01598cb0 (28 insns): FishSwim ModelCallback
ACNH_HOT void hle_game_01598cb0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
    uint32_t x19_32   = (uint32_t)x19;
    if (x20 == 0ull || (m_ld8(m, x19_32 + 0x278u) & 2u) == 0u) {
        return;
    }
    if (m_ld64(m, x19_32 + 0x288u) == 0ull || m_ld64(m, x19_32 + 0x280u) == 0ull) {
        return;
    }
    c->x[0] = x20;
    c->x[1] = x20;
    c->x[2] = 7ull;
    t35_call(c, 0x02ab77a0ull, 0x01598cecull);

    c->x[0] = m_ld64(m, x19_32 + 0x288u);
    t35_call_hle(c, hle_game_02f58c60, 0x02f58c60ull, 0x01598cf4ull);

    c->x[0] = m_ld64(m, x19_32 + 0x280u);
    c->x[1] = x20 + 0x238ull;
    v_setf32_zero_hi(c, 0, 1.0f);
    t35_call_hle(c, hle_game_02f449b0, 0x02f449b0ull, 0x01598d04ull);

    c->x[0]  = m_ld64(m, x19_32 + 0x288u);
    c->x[30] = saved_lr;
    t35_tailcall_hle(c, hle_game_02f588e0, 0x02f588e0ull);
}

// 0x02f58c60 (197 insns): Phive bone mask pre-sync -> model-to-phive copy
ACNH_HOT void hle_game_02f58c60(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    t35_phive_sync_dirty_bits(c, x19, 0x02f58de8ull, 0x02f58dfcull);

    uint32_t skel = m_ldp32(m, m_ldp32(m, x19 + 8u) + 8u);
    int32_t  cnt  = (int32_t)m_ld32(m, skel + 8u);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t n   = m_ld32(m, x19 + 0x18u);
        uint32_t arr = m_ldp32(m, x19 + 0x20u);
        uint32_t ent = ((uint32_t)i < n) ? (arr + ((uint32_t)i << 3)) : arr;
        if (m_ld16(m, ent) != 0u) {
            c->x[0] = m_ld64(m, x19 + 8u);
            c->x[1] = (uint64_t)(uint32_t)(int32_t)(int16_t)i;
            t35_call(c, 0x02f58090ull, 0x02f58f4cull);
        }
    }
    c->x[30] = saved_lr;
}

// 0x02f588e0 (222 insns): Phive bone mask post-sync -> phive-to-model writeback
ACNH_HOT void hle_game_02f588e0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    t35_phive_sync_dirty_bits(c, x19, 0x02f58a70ull, 0x02f58a84ull);

    uint32_t x22 = m_ldp32(m, m_ldp32(m, x19 + 8u) + 8u);
    int32_t  cnt = (int32_t)m_ld32(m, x22 + 8u);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t n   = m_ld32(m, x19 + 0x18u);
        uint32_t arr = m_ldp32(m, x19 + 0x20u);
        uint32_t ent = ((uint32_t)i < n) ? (arr + ((uint32_t)i << 3)) : arr;
        if (m_ld16(m, ent + 2u) != 0u) {
            uint32_t n22  = m_ld32(m, x22 + 8u);
            uint32_t off2 = ((uint32_t)i < n22) ? ((uint32_t)i << 1) : 0u;
            if (((~(uint32_t)i) & 0xffffu) != 0u) {
                uint32_t tbl = m_ldp32(m, x22 + 0x10u);
                if (m_ld16(m, tbl + off2) != 0xffffu) {
                    uint64_t o8     = m_ld64(m, x19 + 8u);
                    uint64_t x20    = m_ld64(m, (uint32_t)o8 + 8u);
                    uint32_t bone_i = (uint32_t)(int32_t)(int16_t)i;
                    c->x[0] = o8;
                    c->x[1] = (uint64_t)bone_i;
                    t35_call_hle(c, hle_game_02f577f0, 0x02f577f0ull, 0x02f58c0cull);
                    c->x[1] = c->x[0];
                    c->x[0] = x20;
                    c->x[2] = (uint64_t)bone_i;
                    c->x[3] = 1ull;
                    c->x[4] = 1ull;
                    t35_call_hle(c, hle_game_02f56d70, 0x02f56d70ull, 0x02f58c24ull);
                }
            }
        }
    }
    c->x[30] = saved_lr;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
// Wave J J2-E.4: Per-core (ZERO TLS, ZERO locks, ZERO cross-core races!) 0-ULP bit-exact
// stationary PutItem P3 cache for items in EditState::cNone ([x19+0x8e8] == 0).
// Validates EVERY single input read by 0x015fce60 & 0x015fcf10 (item_id, rot, +0x2d0,
// +0x2c8..2cc UnitPos, +0x9f0, +0x9f4, SM state, +0xa00 ModelComp flags, global hide byte
// *(0x042d27d0)+0xb4, and global wall-dir mask *(0x042d71a0)+0xae8). On hit, still executes
// the exact per-frame FieldUnitBitset::setRect (0x014ddf40) with cached (min_x..max_z)!
typedef struct T35PutItemCacheEntry {
    uint32_t heap_epoch;
    uint32_t actor_va;
    uint32_t xf_va;
    uint32_t rot;
    uint64_t item_u64;
    uint32_t d2d0;
    uint32_t pos_ux;
    uint32_t pos_uz;
    uint32_t f9f4;
    uint32_t sm_st;
    uint32_t mc_a00;
    uint32_t mc_a00_f;
    uint32_t dir_mask;
    uint32_t min_x;
    uint32_t min_z;
    uint32_t max_x;
    uint32_t max_z;
    uint32_t last_check_frame;
    float    wx;
    float    wz;
    uint8_t  pos_ok;
    uint8_t  b9f0;
    uint8_t  hide_b;
    uint8_t  valid;
    uint8_t  settled;
} T35PutItemCacheEntry;

// Wave L WL-P23-2d: Shared bucket-locked 2-way 256-set cache (512 entries, ZERO __thread,
// ZERO lwarx/stwcx. via wiiu_atomic_lock; stops cross-core LPT migration thrashing!).
static T35PutItemCacheEntry s_t35_putitem_cache[256][2];
static uint8_t              s_t35_putitem_lru[256];

static bool t35_putitem_read_key(const uint8_t *m, uint32_t x19_32, T35PutItemCacheEntry *out) {
    if (!t35_va_ok((uint64_t)x19_32, 0xa08u)) return false;
    if (m_ld32(m, x19_32 + 0x8e8u) != 0u) return false; // EditState::cNone ONLY
    uint64_t xf64 = m_ld64(m, x19_32 + 0x68u);
    if (!t35_va_ok(xf64, 0x2b8u)) return false;
    uint32_t xf32 = (uint32_t)xf64;
    uint32_t rot  = m_ld32(m, xf32 + 0x2b4u);
    float    wx   = m_ldf32(m, xf32 + 0x278u);
    float    wz   = m_ldf32(m, xf32 + 0x280u);
    uint8_t  pok  = (isfinite(wx) && isfinite(wz)) ? 1u : 0u;

    uint32_t sm_st = 0u;
    uint64_t p70   = m_ld64(m, x19_32 + 0x70u);
    if (p70 != 0ull) {
        if (!t35_va_ok(p70, 0x284u)) return false;
        sm_st = m_ld32(m, (uint32_t)p70 + 0x280u);
    }

    uint32_t mc_a00 = 0u, mc_a00_f = 0u;
    if (sm_st != 1u) {
        uint64_t ma64 = m_ld64(m, x19_32 + 0xa00u);
        if (ma64 != 0ull) {
            if (!t35_va_ok(ma64, 0x8fcu)) return false;
            mc_a00   = (uint32_t)ma64;
            // Wave N N4: 0x015fcf10 ONLY reads/writes bit 0 of [mc_a00+0x8f8]; masking to & 1u
            // stops frustum/shadow visibility bit flips (0x600/0x1000) from thrashing the cache
            // during walking, camera pans, and ev=1 cutscenes (0-ULP exact!).
            mc_a00_f = m_ld32(m, mc_a00 + 0x8f8u) & 1u;
        }
    }

    uint8_t hide_b = 0u;
    uint64_t g27_slot = m_ld64(m, 0x042d27d0u);
    if (g27_slot != 0ull && t35_va_ok(g27_slot, 8u)) {
        uint64_t g27 = m_ld64(m, (uint32_t)g27_slot);
        if (g27 != 0ull && t35_va_ok(g27, 0xb8u)) {
            hide_b = m_ld8(m, (uint32_t)g27 + 0xb4u);
        }
    }

    uint32_t dir_mask = 0xffffffffu;
    uint64_t g71_slot = m_ld64(m, 0x042d71a0u);
    if (g71_slot != 0ull && t35_va_ok(g71_slot, 8u)) {
        uint64_t g71 = m_ld64(m, (uint32_t)g71_slot);
        if (g71 != 0ull && t35_va_ok(g71, 0xaecu)) {
            dir_mask = m_ld32(m, (uint32_t)g71 + 0xae8u);
        }
    }

    out->heap_epoch = t35_heap_epoch();
    out->actor_va   = x19_32;
    out->xf_va    = xf32;
    out->rot      = rot;
    out->wx       = wx;
    out->wz       = wz;
    out->pos_ok   = pok;
    out->item_u64 = m_ld64(m, x19_32 + 0x288u);
    out->d2d0     = m_ld32(m, x19_32 + 0x2d0u);
    out->pos_ux   = m_ld32(m, x19_32 + 0x2c8u);
    out->pos_uz   = m_ld32(m, x19_32 + 0x2ccu);
    out->f9f4     = m_ld32(m, x19_32 + 0x9f4u);
    out->sm_st    = sm_st;
    out->mc_a00   = mc_a00;
    out->mc_a00_f = mc_a00_f;
    out->dir_mask = dir_mask;
    out->b9f0     = m_ld8(m, x19_32 + 0x9f0u);
    out->hide_b   = hide_b;
    return true;
}

static bool t35_putitem_key_eq(const T35PutItemCacheEntry *a, const T35PutItemCacheEntry *b) {
    return a->valid != 0u &&
           a->heap_epoch == b->heap_epoch &&
           a->actor_va == b->actor_va &&
           a->rot      == b->rot &&
           a->item_u64 == b->item_u64 &&
           a->d2d0     == b->d2d0 &&
           a->pos_ux   == b->pos_ux &&
           a->pos_uz   == b->pos_uz &&
           a->f9f4     == b->f9f4 &&
           a->sm_st    == b->sm_st &&
           a->mc_a00   == b->mc_a00 &&
           a->mc_a00_f == b->mc_a00_f &&
           a->dir_mask == b->dir_mask &&
           a->b9f0     == b->b9f0 &&
           a->hide_b   == b->hide_b;
}
#endif

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M M4 + Wave N N4 + Wave Q9-2B + Wave Q14 Rank 8: Per-core 256-entry PutItem fast-check
// before bucket lock, per-core 1-frame world-space cam.at snapshot (zero locks, zero races!),
// 10 Hz (cad=3) throttle for stationary non-interacting PutItem actors > 12.0u from cam.at at
// gov >= 3 dense outdoor (15 Hz > 12.0u at gov < 3; 100% 30 Hz <= 12.0u or on any state/item/rot
// change; FieldUnitBitset 0x042e6d48 always 100% marked every frame!), and inline bitset OR.
static T35PutItemCacheEntry s_t35_putitem_core_cache[4][256];

typedef struct T35CamAtCache {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       frame;
    float          at_x;
    float          at_z;
    uint8_t        ok;
} T35CamAtCache;

static T35CamAtCache s_t35_cam_at_cache[4] __attribute__((aligned(64)));

static inline bool t35_read_cam_at_cached(const uint8_t *m, uint32_t core_idx, uint32_t cur_frame,
                                          float *out_tx, float *out_tz) {
    uint32_t cur_heap_ep = t35_heap_epoch();
    T35CamAtCache *cc = &s_t35_cam_at_cache[core_idx & 3u];
    if (__builtin_expect(cur_frame != 0u && cc->heap_epoch == cur_heap_ep &&
                         cc->mem == m && cc->frame == cur_frame, 1)) {
        if (!cc->ok) return false;
        *out_tx = cc->at_x;
        *out_tz = cc->at_z;
        return true;
    }
    uint8_t ok = 0u;
    float tx = 0.0f, tz = 0.0f;
    if (t35_va_ok(0x042e8158ull, 8ull)) {
        uint64_t got_va = m_ld64(m, 0x042e8158u);
        if (t35_va_ok(got_va, 8ull)) {
            uint64_t renderer = m_ld64(m, (uint32_t)got_va);
            if (t35_va_ok(renderer, 0x30ull) && m_ld32(m, (uint32_t)renderer + 0x20u) != 0u) {
                uint64_t layer_arr = m_ld64(m, (uint32_t)renderer + 0x28u);
                if (t35_va_ok(layer_arr, 8ull)) {
                    uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
                    if (t35_va_ok(layer0, 0x80ull)) {
                        uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
                        if (t35_va_ok(cam, 0x50ull)) {
                            tx = m_ldf32(m, (uint32_t)cam + 0x44u);
                            tz = m_ldf32(m, (uint32_t)cam + 0x4cu);
                            if (t35_va_ok(0x042d0780ull, 8ull)) {
                                uint64_t ms = m_ld64(m, 0x042d0780u);
                                if (t35_va_ok(ms, 8ull)) {
                                    uint64_t mgr = m_ld64(m, (uint32_t)ms);
                                    if (t35_va_ok(mgr, 0x80ull)) {
                                        uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                                        if (t35_va_ok(wc, 0x40ull) &&
                                            m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                                            float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                                            if (isfinite(z_off)) {
                                                tz -= z_off;
                                            }
                                        }
                                    }
                                }
                            }
                            if (isfinite(tx) && isfinite(tz)) {
                                ok = 1u;
                            }
                        }
                    }
                }
            }
        }
    }
    cc->mem        = m;
    cc->heap_epoch = cur_heap_ep;
    cc->frame      = cur_frame;
    cc->at_x  = tx;
    cc->at_z  = tz;
    cc->ok    = ok;
    if (!ok) return false;
    *out_tx = tx;
    *out_tz = tz;
    return true;
}

ACNH_ALWAYS_INLINE void t35_atomic_or32_guest_le(uint8_t *m, uint32_t guest_va, uint32_t le_mask) {
#if defined(__WIIU__)
    uint32_t           be_mask = __builtin_bswap32(le_mask);
    volatile uint32_t *ptr     = (volatile uint32_t *)(m + guest_va);
    if (__builtin_expect((*ptr & be_mask) == be_mask, 0)) {
        return;
    }
    uint32_t tmp;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %2\n\t"
        "   or     %0, %0, %3\n\t"
        "   stwcx. %0, 0, %2\n\t"
        "   bne-   1b"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(be_mask)
        : "cc", "memory"
    );
#else
    uint32_t           host_mask = ACNH_HOST_BE ? __builtin_bswap32(le_mask) : le_mask;
    volatile uint32_t *ptr       = (volatile uint32_t *)(m + guest_va);
    if (__builtin_expect((__atomic_load_n(ptr, __ATOMIC_RELAXED) & host_mask) == host_mask, 0)) {
        return;
    }
    __atomic_fetch_or(ptr, host_mask, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE bool t35_putitem_mark_rect_fast(uint8_t *m, uint32_t min_x, uint32_t min_z,
                                                   uint32_t max_x, uint32_t max_z) {
    if (min_x <= max_x && min_z <= max_z &&
        (max_x - min_x) <= 3u && (max_z - min_z) <= 3u &&
        max_x <= 0x11fu && max_z <= 0xffu) {
        uint32_t bitset  = m_ldp32(m, 0x042e6d48u);
        uint32_t max_idx = max_z * 0x120u + max_x;
        if (__builtin_expect((max_idx >> 13) <= 8u && (bitset & 3u) == 0u &&
                             t35_va_ok((uint64_t)bitset + 8u + ((max_idx >> 5) << 2), 4u), 1)) {
            if (__builtin_expect(min_x == max_x && min_z == max_z, 1)) {
                uint32_t mask    = 1u << (max_idx & 31u);
                uint32_t word_va = bitset + ((max_idx >> 5) << 2) + 8u;
                if ((m_ld32(m, word_va) & mask) == 0u) {
                    t35_atomic_or32_guest_le(m, word_va, mask);
                }
                return true;
            }
            for (uint32_t gz = min_z; gz <= max_z; gz++) {
                uint32_t row = gz * 0x120u;
                for (uint32_t gx = min_x; gx <= max_x; gx++) {
                    uint32_t idx     = row + gx;
                    uint32_t mask    = 1u << (idx & 31u);
                    uint32_t word_va = bitset + ((idx >> 5) << 2) + 8u;
                    // Wave Q4 (R5): Test-before-atomic-OR avoids MESI RFO bus traffic on already-set bits!
                    if ((m_ld32(m, word_va) & mask) == 0u) {
                        t35_atomic_or32_guest_le(m, word_va, mask);
                    }
                }
            }
            return true;
        }
    }
    return false;
}
#endif

// 0x015fce60 (42 insns): PutItem P3 update wrapper -> 0x015fcf10
ACNH_HOT void hle_game_015fce60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0x70ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t pc_core   = t35_core_idx();
    uint32_t pc_slot   = ((x19_32 >> 6) ^ (x19_32 >> 13)) & 255u;
    T35PutItemCacheEntry *pce = &s_t35_putitem_core_cache[pc_core][pc_slot];
    uint32_t cur_frame   = acnh_perf_get_frame_count32();
    uint32_t cur_heap_ep = t35_heap_epoch();
    // Wave Q9-2B + Wave Q14 Rank 8: For stationary non-interacting PutItem actors > 12.0u from
    // Player/cam.at during dense outdoor Island, decimate full 5-pointer-chase dirty checks to
    // 10 Hz (cad=3) at gov >= 3 (15 Hz at gov < 3), while keeping <= 12.0u AND any EditState /
    // UnitPos / item_id / rot change at 100% 30 Hz and FieldUnitBitset 100% marked every frame!
    if (__builtin_expect(
            pce->valid != 0u && pce->heap_epoch == cur_heap_ep &&
            pce->actor_va == x19_32 && pce->settled >= 2u &&
            pce->pos_ok != 0u && pce->xf_va != 0u &&
            acnh_perf_dense_island_active() &&
            t35_va_ok((uint64_t)x19_32, 0xa08u) &&
            t35_va_ok((uint64_t)pce->xf_va, 0x2b8u) &&
            m_ld32(m, x19_32 + 0x8e8u) == 0u &&
            m_ld32(m, x19_32 + 0x2c8u) == pce->pos_ux &&
            m_ld32(m, x19_32 + 0x2ccu) == pce->pos_uz &&
            m_ld64(m, x19_32 + 0x288u) == pce->item_u64 &&
            m_ld64(m, x19_32 + 0x68u) == (uint64_t)pce->xf_va &&
            m_ld32(m, pce->xf_va + 0x2b4u) == pce->rot, 0)) {
        float ctx = 0.0f, ctz = 0.0f;
        if (t35_read_cam_at_cached(m, pc_core, cur_frame, &ctx, &ctz)) {
            float dx = pce->wx - ctx;
            float dz = pce->wz - ctz;
            if ((dx * dx + dz * dz) > (12.0f * 12.0f)) {
                uint32_t cad = (acnh_perf_cpu_gov_level() >= 3u) ? 3u : 2u;
                if ((((x19_32 >> 6) + cur_frame) % cad) != 0u &&
                    (cur_frame - pce->last_check_frame) < cad) {
                    if (t35_putitem_mark_rect_fast(m, pce->min_x, pce->min_z, pce->max_x, pce->max_z)) {
                        c->sp    = saved_sp;
                        c->x[30] = saved_lr;
                        return;
                    }
                }
            }
        }
    }
#endif
    T35PutItemCacheEntry cur_key;
    uint32_t c_set = ((x19_32 >> 6) ^ (x19_32 >> 14)) & 255u;
    uint32_t c_bkt = c_set & 63u;
    bool has_key = t35_putitem_read_key(m, x19_32, &cur_key);
    if (has_key) {
        bool     hit       = false;
        uint32_t hit_min_x = 0u, hit_min_z = 0u, hit_max_x = 0u, hit_max_z = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
        if (t35_putitem_key_eq(pce, &cur_key)) {
            hit_min_x = pce->min_x;
            hit_min_z = pce->min_z;
            hit_max_x = pce->max_x;
            hit_max_z = pce->max_z;
            if (pce->settled < 4u) pce->settled++;
            pce->last_check_frame = cur_frame;
            hit = true;
        }
        if (!hit)
#endif
        {
            t35_bucket_lock(c_bkt);
            T35PutItemCacheEntry *ways = s_t35_putitem_cache[c_set];
            for (uint32_t w = 0u; w < 2u; w++) {
                if (t35_putitem_key_eq(&ways[w], &cur_key)) {
                    hit_min_x = ways[w].min_x;
                    hit_min_z = ways[w].min_z;
                    hit_max_x = ways[w].max_x;
                    hit_max_z = ways[w].max_z;
                    if (ways[w].settled < 4u) ways[w].settled++;
#ifndef GAME_HOT_HLE_STANDALONE
                    ways[w].last_check_frame = cur_frame;
                    *pce = ways[w];
#endif
                    s_t35_putitem_lru[c_set] = (uint8_t)(w ^ 1u);
                    hit = true;
                    break;
                }
            }
            t35_bucket_unlock(c_bkt);
        }
        if (hit) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave M M4 + Wave N N4: Inline 1..4x4-tile 0x014ddf40 bitset mark directly (zero call overhead!).
            if (t35_putitem_mark_rect_fast(m, hit_min_x, hit_min_z, hit_max_x, hit_max_z)) {
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
#endif
            // 0-ULP bit-exact stationary hit! Still mark the per-frame FieldUnitBitset
            // via 0x0163e940 -> 0x014ddf40 using the cached exact rect (min_x..max_z).
            m_st32(m, f32 + 0x10u, hit_min_x);
            m_st32(m, f32 + 0x14u, hit_min_z);
            m_st32(m, f32 + 0x20u, hit_max_x);
            m_st32(m, f32 + 0x24u, hit_max_z);
            c->x[0] = m_ld64(m, 0x042e6d48u);
            c->x[1] = frame;
            c->x[2] = 0ull;
            t35_call_hle(c, hle_game_014ddf40, 0x014ddf40ull, 0x015fcee8ull);
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }
#endif

    c->x[0] = frame;
    t35_call_hle(c, hle_game_0152ba70, 0x0152ba70ull, 0x015fce7cull);

    m_st64(m, f32 + 0x28u, m_ld64(m, 0x042d1598u) + 0x10ull);
    m_st64(m, f32 + 0x30u, 0ull);

    c->x[0] = frame + 0x38ull;
    c->x[1] = x19 + 0x288ull;
    t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x015fce98ull);

    c->x[0] = frame + 0x38ull;
    c->x[1] = frame + 0x28ull;
    t35_call_hle(c, hle_game_01aaf8b0, 0x01aaf8b0ull, 0x015fcea4ull);

    uint32_t rot = m_ld32(m, m_ldp32(m, x19_32 + 0x68u) + 0x2b4u);
    uint32_t dir = (rot + 0x20000000u) >> 30; // exact inline of 0x0101cee0
    m_st32(m, f32 + 0x38u, dir);

    c->x[0] = (uint64_t)m_ld32(m, x19_32 + 0x2d0u);
    t35_call_hle(c, hle_game_0163d140, 0x0163d140ull, 0x015fcec8ull);
    uint32_t flag = (uint32_t)c->x[0] & 1u;

    c->x[0] = frame;
    c->x[1] = frame + 0x28ull;
    c->x[2] = frame + 0x38ull;
    c->x[3] = x19 + 0x2c0ull;
    c->x[4] = (uint64_t)flag;
    t35_call_hle(c, hle_game_0165d910, 0x0165d910ull, 0x015fcee0ull);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    uint32_t rect_min_x = m_ld32(m, f32 + 0x10u);
    uint32_t rect_min_z = m_ld32(m, f32 + 0x14u);
    uint32_t rect_max_x = m_ld32(m, f32 + 0x20u);
    uint32_t rect_max_z = m_ld32(m, f32 + 0x24u);
#endif

    c->x[0] = frame;
    t35_call_hle(c, hle_game_0163e940, 0x0163e940ull, 0x015fcee8ull);
    c->x[0] = frame;
    t35_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x015fcef0ull);
    c->x[0] = x19;
    t35_call_hle(c, hle_game_015fcf10, 0x015fcf10ull, 0x015fcef8ull);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    if (has_key && t35_putitem_read_key(m, x19_32, &cur_key)) {
        cur_key.min_x = rect_min_x;
        cur_key.min_z = rect_min_z;
        cur_key.max_x = rect_max_x;
        cur_key.max_z = rect_max_z;
#ifndef GAME_HOT_HLE_STANDALONE
        cur_key.last_check_frame = cur_frame;
#else
        cur_key.last_check_frame = 0u;
#endif
        cur_key.valid   = 1u;
        cur_key.settled = 1u;
        t35_bucket_lock(c_bkt);
        T35PutItemCacheEntry *ways = s_t35_putitem_cache[c_set];
        uint32_t w;
        if (ways[0].valid != 0u && ways[0].actor_va == x19_32) {
            w = 0u;
        } else if (ways[1].valid != 0u && ways[1].actor_va == x19_32) {
            w = 1u;
        } else if (ways[0].valid == 0u) {
            w = 0u;
        } else if (ways[1].valid == 0u) {
            w = 1u;
        } else {
            w = s_t35_putitem_lru[c_set] & 1u;
        }
        ways[w] = cur_key;
        s_t35_putitem_lru[c_set] = (uint8_t)(w ^ 1u);
        t35_bucket_unlock(c_bkt);
#ifndef GAME_HOT_HLE_STANDALONE
        *pce = cur_key;
#endif
    }
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x015fcf10 (121 insns): PutItem P3 visibility / model flag sync
ACNH_HOT void hle_game_015fcf10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0x50ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    t35_call_hle(c, hle_game_0161cbf0, 0x0161cbf0ull, 0x015fcf28ull);
    if ((uint32_t)c->x[0] == 1u) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    int hide_branch = 0;
    if ((m_ld8(m, x19_32 + 0x9f4u) & 4u) != 0u) {
        c->x[0] = x19 + 0x288ull;
        t35_call(c, 0x01f58a90ull, 0x015fcf40ull);
        if ((uint32_t)c->x[0] != 0x16fcu) {
            uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d27d0u));
            if (m_ld8(m, g + 0xb4u) != 0u) {
                hide_branch = 1;
            }
        }
    }

    if (hide_branch) {
        uint32_t f = m_ld32(m, x19_32 + 0x9f4u);
        if ((f & 1u) == 0u) {
            uint32_t x9 = m_ldp32(m, x19_32 + 0x60u);
            if (x9 != 0u) {
                m_st8(m, f32 + 0x2cu, 0u);
                m_st32(m, x9 + 0x8f8u, m_ld32(m, x9 + 0x8f8u) & ~1u);
                uint64_t p88 = m_ld64(m, x19_32 + 0x88u);
                if (p88 != 0ull) {
                    m_st64(m, f32 + 0x08u, 0x04073f80ull);
                    m_st64(m, f32 + 0x10u, x19);
                    m_st64(m, f32 + 0x18u, frame + 0x2cull);
                    c->x[0] = p88;
                    c->x[1] = frame + 0x08ull;
                    t35_call(c, 0x0103c330ull, 0x015fcfa4ull);
                }
                f = m_ld32(m, x19_32 + 0x9f4u);
            }
            m_st32(m, x19_32 + 0x9f4u, f | 1u);
        }
    } else {
        uint32_t f = m_ld32(m, x19_32 + 0x9f4u);
        if ((f & 1u) != 0u) {
            uint32_t x9 = m_ldp32(m, x19_32 + 0x60u);
            if (x9 != 0u) {
                m_st8(m, f32 + 0x2cu, 1u);
                m_st32(m, x9 + 0x8f8u, m_ld32(m, x9 + 0x8f8u) | 1u);
                uint64_t p88 = m_ld64(m, x19_32 + 0x88u);
                if (p88 != 0ull) {
                    m_st64(m, f32 + 0x08u, 0x04073f80ull);
                    m_st64(m, f32 + 0x10u, x19);
                    m_st64(m, f32 + 0x18u, frame + 0x2cull);
                    c->x[0] = p88;
                    c->x[1] = frame + 0x08ull;
                    t35_call(c, 0x0103c330ull, 0x015fcffcull);
                }
                f = m_ld32(m, x19_32 + 0x9f4u);
            }
            m_st32(m, x19_32 + 0x9f4u, f & ~1u);
        }

        uint32_t x20 = m_ldp32(m, x19_32 + 0xa00u);
        c->x[0] = frame + 0x08ull;
        c->x[1] = x19 + 0x288ull;
        t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x015fd018ull);
        c->x[0] = frame + 0x08ull;
        t35_call_hle(c, hle_game_01aa9310, 0x01aa9310ull, 0x015fd020ull);
        int force_clear = 0;
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            uint32_t rot = m_ld32(m, m_ldp32(m, x19_32 + 0x68u) + 0x2b4u);
            m_st32(m, f32 + 0x08u, rot);
            uint32_t dir = (rot + 0x20000000u) >> 30;
            m_st32(m, f32 + 0x2cu, dir);
            if (dir < 4u) {
                c->x[0] = (uint64_t)dir;
                t35_call_hle(c, hle_game_01880cb0, 0x01880cb0ull, 0x015fd04cull);
                if (((uint32_t)c->x[0] & 1u) == 0u) {
                    force_clear = 1;
                }
            }
        }
        uint32_t v10 = m_ld32(m, x20 + 0x8f8u);
        if (force_clear) {
            m_st32(m, x20 + 0x8f8u, v10 & ~1u);
        } else {
            m_st32(m, x20 + 0x8f8u, (m_ld8(m, x19_32 + 0x9f0u) == 0u) ? (v10 | 1u) : (v10 & ~1u));
        }
    }

    c->x[0] = frame + 0x08ull;
    c->x[1] = x19 + 0x288ull;
    t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x015fd07cull);
    c->x[0] = frame + 0x08ull;
    t35_call_hle(c, hle_game_01aa9310, 0x01aa9310ull, 0x015fd084ull);
    int set_bit1 = 0;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        uint32_t rot = m_ld32(m, m_ldp32(m, x19_32 + 0x68u) + 0x2b4u);
        m_st32(m, f32 + 0x08u, rot);
        uint32_t dir = (rot + 0x20000000u) >> 30;
        m_st32(m, f32 + 0x2cu, dir);
        if (dir < 4u) {
            c->x[0] = (uint64_t)dir;
            t35_call_hle(c, hle_game_01880cb0, 0x01880cb0ull, 0x015fd0b0ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                set_bit1 = 1;
            }
        }
    }
    if (!set_bit1 && m_ld8(m, x19_32 + 0x9f0u) != 0u) {
        set_bit1 = 1;
    }
    uint32_t f = m_ld32(m, x19_32 + 0x9f4u);
    m_st32(m, x19_32 + 0x9f4u, set_bit1 ? (f | 2u) : (f & ~2u));

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x0160b100 (36 insns): PutItem ModelComp P3 -> hle_game_01044020 + scale sync
ACNH_HOT void hle_game_0160b100(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0x30ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    t35_call_hle(c, hle_game_01044020, 0x01044020ull, 0x0160b118ull);

    if ((m_ld32(m, x19_32 + 0xb58u) & 1u) != 0u) {
        uint32_t comp68 = m_ldp32(m, m_ldp32(m, x19_32 + 0x48u) + 0x68u);
        m_st64(m, f32,      m_ld64(m, comp68 + 0x2a0u));
        m_st32(m, f32 + 8u, m_ld32(m, comp68 + 0x2a8u));
        m_st32(m, f32 + 0xcu, 0x3f800000u);
    } else {
        m_st64(m, f32,      0x3f8000003f800000ull);
        m_st64(m, f32 + 8u, 0x3f8000003f800000ull);
    }

    c->x[0] = x19;
    c->x[1] = frame;
    c->x[2] = 1ull;
    t35_call(c, 0x01045fd0ull, 0x0160b180ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x0164ea20 (77 insns): PutItem ModelCallback 3x4 FMA child-bone transform
ACNH_HOT void hle_game_0164ea20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x1       = c->x[1];
    uint32_t x20_32   = (uint32_t)x20;
    if (x1 == 0ull) {
        return;
    }
    int32_t idx0 = (int32_t)m_ld32(m, x20_32 + 0xb18u);
    if (idx0 < 0) {
        return;
    }
    int32_t idx1 = (int32_t)m_ld32(m, x20_32 + 0xb1cu);
    if (idx1 < 0) {
        return;
    }
    uint32_t arr  = m_ldp32(m, (uint32_t)x1 + 0x38u);
    uint64_t obj0 = m_ld64(m, m_ldp32(m, arr + ((uint32_t)idx0 << 3)));
    uint64_t obj1 = m_ld64(m, m_ldp32(m, arr + ((uint32_t)idx1 << 3)));
    if (obj0 == 0ull || obj1 == 0ull) {
        return;
    }

    uint64_t frame = saved_sp - 0x90ull;
    uint32_t f32   = (uint32_t)frame;
    c->sp = frame;

    uint32_t ident = m_ldp32(m, 0x042d17b0u);
    memcpy(m + f32 + 0x10u, m + ident, 0x30u);
    memcpy(m + f32 + 0x40u, m + ident, 0x30u);

    uint64_t vf60 = m_ld64(m, m_ldp32(m, (uint32_t)obj0) + 0x60u);
    c->x[0] = obj0;
    c->x[1] = frame + 0x10ull;
    c->x[2] = frame;
    c->x[3] = 0ull;
    t35_call(c, vf60, 0x0164eabcull);

    float b0[4], b1[4], b2[4];
    for (uint32_t j = 0u; j < 4u; j++) {
        b0[j] = m_ldf32(m, f32 + 0x10u + (j << 2));
        b1[j] = m_ldf32(m, f32 + 0x20u + (j << 2));
        b2[j] = m_ldf32(m, f32 + 0x30u + (j << 2));
    }
    for (uint32_t r = 0u; r < 3u; r++) {
        uint32_t ro = x20_32 + 0xb20u + (r << 4);
        float a0 = m_ldf32(m, ro);
        float a1 = m_ldf32(m, ro + 4u);
        float a2 = m_ldf32(m, ro + 8u);
        float a3 = m_ldf32(m, ro + 12u);
        uint32_t out_o = f32 + 0x40u + (r << 4);
        for (uint32_t j = 0u; j < 4u; j++) {
            float acc = b0[j] * a0;
            acc = fmaf(b1[j], a1, acc);
            acc = fmaf(b2[j], a2, acc);
            float bias = (j == 3u) ? a3 : 0.0f;
            m_stf32(m, out_o + (j << 2), bias + acc);
        }
    }

    uint64_t vf50 = m_ld64(m, m_ldp32(m, (uint32_t)obj1) + 0x50u);
    c->x[0] = obj1;
    c->x[1] = frame + 0x40ull;
    c->x[2] = 0ull;
    t35_call(c, vf50, 0x0164eb44ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x018dba80 (9 insns): Critter P2 wrapper -> 0x01198cd0 + tailcall 0x018db900
ACNH_HOT void hle_game_018dba80(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    t35_call_hle(c, hle_game_01198cd0, 0x01198cd0ull, 0x018dba94ull);
    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t35_tailcall_hle(c, hle_game_018db900, 0x018db900ull);
}

// 0x018db900 (90 insns): Critter P2 player proximity/reaction check
ACNH_HOT void hle_game_018db900(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t frame    = saved_sp - 0x40ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    t35_call(c, 0x011995c0ull, 0x018db91cull);
    if ((m_ld8(m, (uint32_t)c->x[0]) & 2u) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = frame;
    c->x[1] = m_ld64(m, 0x042dba70u);
    c->x[2] = 0ull;
    t35_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x018db940ull);

    uint32_t w20 = 0u;
    uint64_t obj = m_ld64(m, f32);
    if (obj != 0ull) {
        t35_init_rtti_guard(c, 0x042dba78u, 0x042d1620u, 0x042dba80u,
                            0x018dba3cull, 0x018dba64ull);
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u);
        c->x[0] = obj;
        c->x[1] = m_ld64(m, 0x042dba80u);
        t35_call(c, vfn, 0x018db970ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st8(m, f32 + 0xau, 0u);
        }

        uint64_t p0 = m_ld64(m, f32);
        if (p0 != 0ull && m_ld8(m, f32 + 8u) != 0u && m_ld8(m, f32 + 0xau) != 0u) {
            uint32_t arr = m_ldp32(m, 0x042d7428u);
            uint32_t k   = 0u;
            for (; k < 0x900u; k += 2u) {
                uint32_t e = arr + (k << 2);
                if (m_ld32(m, e + 8u) != 0u || m_ld32(m, e + 0xcu) != 0u) {
                    break;
                }
            }
            if (k < 0x900u) {
                c->x[0] = p0;
                t35_call(c, 0x01956820ull, 0x018db9c4ull);
                uint64_t lst = c->x[0];
                if (lst != 0ull) {
                    uint32_t cnt = m_ld32(m, (uint32_t)lst);
                    if (cnt != 0u) {
                        uint64_t x21 = m_ld64(m, (uint32_t)lst + 8u) + 0x28ull;
                        for (uint32_t i = 0u; i < cnt; i++) {
                            c->x[0] = x19;
                            c->x[1] = x21;
                            t35_call(c, 0x011992d0ull, 0x018db9e4ull);
                            if (((uint32_t)c->x[0] & 1u) != 0u) {
                                c->x[0] = x19;
                                t35_call(c, 0x01199370ull, 0x018dba28ull);
                                w20 = 1u;
                                break;
                            }
                            x21 += 0x38ull;
                        }
                    }
                }
            }
        }
    }
    // 0x01040040 is a 1-instruction pure `ret`
    c->x[0]  = (uint64_t)w20;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// BATCH 6: XLink P3 & Camera P2 (7 PCs)
// ============================================================================

// 0x010716b0 (7 insns): XLink P3 skip-gate + vtable[0x128] tailcall
ACNH_HOT void hle_game_010716b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0      = (uint32_t)c->x[0];
    uint32_t actor   = m_ldp32(m, x0 + 0x48u);
    if ((m_ld32(m, actor + 0x248u) & (1u << 9)) != 0u) {
        return;
    }
    uint64_t vfn = m_ld64(m, m_ldp32(m, x0) + 0x128u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (vfn == 0x010827a0ull) {
        hle_game_010827a0(c);
        return;
    }
#endif
    t35_tailcall(c, vfn);
}

// 0x0107d2a0 (77 insns): XLink FishObject P3 update
ACNH_HOT void hle_game_0107d2a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0xe0ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    uint64_t ss_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_s = m_ld64(m, 0x042d0660u);
    m_st64(m, f32 + 0x70u, m_ld64(m, 0x042d3190u) + 0x10ull);
    m_st64(m, f32 + 0x78u, ss_vtbl);
    m_st64(m, f32 + 0x80u, empty_s);
    m_st64(m, f32 + 0x88u, ss_vtbl);
    m_st64(m, f32 + 0x90u, empty_s);
    m_st64(m, f32 + 0x98u, 0ull);
    m_st64(m, f32 + 0xa0u, 0ull);

    uint64_t comp60 = m_ld64(m, m_ldp32(m, x19_32 + 0x48u) + 0x60u);
    m_st64(m, f32 + 0xa8u, comp60);
    if (comp60 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    uint64_t p8a8 = m_ld64(m, (uint32_t)comp60 + 0x8a8u);
    m_st64(m, f32 + 0xa0u, p8a8);
    if (p8a8 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    m_st16(m, f32 + 0x18u, 0x100u);
    m_st64(m, f32 + 0x20u, frame + 0x70ull);
    m_st64(m, f32 + 0x28u, ss_vtbl);
    m_st64(m, f32 + 0x30u, m_ld64(m, x19_32 + 0x300u)); // inline 0x029904f0 #1
    m_st64(m, f32 + 0x38u, ss_vtbl);
    m_st64(m, f32 + 0x40u, empty_s);
    m_st64(m, f32 + 0x48u, ss_vtbl);
    m_st64(m, f32 + 0x50u, empty_s);
    m_st64(m, f32 + 0x58u, ss_vtbl);
    m_st64(m, f32 + 0x60u, 0x039242e1ull); // inline 0x029904f0 #2 ("FishObject")
    m_st64(m, f32 + 0x68u, 0ull);

    uint64_t actor = m_ld64(m, x19_32 + 0x48u);
    if (actor != 0ull) {
        c->x[0] = actor;
        c->x[1] = x19 + 0x2e0ull;
        t35_call_hle(c, hle_game_015abc60, 0x015abc60ull, 0x0107d36cull);

        uint64_t x20 = m_ld64(m, m_ldp32(m, x19_32 + 0x48u) + 0x60u);
        if (x20 != 0ull) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xf8u);
            c->x[0] = x20;
            t35_call(c, vfn, 0x0107d388ull);
            m_st8(m, x19_32 + 0x2e8u, (uint8_t)((~(uint32_t)c->x[0]) & 1u));
            m_st8(m, x19_32 + 0x2f8u, (uint8_t)((m_ld32(m, (uint32_t)x20 + 0x8f8u) >> 9) & 1u));
        }
    }

    m_st64(m, f32 + 0x08u, frame + 0x18ull);
    m_st64(m, f32 + 0x10u, x19 + 0x2e0ull);
    c->x[0] = x19 + 0x2a8ull;
    c->x[1] = frame + 0x08ull;
    t35_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x0107d3b8ull);
    c->x[0] = x19 + 0x2a8ull;
    t35_call_hle(c, hle_game_02650550, 0x02650550ull, 0x0107d3c0ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x015abc60 (114 insns): XLink actor state + position export
ACNH_HOT void hle_game_015abc60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    if (x19 == 0ull) {
        return;
    }
    uint32_t x20_32 = (uint32_t)x20;
    uint32_t x19_32 = (uint32_t)x19;

    // Exact inline of 5-insn 0x01029ac0
    uint32_t p70 = m_ldp32(m, x20_32 + 0x70u);
    uint32_t blk = (p70 != 0u) ? (p70 + 0x278u) : 0u;
    uint32_t w21 = m_ld32(m, blk + 8u);
    if (w21 != 7u && m_ld32(m, blk + 0xcu) == 0u) {
        w21 = m_ld32(m, blk + 0x10u);
    }

    if (w21 <= 10u) {
        uint32_t out_st;
        switch (w21) {
        case 0u:  out_st = 1u; break;
        case 1u:  out_st = 2u; break;
        case 2u:  out_st = 3u; break;
        case 10u: out_st = 9u; break;
        case 6u: {
            out_st = 3u;
            uint64_t cur_node = m_ld64(m, x20_32 + 0xb0u);
            uint64_t end_node = x20 + 0xa8ull;
            if (cur_node != end_node) {
                int64_t  off24 = (int64_t)(int32_t)m_ld32(m, x20_32 + 0xbcu);
                uint64_t stop  = (uint64_t)((int64_t)end_node - off24);
                uint64_t x21   = (uint64_t)((int64_t)cur_node - off24);
                for (;;) {
                    t35_init_rtti_guard(c, 0x042e4e50u, 0x042d7410u, 0x042e4e58u,
                                        0x015abd70ull, 0x015abd80ull);
                    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x10u);
                    c->x[0] = x21;
                    c->x[1] = m_ld64(m, 0x042e4e58u);
                    t35_call(c, vfn, 0x015abd48ull);
                    if (x21 != 0ull && ((uint32_t)c->x[0] & 1u) != 0u) {
                        if ((m_ld8(m, (uint32_t)x21 + 0x300u) & 8u) != 0u) {
                            out_st = 6u;
                        }
                        break;
                    }
                    uint64_t nxt = m_ld64(m, (uint32_t)((int64_t)x21 + off24) + 8u);
                    x21 = (uint64_t)((int64_t)nxt - off24);
                    if (x21 == stop) {
                        break;
                    }
                }
            }
            break;
        }
        default: // 3, 4, 5, 7, 8, 9
            out_st = w21;
            break;
        }
        m_st32(m, x19_32 + 0x1cu, out_st);
    }

    uint64_t comp68 = m_ld64(m, x20_32 + 0x68u);
    uint64_t vf68   = m_ld64(m, m_ldp32(m, (uint32_t)comp68) + 0xf8u);
    c->x[0] = comp68;
    t35_call(c, vf68, 0x015abe04ull);
    m_st64(m, x19_32 + 0x10u, c->x[0]);

    c->x[30] = saved_lr;
}

// 0x0107ed60 (143 insns): XLink FtrObject P3 update
ACNH_HOT void hle_game_0107ed60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t x21      = m_ld64(m, x19_32 + 0x48u);
    uint32_t x21_32   = (uint32_t)x21;
    uint64_t frame    = saved_sp - 0x120ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    t35_copy_item8(m, f32 + 0xc8u, x21_32 + 0x288u);

    c->x[0] = frame + 0xb0ull;
    c->x[1] = frame + 0xc8ull;
    t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x0107ed98ull);

    c->x[0] = frame + 0xc8ull;
    t35_call(c, 0x01f58a90ull, 0x0107eda0ull);
    uint16_t item_id = (uint16_t)c->x[0];

    uint64_t ss_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_s = m_ld64(m, 0x042d0660u);
    m_st64(m, f32 + 0x70u, m_ld64(m, 0x042d3278u) + 0x10ull);
    m_st64(m, f32 + 0x78u, ss_vtbl);
    m_st64(m, f32 + 0x80u, empty_s);
    m_st64(m, f32 + 0x88u, ss_vtbl);
    m_st64(m, f32 + 0x90u, empty_s);
    m_st64(m, f32 + 0x98u, 0ull);
    m_st16(m, f32 + 0xa0u, item_id);
    m_st64(m, f32 + 0xa8u, m_ld64(m, x21_32 + 0x60u));

    m_st16(m, f32 + 0x18u, 0x100u);
    m_st64(m, f32 + 0x20u, frame + 0x70ull);
    m_st64(m, f32 + 0x28u, ss_vtbl);
    m_st64(m, f32 + 0x30u, empty_s);
    m_st64(m, f32 + 0x38u, ss_vtbl);
    m_st64(m, f32 + 0x40u, empty_s);
    m_st64(m, f32 + 0x48u, ss_vtbl);
    m_st64(m, f32 + 0x50u, empty_s);
    m_st64(m, f32 + 0x58u, ss_vtbl);
    m_st64(m, f32 + 0x60u, empty_s);
    m_st64(m, f32 + 0x68u, 0ull);

    if (m_ld8(m, x19_32 + 0x3b0u) != 0u) {
        m_st64(m, f32 + 0xd0u, ss_vtbl);
        m_st64(m, f32 + 0xd8u, m_ld64(m, x19_32 + 0x360u));
    } else {
        c->x[8] = frame + 0xd0ull;
        c->x[1] = frame + 0xb0ull;
        t35_call_hle(c, hle_game_0107ebb0, 0x0107ebb0ull, 0x0107ee18ull);
    }
    m_st64(m, f32 + 0x40u, m_ld64(m, f32 + 0xd8u)); // inline 0x029904f0 #1

    int use_cf50 = 0;
    c->x[0] = frame + 0xb0ull;
    t35_call(c, 0x01aa9410ull, 0x0107ee34ull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        use_cf50 = 1;
    } else {
        c->x[0] = frame + 0xb0ull;
        t35_call(c, 0x01aa9b20ull, 0x0107ee40ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            use_cf50 = 1;
        } else {
            c->x[0] = frame + 0xb0ull;
            c->x[1] = 0x2bull;
            t35_call(c, 0x01aa8890ull, 0x0107ee50ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                use_cf50 = 1;
            }
        }
    }

    uint64_t str8;
    if (use_cf50) {
        c->x[8] = frame + 0xd0ull;
        c->x[0] = frame + 0xb0ull;
        t35_call(c, 0x01a9cf50ull, 0x0107ee60ull);
        t35_call_ss_term(c, frame + 0xd0ull, 0x0107ee70ull);
        str8 = m_ld64(m, f32 + 0xd8u);
    } else {
        t35_call_ss_term(c, 0x0434a390ull, 0x0107ef94ull);
        str8 = m_ld64(m, 0x0434a398u);
    }
    m_st64(m, f32 + 0x50u, str8);          // inline 0x029904f0 #2
    m_st64(m, f32 + 0x60u, 0x0399baebull); // inline 0x029904f0 #3 ("FtrObject")
    m_st64(m, f32 + 0xd0u, frame + 0x18ull);
    m_st64(m, f32 + 0xd8u, 0ull);

    uint32_t comp68 = m_ldp32(m, x21_32 + 0x68u);
    uint32_t r0 = m_ld32(m, comp68 + 0x2b0u);
    uint32_t r1 = m_ld32(m, comp68 + 0x2b4u);
    uint32_t r2 = m_ld32(m, comp68 + 0x2b8u);
    float    s3 = m_ldf32(m, 0x039d63ccu);
    m_st64(m,  x21_32 + 0x998u, frame + 0xc8ull);
    m_stf32(m, x21_32 + 0x9c8u, (float)r0 * s3);
    m_stf32(m, x21_32 + 0x9ccu, (float)r1 * s3);
    m_stf32(m, x21_32 + 0x9d0u, (float)r2 * s3);

    uint64_t x20 = m_ld64(m, x21_32 + 0x60u);
    if (x20 != 0ull) {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xf8u);
        c->x[0] = x20;
        t35_call(c, vfn, 0x0107ef10ull);
        uint32_t w0 = (uint32_t)c->x[0];
        m_st8(m, x21_32 + 0x978u, (uint8_t)((~w0) & 1u));
        m_st8(m, x21_32 + 0x988u, (uint8_t)((m_ld32(m, (uint32_t)x20 + 0x8f8u) >> 9) & 1u));
        if ((w0 & 1u) == 0u && (m_ld8(m, x21_32 + 0x9f4u) & 2u) != 0u) {
            m_st8(m, x21_32 + 0x978u, 0u);
        }
    }

    m_st64(m, f32 + 0xd8u, x21 + 0x970ull);
    c->x[0] = x19 + 0x2a8ull;
    c->x[1] = frame + 0xd0ull;
    t35_call_hle(c, hle_game_026500d0, 0x026500d0ull, 0x0107ef4cull);
    c->x[0] = x19 + 0x2a8ull;
    t35_call_hle(c, hle_game_02650550, 0x02650550ull, 0x0107ef54ull);

    m_st64(m, x21_32 + 0x9a8u, m_ld64(m, m_ldp32(m, 0x042d07a8u) + 8u));

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x0107ebb0 (86 insns): XLink FtrObject sound-group name lookup (indirect x8 return)
ACNH_HOT void hle_game_0107ebb0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[8];
    uint32_t x19_32   = (uint32_t)x19;
    uint64_t frame    = saved_sp - 0x50ull;
    c->sp = frame;

    c->x[0] = x20;
    t35_call(c, 0x01ab2a70ull, 0x0107ebd0ull);
    int is_sub = (((uint32_t)c->x[0] & 1u) != 0u);
    uint64_t param = x20;
    if (is_sub) {
        c->x[8] = frame + 0x20ull;
        c->x[0] = x20;
        t35_call(c, 0x01ab2cc0ull, 0x0107ebe0ull);
        c->x[0] = frame + 0x08ull;
        c->x[1] = frame + 0x20ull;
        t35_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x0107ebecull);
        param = frame + 0x08ull;
    }

    c->x[0] = param;
    t35_call(c, 0x01aab2c0ull, is_sub ? 0x0107ebf4ull : 0x0107ec3cull);
    uint32_t kind = (uint32_t)c->x[0];
    if (kind == 1u) {
        uint64_t tmp = is_sub ? (frame + 0x20ull) : (frame + 0x08ull);
        c->x[8] = tmp;
        c->x[0] = param;
        t35_call(c, 0x01a9cf50ull, is_sub ? 0x0107ec1cull : 0x0107ec64ull);
        t35_call_ss_term(c, tmp, is_sub ? 0x0107ec2cull : 0x0107ec74ull);
        m_st64(m, x19_32,      m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, x19_32 + 8u, m_ld64(m, (uint32_t)tmp + 8u));
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    if (kind == 2u) {
        c->x[0] = param;
        t35_call_hle(c, hle_game_01a9f670, 0x01a9f670ull, is_sub ? 0x0107ecccull : 0x0107ecf0ull);
        c->x[0] = (uint64_t)(uint32_t)c->x[0];
        c->x[8] = x19;
        if (is_sub) {
            t35_call(c, 0x01a9c8d0ull, 0x0107ecd8ull);
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
        } else {
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            t35_tailcall(c, 0x01a9c8d0ull);
        }
        return;
    }

    m_st64(m, x19_32,      m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, x19_32 + 8u, m_ld64(m, m_ldp32(m, 0x042d07a8u) + 8u));
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Shared Camera P2 sorted hash-table binary search helper (used by 0x01112840 & 0x01115ab0)
static uint64_t t35_cam_bsearch_table(Cpu *c, uint32_t cam,
                                      uint32_t ss_off, uint32_t cnt_off, uint32_t arr_off,
                                      uint64_t term_lr, uint64_t hash_lr) {
    const uint8_t *m = c->mem;
    t35_call_ss_term(c, (uint64_t)(cam + ss_off), term_lr);
    c->x[0] = m_ld64(m, cam + ss_off + 8u);
    c->x[1] = 0ull;
    t35_call_hle(c, hle_game_01001bf0, 0x01001bf0ull, hash_lr);
    uint32_t h   = (uint32_t)c->x[0];
    uint32_t cnt = m_ld32(m, cam + cnt_off);
    if (cnt == 0u) {
        return 0ull;
    }
    int32_t  hi  = (int32_t)(cnt - 1u);
    uint32_t arr = m_ldp32(m, cam + arr_off);
    if (hi < 1) {
        uint32_t elem = m_ldp32(m, arr);
        return (m_ld32(m, elem + 0x18u) == h) ? m_ld64(m, elem) : 0ull;
    }
    int32_t lo = 0;
    for (;;) {
        int32_t  sum  = hi + lo;
        int32_t  mid  = (sum < 0 ? (sum + 1) : sum) >> 1;
        uint32_t elem = m_ldp32(m, arr + (uint32_t)((int64_t)mid * 8));
        uint32_t key  = m_ld32(m, elem + 0x18u);
        if (key == h) {
            return (mid >= 0) ? m_ld64(m, elem) : 0ull;
        }
        if (key < h) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
        if (lo >= hi) {
            break;
        }
    }
    uint32_t elem = m_ldp32(m, arr + (uint32_t)((int64_t)lo * 8));
    if (m_ld32(m, elem + 0x18u) != h || lo < 0) {
        return 0ull;
    }
    return m_ld64(m, elem);
}

// 0x01112840 (379 insns): Camera P2 transition/blend setup
ACNH_HOT void hle_game_01112840(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t x19_32   = (uint32_t)x19;
    uint32_t w21      = (uint32_t)c->x[1];
    uint32_t w20      = (uint32_t)c->x[2];
    uint64_t frame    = saved_sp - 0xa0ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    c->x[0] = x19;
    c->x[1] = (uint64_t)m_ld32(m, x19_32 + 0x1d1dcu);
    t35_call(c, 0x01112e30ull, 0x01112888ull);
    uint32_t w23      = v_get_u32(c, 0);
    V128     saved_v8 = c->v[1];
    V128     saved_v9 = c->v[2];

    m_st32(m, x19_32 + 0x1d1dcu, w21);
    m_st32(m, x19_32 + 0x1d1e4u, w20);

    uint64_t p20 = 0ull;
    if (w21 == 0x39u) {
        p20 = t35_cam_bsearch_table(c, x19_32, 0x1d108u, 0x1d020u, 0x1d028u,
                                    0x011128c8ull, 0x011128dcull);
    }
    if (p20 == 0ull) {
        int64_t idx = (int64_t)(int32_t)w21;
        if (m_ld32(m, x19_32 + 0x540u) > (uint32_t)idx) {
            p20 = m_ld64(m, m_ldp32(m, x19_32 + 0x548u) + (uint32_t)(idx << 3));
        }
    }

    uint32_t w24 = m_ld32(m, x19_32 + 0x1d1e4u);
    uint64_t p21 = 0ull;
    if (w24 == 0x26u) {
        p21 = t35_cam_bsearch_table(c, x19_32, 0x1d140u, 0x1d060u, 0x1d068u,
                                    0x011129ecull, 0x01112a00ull);
    }
    if (p21 == 0ull) {
        int64_t idx = (int64_t)(int32_t)w24;
        if (m_ld32(m, x19_32 + 0x14ac8u) > (uint32_t)idx) {
            p21 = m_ld64(m, m_ldp32(m, x19_32 + 0x14ad0u) + (uint32_t)(idx << 3));
        }
    }

    c->x[0] = frame;
    c->x[1] = p20;
    t35_call_hle(c, hle_game_01110320, 0x01110320ull, 0x01112ae4ull);

    uint64_t p21_f8 = p21 + 0xf8ull;
    uint64_t vfn    = m_ld64(m, m_ldp32(m, (uint32_t)p21_f8) + 0xf0u);
    c->x[0] = p21_f8;
    t35_call(c, vfn, 0x01112af4ull);
    uint32_t v0 = m_ld32(m, (uint32_t)c->x[0]);
    m_st32(m, x19_32 + 0x1d338u, 0u);
    m_st32(m, x19_32 + 0x1d33cu, v0);

    memcpy(m + x19_32 + 0x1d2b8u, m + x19_32 + 0x1d278u, 0x40u);
    memcpy(m + x19_32 + 0x1d2f8u, m + f32,               0x40u);

    uint64_t pos01 = m_ld64(m, x19_32 + 0x2a8u);
    uint32_t pos2  = m_ld32(m, x19_32 + 0x2b0u);
    m_st64(m, x19_32 + 0x1d23cu, pos01);
    m_st32(m, x19_32 + 0x1d244u, pos2);
    m_st64(m, f32,               pos01);
    m_st32(m, f32 + 8u,          pos2);

    uint32_t n0 = m_ld32(m, x19_32 + 0x1d26cu);
    uint32_t n1 = m_ld32(m, x19_32 + 0x1d270u);
    uint32_t n2 = m_ld32(m, x19_32 + 0x1d274u);
    if ((n0 & 0x7fffffffu) <= 0x7f800000u &&
        (n1 & 0x7fffffffu) <= 0x7f800000u &&
        (n2 & 0x7fffffffu) <= 0x7f800000u) {
        w23 = n0;
        v_set_u32_zero_hi(c, 1, n1);
        v_set_u32_zero_hi(c, 2, n2);
        m_st64(m, x19_32 + 0x1d26cu, 0x7fc000007fc00000ull);
        m_st32(m, x19_32 + 0x1d274u, 0x7fc00000u);
    } else {
        c->v[1] = saved_v8;
        c->v[2] = saved_v9;
    }
    v_set_u32_zero_hi(c, 0, w23);
    c->x[0] = x19;
    c->x[1] = frame;
    t35_call(c, 0x01113350ull, 0x01112dfcull);

    m_st32(m, x19_32 + 0x1d350u, 2u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 0x01115ab0 (287 insns): Camera P2 follow-target damping & yaw-aligned smoothing
ACNH_HOT void hle_game_01115ab0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x21      = c->x[2];
    uint32_t w23      = (uint32_t)c->x[3];
    uint32_t w22      = (uint32_t)c->x[4];
    uint32_t x19_32   = (uint32_t)x19;
    uint32_t x20_32   = (uint32_t)x20;
    uint32_t x21_32   = (uint32_t)x21;
    uint64_t frame    = saved_sp - 0xf0ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    uint32_t w24 = m_ld32(m, x19_32 + 0x1d1dcu);
    uint64_t p1  = 0ull;
    if (w24 == 0x39u) {
        p1 = t35_cam_bsearch_table(c, x19_32, 0x1d108u, 0x1d020u, 0x1d028u,
                                   0x01115b14ull, 0x01115b28ull);
    }
    if (p1 == 0ull) {
        int64_t idx = (int64_t)(int32_t)w24;
        if (m_ld32(m, x19_32 + 0x540u) > (uint32_t)idx) {
            p1 = m_ld64(m, m_ldp32(m, x19_32 + 0x548u) + (uint32_t)(idx << 3));
        }
    }

    c->x[0] = frame + 0x40ull;
    c->x[1] = p1;
    t35_call_hle(c, hle_game_01110320, 0x01110320ull, 0x01115bf8ull);

    uint64_t obj1 = x19 + 0x1de38ull;
    uint64_t vf1  = m_ld64(m, m_ldp32(m, (uint32_t)obj1));
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vf1 != 0x01132530ull, 0))
#endif
    {
        c->x[0] = obj1;
        c->x[1] = frame + 0x40ull;
        c->x[2] = x19 + 0x1d354ull;
        t35_call(c, vf1, 0x01115c24ull);
    }

    uint64_t obj2 = x19 + 0x1de58ull;
    uint64_t vf2  = m_ld64(m, m_ldp32(m, (uint32_t)obj2));
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vf2 != 0x01132190ull, 0))
#endif
    {
        c->x[0] = obj2;
        c->x[1] = frame + 0x40ull;
        c->x[2] = (uint64_t)m_ld32(m, x19_32 + 0x1d1f4u);
        t35_call(c, vf2, 0x01115c4cull);
    }

    uint32_t w25 = (m_ld32(m, x21_32 + 0xc0u) == m_ld32(m, x21_32 + 0xc4u)) ? 1u : 0u;
    memcpy(m + f32, m + f32 + 0x40u, 0x40u);

    uint64_t flags3 = (uint64_t)(w23 & 1u) | ((uint64_t)(w22 & 1u) << 8) | ((uint64_t)w25 << 16);
    c->x[0] = x19;
    c->x[1] = x21;
    c->x[2] = frame;
    c->x[3] = flags3;
    t35_call_hle(c, hle_game_01115f30, 0x01115f30ull, 0x01115cbcull);

    float s11 = v_get_f32(c, 0);
    float s8  = v_get_f32(c, 1);
    float s10 = v_get_f32(c, 2);
    float s9  = v_get_f32(c, 3);

    m_stf32(m, x20_32,      m_ldf32(m, x20_32)      + m_ldf32(m, x21_32 + 0x90u));
    m_stf32(m, x20_32 + 4u, m_ldf32(m, x20_32 + 4u) + m_ldf32(m, x21_32 + 0x94u));
    m_stf32(m, x20_32 + 8u, m_ldf32(m, x20_32 + 8u) + m_ldf32(m, x21_32 + 0x98u));

    uint64_t obj3 = x19 + 0x1de18ull;
    uint64_t vf3  = m_ld64(m, m_ldp32(m, (uint32_t)obj3));
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vf3 != 0x01132510ull, 0))
#endif
    {
        c->x[0] = obj3;
        c->x[1] = x20;
        c->x[2] = x21 + 0x90ull;
        t35_call(c, vf3, 0x01115d18ull);
    }

    if ((w22 & 1u) != 0u) {
        if (!(s11 < 1.0f)) {
            m_st32(m, x19_32 + 0x2a8u, m_ld32(m, x20_32));
            m_st32(m, x19_32 + 0x2acu, m_ld32(m, x20_32 + 4u));
            m_st32(m, x19_32 + 0x2b0u, m_ld32(m, x20_32 + 8u));
            m_st8(m,  x19_32 + 0x1de90u, 0u);
        } else {
            if (m_ld8(m, x19_32 + 0x1de90u) != 0u) {
                float a0 = m_ldf32(m, x19_32 + 0x1d354u);
                float a1 = m_ldf32(m, x19_32 + 0x1d358u);
                float a2 = m_ldf32(m, x19_32 + 0x1d35cu);
                float a3 = m_ldf32(m, x19_32 + 0x1d36cu);
                float a4 = m_ldf32(m, x19_32 + 0x1d370u);
                float a5 = m_ldf32(m, x19_32 + 0x1d374u);
                if (!(a0 > m_ldf32(m, x19_32 + 0x1d360u)) &&
                    !(a1 > m_ldf32(m, x19_32 + 0x1d364u)) &&
                    !(a2 > m_ldf32(m, x19_32 + 0x1d368u)) &&
                    !(a3 > m_ldf32(m, x19_32 + 0x1d378u)) &&
                    !(a4 > m_ldf32(m, x19_32 + 0x1d37cu)) &&
                    !(a5 > m_ldf32(m, x19_32 + 0x1d380u))) {
                    m_stf32(m, x19_32 + 0x1d23cu, (a0 - a3) + m_ldf32(m, x19_32 + 0x1d23cu));
                    m_stf32(m, x19_32 + 0x1d240u, (a1 - a4) + m_ldf32(m, x19_32 + 0x1d240u));
                    m_stf32(m, x19_32 + 0x1d244u, (a2 - a5) + m_ldf32(m, x19_32 + 0x1d244u));
                }
            }

            // Exact inline of 20-insn sin/cos lookup 0x0101c8f0
            uint32_t ang  = m_ld32(m, x21_32 + 0x84u);
            uint32_t idx  = (ang >> 20) & 0xff0u;
            float    frac = (float)(ang & 0xffffffu) * m_ldf32(m, 0x039d5c7cu);
            uint32_t tbl  = m_ldp32(m, 0x042d1428u) + idx;
            float    sinv = m_ldf32(m, tbl)      + (m_ldf32(m, tbl + 4u)  * frac);
            float    cosv = m_ldf32(m, tbl + 8u) + (frac * m_ldf32(m, tbl + 12u));

            float px   = m_ldf32(m, x20_32);
            float py   = m_ldf32(m, x20_32 + 4u);
            float pz   = m_ldf32(m, x20_32 + 8u);
            float bx   = m_ldf32(m, x19_32 + 0x1d23cu);
            float by   = m_ldf32(m, x19_32 + 0x1d240u);
            float bz   = m_ldf32(m, x19_32 + 0x1d244u);
            float dx   = px - bx;
            float dz   = pz - bz;
            float s7   = ((cosv * dx) + 0.0f) - (dz * sinv);
            float nsin = t35_fneg_s(sinv);
            float dy   = py - by;
            float proj_x = cosv * s7;
            float out_y  = by + (s10 * dy);
            float rem_x  = dx - proj_x;
            float proj_z = s7 * nsin;
            float out_x  = (bx + (s8 * proj_x)) + (s9 * rem_x);
            float rem_z  = dz - proj_z;
            float out_z  = (bz + (s8 * proj_z)) + (s9 * rem_z);
            m_stf32(m, x19_32 + 0x2acu, out_y);
            m_stf32(m, x19_32 + 0x2a8u, out_x);
            m_stf32(m, x19_32 + 0x2b0u, out_z);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave M G3: Camera P2 Native HLEs (2 PCs):
//   - 0x01110320 (120 insns): CameraParam::extractSnapshot
//   - 0x01115f30 (262 insns): Camera::evalParamBlend
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t t35_fcvtzu_u32(float f) {
    if (isnan(f) || f <= 0.0f) return 0u;
    if (f >= 4294967296.0f) return 0xffffffffu;
    return (uint32_t)f;
}

// Wave Q17: 0x0101c8a0 (19 insns): Angle32::lerp(w0, w1, s0)
ACNH_HOT void hle_game_0101c8a0(Cpu *c) {
    uint32_t w0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    if (w0 == w1) {
        c->x[0] = (uint64_t)w0;
        return;
    }
    float    s0   = v_get_f32(c, 0);
    bool     hs   = (w1 >= w0); // subs w9, w1, w0 -> C=1 (HS) iff w1 >= w0
    uint32_t dist = hs ? (w1 - w0) : (w0 - w1);
    int32_t  w9   = hs ? 1 : -1;
    int32_t  w10  = hs ? -1 : 1;
    bool     hi   = (dist > 0x80000000u);
    uint32_t arc  = hi ? (uint32_t)(0u - dist) : dist;
    uint32_t step = t35_fcvtzu_u32((float)arc * s0);
    int32_t  sgn  = hi ? w10 : w9;
    if (sgn <= 0) {
        step = (uint32_t)(0u - step);
    }
    c->x[0] = (uint64_t)(uint32_t)(step + w0);
}

// Wave Q17: 0x01116550 (124 insns): CameraParam::lerp(out=x0, a=x1, b=x2, weights=x3)
ACNH_HOT void hle_game_01116550(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t x21      = (uint32_t)c->x[1];
    uint32_t x20      = (uint32_t)c->x[2];
    uint32_t x22      = (uint32_t)c->x[3];

    static const uint32_t k_ang_off[3] = { 0u, 4u, 8u };
    static const uint32_t k_w_off[3]   = { 4u, 8u, 0xcu };
    static const uint64_t k_ang_lr[3]  = { 0x01116580ull, 0x01116594ull, 0x011165a8ull };
    for (int i = 0; i < 3; i++) {
        v_setf32_zero_hi(c, 0, m_ldf32(m, x22 + k_w_off[i]));
        c->x[0] = (uint64_t)m_ld32(m, x21 + k_ang_off[i]);
        c->x[1] = (uint64_t)m_ld32(m, x20 + k_ang_off[i]);
        t35_call_hle(c, hle_game_0101c8a0, 0x0101c8a0ull, k_ang_lr[i]);
        m_st32(m, x19 + k_ang_off[i], (uint32_t)c->x[0]);
    }

    static const uint32_t k_f_off[6]  = { 0xcu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u };
    static const uint32_t k_fw_off[6] = { 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u, 0x00u };
    for (int i = 0; i < 6; i++) {
        float w = m_ldf32(m, x22 + k_fw_off[i]);
        float omw = 1.0f - w;
        float r = (omw * m_ldf32(m, x21 + k_f_off[i])) + (w * m_ldf32(m, x20 + k_f_off[i]));
        m_stf32(m, x19 + k_f_off[i], r);
    }

    {
        float w   = m_ldf32(m, x22 + 0x24u);
        float omw = 1.0f - w;
        m_stf32(m, x19 + 0x24u, (omw * m_ldf32(m, x21 + 0x24u)) + (w * m_ldf32(m, x20 + 0x24u)));
        m_stf32(m, x19 + 0x28u, (omw * m_ldf32(m, x21 + 0x28u)) + (w * m_ldf32(m, x20 + 0x28u)));
        m_stf32(m, x19 + 0x2cu, (omw * m_ldf32(m, x21 + 0x2cu)) + (w * m_ldf32(m, x20 + 0x2cu)));
    }
    {
        float w   = m_ldf32(m, x22 + 0x28u);
        float omw = 1.0f - w;
        m_stf32(m, x19 + 0x30u, (omw * m_ldf32(m, x21 + 0x30u)) + (w * m_ldf32(m, x20 + 0x30u)));
        m_stf32(m, x19 + 0x34u, (omw * m_ldf32(m, x21 + 0x34u)) + (w * m_ldf32(m, x20 + 0x34u)));
    }
    {
        float w   = m_ldf32(m, x22 + 0x2cu);
        float omw = 1.0f - w;
        m_stf32(m, x19 + 0x38u, (omw * m_ldf32(m, x21 + 0x38u)) + (w * m_ldf32(m, x20 + 0x38u)));
        m_stf32(m, x19 + 0x3cu, (omw * m_ldf32(m, x21 + 0x3cu)) + (w * m_ldf32(m, x20 + 0x3cu)));
    }

    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE uint32_t t35_fcvtzs_x_to_u32(float f) {
    uint32_t bits = f32_to_u32(f);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return 0u; // NaN -> 0
    if (f >= 9223372036854775808.0f) return 0xffffffffu;
    if (f <= -9223372036854775808.0f) return 0u;
    return (uint32_t)(int64_t)f;
}

ACNH_ALWAYS_INLINE uint32_t t35_cam_param_f0(Cpu *c, uint32_t obj, uint64_t ret_lr) {
    uint8_t *m   = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, obj) + 0xf0u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Verified pure 2-insn `add x0, x0, #0x28; ret` agl::utl::Parameter::ptr() implementations!
    if (vfn == 0x01037b70ull || vfn == 0x01128d10ull || vfn == 0x0112edc0ull ||
        vfn == 0x01050230ull || vfn == 0x01067e60ull || vfn == 0x022b5040ull ||
        vfn == 0x02dbe940ull) {
        return obj + 0x28u;
    }
    if (vfn == 0x01126fd0ull) {
        return obj + 0x30u;
    }
#endif
    c->x[0] = (uint64_t)obj;
    t35_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// 0x01110320 (120 insns): CameraParam::extractSnapshot(out_64b, param_obj)
ACNH_HOT void hle_game_01110320(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t x20      = (uint32_t)c->x[1];

    float s8 = m_ldf32(m, 0x039d6388u); // 11930465.0f (2^32 / 360)

    uint32_t p0 = t35_cam_param_f0(c, x20 + 0x180u, 0x01110354ull);
    uint32_t w1 = t35_fcvtzs_x_to_u32(m_ldf32(m, p0 + 0u) * s8);
    uint32_t p1 = t35_cam_param_f0(c, x20 + 0x180u, 0x01110378ull);
    uint32_t w2 = t35_fcvtzs_x_to_u32(m_ldf32(m, p1 + 4u) * s8);
    uint32_t p2 = t35_cam_param_f0(c, x20 + 0x180u, 0x01110394ull);
    uint32_t w3 = t35_fcvtzs_x_to_u32(m_ldf32(m, p2 + 8u) * s8);
    // Inlined 0x0101ce20(x19, w1, w2, w3): stp w1, w2, [x19]; str w3, [x19, #8]
    m_st32(m, x19 + 0x00u, w1);
    m_st32(m, x19 + 0x04u, w2);
    m_st32(m, x19 + 0x08u, w3);

    uint32_t pc = t35_cam_param_f0(c, x20 + 0xc0u, 0x011103c0ull);
    m_st32(m, x19 + 0x0cu, m_ld32(m, pc));

    uint32_t pb0 = t35_cam_param_f0(c, x20 + 0x1b8u, 0x011103dcull);
    uint32_t v22 = m_ld32(m, pb0 + 0u);
    uint32_t pb1 = t35_cam_param_f0(c, x20 + 0x1b8u, 0x011103f0ull);
    uint32_t v23 = m_ld32(m, pb1 + 4u);
    uint32_t pb2 = t35_cam_param_f0(c, x20 + 0x1b8u, 0x01110404ull);
    uint32_t v24 = m_ld32(m, pb2 + 8u);
    m_st32(m, x19 + 0x10u, v22);
    m_st32(m, x19 + 0x14u, v23);
    m_st32(m, x19 + 0x18u, v24);

    uint32_t pf0 = t35_cam_param_f0(c, x20 + 0xf0u, 0x01110420ull);
    m_st32(m, x19 + 0x1cu, m_ld32(m, pf0));

    // NOTE: 0x01110428 uses pre-index `ldr x8, [x20, #0x90]!` -> base shifts by +0x90!
    uint32_t x20b = x20 + 0x90u;
    m_st32(m, x19 + 0x20u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x000u, 0x01110438ull)));
    m_st32(m, x19 + 0x24u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x258u, 0x01110450ull)));
    m_st32(m, x19 + 0x28u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x288u, 0x01110468ull)));
    m_st32(m, x19 + 0x2cu, m_ld32(m, t35_cam_param_f0(c, x20b + 0x2b8u, 0x01110480ull)));
    m_st32(m, x19 + 0x30u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x380u, 0x01110498ull)));
    m_st32(m, x19 + 0x34u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x3b0u, 0x011104b0ull)));
    m_st32(m, x19 + 0x38u, m_ld32(m, t35_cam_param_f0(c, x20b + 0x440u, 0x011104c8ull)));
    m_st32(m, x19 + 0x3cu, m_ld32(m, t35_cam_param_f0(c, x20b + 0x470u, 0x011104e0ull)));

    c->x[30] = saved_lr;
}

static uint64_t t35_cam_get_tbl_01122330(Cpu *c, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, m_ldp32(m, 0x042d61a8u));
    if (__builtin_expect(p != 0ull, 1)) return p;
    t35_call(c, 0x01122330ull, ret_lr);
    return c->x[0];
}

static uint64_t t35_cam_get_tbl_01124340(Cpu *c, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, m_ldp32(m, 0x042d62a8u));
    if (__builtin_expect(p != 0ull, 1)) return p;
    t35_call(c, 0x01124340ull, ret_lr);
    return c->x[0];
}

// 0x01115f30 (262 insns): Camera::evalParamBlend(cam, state, param_64b, flags3) -> (s0,s1,s2,s3)
ACNH_HOT void hle_game_01115f30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x21      = (uint32_t)c->x[0];
    uint32_t x19      = (uint32_t)c->x[1];
    uint32_t x20      = (uint32_t)c->x[2];
    uint32_t w22      = (uint32_t)c->x[3];
    uint32_t sp       = (uint32_t)(saved_sp - 0xf0ull);
    c->sp             = (uint64_t)sp;

    uint32_t mode_va = x21 + 0x1d1e4u;
    int32_t  w26_m   = (int32_t)m_ld32(m, mode_va);

    bool use_blend = false;
    if ((w22 & 0x10000u) == 0u) {
        uint32_t mtbl = m_ldp32(m, 0x042d5ce0u);
        uint16_t mask = m_ld16(m, (uint32_t)((int64_t)mtbl + ((int64_t)w26_m << 1)));
        if (mask != 0u) use_blend = true;
    }

    if (use_blend) {
        uint32_t x25 = x21 + 0x14ac8u;
        memcpy(m + x19 + 0x80u, m + x20, 0x40u);

        int32_t w8 = (int32_t)m_ld32(m, x19 + 0xc4u);
        float s9;
        if (w8 < 1) {
            s9 = 1.0f;
        } else if ((w22 & 0x100u) != 0u) {
            int32_t w9 = (int32_t)m_ld32(m, x19 + 0xc0u);
            if (w9 < w8) {
                w9 += 1;
                m_st32(m, x19 + 0xc0u, (uint32_t)w9);
            }
            s9 = (float)w9 / (float)w8;
        } else {
            int32_t w9 = (int32_t)m_ld32(m, x19 + 0xc0u);
            s9 = (float)w9 / (float)w8;
        }

        int32_t  idx_cur = (int32_t)m_ld32(m, mode_va);
        uint32_t x0_ent  = 0u;
        if (m_ld32(m, x25) > (uint32_t)idx_cur) {
            x0_ent = m_ldp32(m, m_ldp32(m, x25 + 8u) + (uint32_t)((int64_t)idx_cur << 3));
        }
        uint32_t crv_p = t35_cam_param_f0(c, x0_ent + 0x30u, 0x011162bcull);
        uint64_t fn10  = m_ld64(m, m_ldp32(m, crv_p) + 0x10u);
        c->x[0] = (uint64_t)crv_p;
        v_setf32_zero_hi(c, 0, s9);
        t35_call(c, fn10, 0x011162ccull);
        float s8 = v_get_f32(c, 0);

        uint8_t  term = m_ld8(m, m_ldp32(m, 0x042d0660u));
        uint32_t mtbl = m_ldp32(m, 0x042d5ce0u);
        for (uint32_t w26 = 0u; w26 < 0xcu; w26++) {
            m_st32(m, sp + 0x44u, w26);
            (void)t35_cam_get_tbl_01124340(c, 0x011162fcull);
            uint32_t w23  = m_ld32(m, sp + 0x44u);
            uint16_t mask = m_ld16(m, (uint32_t)((int64_t)mtbl + ((int64_t)w26_m << 1)));
            float    val  = s8;
            if ((mask & (1u << (w23 & 31u))) != 0u) {
                int32_t  cur_m = (int32_t)m_ld32(m, mode_va);
                uint64_t s_m   = 0x039d4e28ull;
                if ((uint32_t)cur_m <= 0x26u) {
                    uint64_t tbl22 = t35_cam_get_tbl_01122330(c, 0x01116338ull);
                    s_m = m_ld64(m, (uint32_t)tbl22 + (uint32_t)((int64_t)cur_m << 3));
                    w23 = m_ld32(m, sp + 0x44u);
                }
                uint64_t s_f = 0x039d4e28ull;
                if (w23 <= 0xbu) {
                    uint64_t tbl24 = t35_cam_get_tbl_01124340(c, 0x01116350ull);
                    s_f = m_ld64(m, (uint32_t)tbl24 + (uint32_t)((int64_t)(int32_t)w23 << 3));
                }
                c->x[0] = (uint64_t)(sp + 8u);
                c->x[1] = 0x039b4f2dull;
                c->x[2] = s_m;
                c->x[3] = s_f;
                t35_call(c, 0x01047360ull, 0x01116368ull);

                int32_t found = -1;
                for (uint32_t w21_i = 0u; w21_i < 0x27u; w21_i++) {
                    uint64_t tbl22 = t35_cam_get_tbl_01122330(c, 0x0111637cull);
                    uint32_t cand  = m_ldp32(m, (uint32_t)tbl22 + (w21_i << 3));
                    uint64_t v18   = m_ld64(m, m_ldp32(m, sp + 8u) + 0x18u);
                    c->x[0] = (uint64_t)(sp + 8u);
                    t35_call(c, v18, 0x01116390ull);
                    uint32_t sbuf = m_ldp32(m, sp + 0x10u);
                    bool eq = (cand == sbuf);
                    if (!eq) {
                        for (uint32_t k = 0u; k <= 0x80000u; k++) {
                            uint8_t c1 = m_ld8(m, cand + k);
                            uint8_t c2 = m_ld8(m, sbuf + k);
                            if (c1 != c2) break;
                            if (c1 == term) { eq = true; break; }
                        }
                    }
                    if (eq) {
                        found = (int32_t)w21_i;
                        break;
                    }
                }
                if (found >= 0) {
                    uint32_t e_va = 0u;
                    if (m_ld32(m, x25) > (uint32_t)found) {
                        e_va = m_ldp32(m, m_ldp32(m, x25 + 8u) + (uint32_t)((int64_t)found << 3));
                    }
                    uint32_t cp2  = t35_cam_param_f0(c, e_va + 0x30u, 0x0111644cull);
                    uint64_t f10b = m_ld64(m, m_ldp32(m, cp2) + 0x10u);
                    c->x[0] = (uint64_t)cp2;
                    v_setf32_zero_hi(c, 0, s9);
                    t35_call(c, f10b, 0x0111645cull);
                    val = v_get_f32(c, 0);
                }
            }
            m_stf32(m, sp + 0x48u + (uint32_t)((int64_t)(int32_t)w23 << 2), val);
        }

        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0x40u);
        c->x[2] = (uint64_t)(x19 + 0x80u);
        c->x[3] = (uint64_t)(sp + 0x48u);
        t35_call_hle(c, hle_game_01116550, 0x01116550ull, 0x0111648cull);

        v_setf32_zero_hi(c, 0, s8);
        v_set_u32_zero_hi(c, 1, m_ld32(m, sp + 0x5cu));
        v_set_u32_zero_hi(c, 2, m_ld32(m, sp + 0x60u));
        v_set_u32_zero_hi(c, 3, m_ld32(m, sp + 0x64u));
    } else if ((w22 & 1u) != 0u) {
        memcpy(m + x19 + 0x80u, m + x20, 0x40u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(x19 + 0x40u);
        c->x[2] = (uint64_t)(x19 + 0x80u);
        v_setf32_zero_hi(c, 0, 1.0f);
        t35_call(c, 0x0101ccd0ull, 0x011161a4ull);

        // Exact 0-ULP IEEE FP blend at t=0.0f matching 0x011161a4..0x01116260
        float z = 0.0f;
        float a4c = m_ldf32(m, x19 + 0x4cu), a50 = m_ldf32(m, x19 + 0x50u);
        float b8c = m_ldf32(m, x19 + 0x8cu), b90 = m_ldf32(m, x19 + 0x90u);
        float a54 = m_ldf32(m, x19 + 0x54u), a58 = m_ldf32(m, x19 + 0x58u);
        float b94 = m_ldf32(m, x19 + 0x94u), b98 = m_ldf32(m, x19 + 0x98u);
        float a5c = m_ldf32(m, x19 + 0x5cu), a60 = m_ldf32(m, x19 + 0x60u);
        float b9c = m_ldf32(m, x19 + 0x9cu), ba0 = m_ldf32(m, x19 + 0xa0u);
        float a64 = m_ldf32(m, x19 + 0x64u), a68 = m_ldf32(m, x19 + 0x68u);
        float ba4 = m_ldf32(m, x19 + 0xa4u), ba8 = m_ldf32(m, x19 + 0xa8u);
        float a6c = m_ldf32(m, x19 + 0x6cu), a70 = m_ldf32(m, x19 + 0x70u);
        float bac = m_ldf32(m, x19 + 0xacu), bb0 = m_ldf32(m, x19 + 0xb0u);
        float a74 = m_ldf32(m, x19 + 0x74u), a78 = m_ldf32(m, x19 + 0x78u);
        float bb4 = m_ldf32(m, x19 + 0xb4u), bb8 = m_ldf32(m, x19 + 0xb8u);
        float a7c = m_ldf32(m, x19 + 0x7cu), bbc = m_ldf32(m, x19 + 0xbcu);

        m_stf32(m, x19 + 0x0cu, (a4c * z) + b8c);
        m_stf32(m, x19 + 0x10u, a50 + (b90 - a50));
        m_stf32(m, x19 + 0x14u, a54 + (b94 - a54));
        m_stf32(m, x19 + 0x18u, a58 + (b98 - a58));
        m_stf32(m, x19 + 0x1cu, (a5c * z) + b9c);
        m_stf32(m, x19 + 0x20u, (a60 * z) + ba0);
        m_stf32(m, x19 + 0x24u, (a64 * z) + ba4);
        m_stf32(m, x19 + 0x28u, (a68 * z) + ba8);
        m_stf32(m, x19 + 0x2cu, (a6c * z) + bac);
        m_stf32(m, x19 + 0x30u, (a70 * z) + bb0);
        m_stf32(m, x19 + 0x34u, (a74 * z) + bb4);
        m_stf32(m, x19 + 0x38u, (a78 * z) + bb8);
        m_stf32(m, x19 + 0x3cu, (a7c * z) + bbc);

        v_setf32_zero_hi(c, 0, 1.0f);
        v_setf32_zero_hi(c, 1, 1.0f);
        v_setf32_zero_hi(c, 2, 1.0f);
        v_setf32_zero_hi(c, 3, 1.0f);
    } else {
        uint64_t x0_ent = 0ull;
        if (w26_m == 0x26) {
            x0_ent = t35_cam_bsearch_table(c, x21, 0x1d140u, 0x1d060u, 0x1d068u,
                                           0x01116058ull, 0x0111606cull);
        }
        if (x0_ent == 0ull) {
            int64_t idx = (int64_t)w26_m;
            if (m_ld32(m, x21 + 0x14ac8u) > (uint32_t)idx) {
                x0_ent = m_ld64(m, m_ldp32(m, x21 + 0x14ad0u) + (uint32_t)(idx << 3));
            }
        }
        uint32_t p_crv = t35_cam_param_f0(c, (uint32_t)x0_ent + 0x30u, 0x01116500ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        c->x[2] = (uint64_t)p_crv;
        c->x[3] = (uint64_t)((w22 >> 8) & 1u);
        t35_call(c, 0x011168c0ull, 0x01116514ull);
        uint32_t rbits = le_ld32(c->v[0].b);
        v_set_u32_zero_hi(c, 0, rbits);
        v_set_u32_zero_hi(c, 1, rbits);
        v_set_u32_zero_hi(c, 2, rbits);
        v_set_u32_zero_hi(c, 3, rbits);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Table & Registration
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t35_human_p23_table[] = {
    // Batch 1: ModelCallback COLD wrappers (12 PCs)
    { 0x01040f00u, hle_game_01040f00, "game_01040f00_ModelCb_LookAt_wrap" },
    { 0x01048580u, hle_game_01048580, "game_01048580_ModelCb_SpringEye_wrap" },
    { 0x018047d0u, hle_game_018047d0, "game_018047d0_ModelCb_HumanHead" },
    { 0x02ab6b50u, hle_game_02ab6b50, "game_02ab6b50_ModelUnit_setBoneSRT" },
    { 0x02f29d90u, hle_game_02f29d90, "game_02f29d90_ASBlackboard_getInt" },
    { 0x02f48500u, hle_game_02f48500, "game_02f48500_LookAt_dtorWrap" },
    { 0x02f485d0u, hle_game_02f485d0, "game_02f485d0_LookAt_singleThunk" },
    { 0x02f485e0u, hle_game_02f485e0, "game_02f485e0_LookAt_calcCore" },
    { 0x02f48880u, hle_game_02f48880, "game_02f48880_LookAt_calcBlend" },
    { 0x02f4e4f0u, hle_game_02f4e4f0, "game_02f4e4f0_SpringBone_dispatch" },
    { 0x02f55e20u, hle_game_02f55e20, "game_02f55e20_EyeDir_updateHyst" },
    { 0x02f55f40u, hle_game_02f55f40, "game_02f55f40_EyeDir_getEnum" },
    // Batch 2: HumanModel P2 COLD bombs & leaves (25 PCs)
    { 0x01046dc0u, hle_game_01046dc0, "game_01046dc0_ModelComp_setAnimBlend" },
    { 0x01046f20u, hle_game_01046f20, "game_01046f20_ModelComp_hasAnim" },
    { 0x01047040u, hle_game_01047040, "game_01047040_ModelComp_queryEvA" },
    { 0x01047060u, hle_game_01047060, "game_01047060_ModelComp_queryEvB" },
    { 0x017599f0u, hle_game_017599f0, "game_017599f0_ModelComp_setBoneVis" },
    { 0x017d1030u, hle_game_017d1030, "game_017d1030_HumanModel_calcP2_equip" },
    { 0x017d3620u, hle_game_017d3620, "game_017d3620_HumanModel_getItemAnim" },
    { 0x017d36d0u, hle_game_017d36d0, "game_017d36d0_HumanModel_calcP2_stop" },
    { 0x017d4000u, hle_game_017d4000, "game_017d4000_HumanModel_getEquipAct" },
    { 0x017e30f0u, hle_game_017e30f0, "game_017e30f0_HumanModel_getItemTbl" },
    { 0x018055b0u, hle_game_018055b0, "game_018055b0_HumanModel_playDefAnim" },
    { 0x01805630u, hle_game_01805630, "game_01805630_HumanModel_playIfNot" },
    { 0x01805fc0u, hle_game_01805fc0, "game_01805fc0_HumanModel_playIfExist" },
    { 0x01806040u, hle_game_01806040, "game_01806040_HumanModel_playStop" },
    { 0x01a9c290u, hle_game_01a9c290, "game_01a9c290_ItemParam_ctorLookup" },
    { 0x01a9dba0u, hle_game_01a9dba0, "game_01a9dba0_ItemParam_getBool4273" },
    { 0x01a9e240u, hle_game_01a9e240, "game_01a9e240_ItemParam_hasFlag8" },
    { 0x01a9e2b0u, hle_game_01a9e2b0, "game_01a9e2b0_ItemParam_hasFlag9" },
    { 0x01a9e320u, hle_game_01a9e320, "game_01a9e320_ItemParam_hasFlag10" },
    { 0x01a9f140u, hle_game_01a9f140, "game_01a9f140_ItemParam_isEquipType8" },
    { 0x01f58d00u, hle_game_01f58d00, "game_01f58d00_Item_isValid" },
    { 0x02f29820u, hle_game_02f29820, "game_02f29820_ASBlackboard_getStr" },
    { 0x02f29b60u, hle_game_02f29b60, "game_02f29b60_ASBlackboard_getBool" },
    { 0x02f29c70u, hle_game_02f29c70, "game_02f29c70_ASBlackboard_getStr2" },
    { 0x02f29fb0u, hle_game_02f29fb0, "game_02f29fb0_ASBlackboard_getVec3P" },
    // Batch 3: HumanBase / HumanModel P3 bombs (23 PCs)
    { 0x0101ace0u, hle_game_0101ace0, "game_0101ace0_GroundInfo_ctor" },
    { 0x0101ae40u, hle_game_0101ae40, "game_0101ae40_GroundInfo_copyAssign" },
    { 0x0101aec0u, hle_game_0101aec0, "game_0101aec0_GroundInfo_clear" },
    { 0x0101c780u, hle_game_0101c780, "game_0101c780_Angle_fromXZDiff" },
    { 0x0101ce00u, hle_game_0101ce00, "game_0101ce00_Vec3_setFromPtrs" },
    { 0x01044be0u, hle_game_01044be0, "game_01044be0_ModelComp_updateTempFlags" },
    { 0x011573e0u, hle_game_011573e0, "game_011573e0_FieldGroundMgr_queryHeight" },
    { 0x011a9970u, hle_game_011a9970, "game_011a9970_ToolActorMgr_reqToolEff" },
    { 0x017c95d0u, hle_game_017c95d0, "game_017c95d0_Camera_getYawAngle" },
    { 0x017cf3f0u, hle_game_017cf3f0, "game_017cf3f0_HumanModelComp_calcBodyPitch" },
    { 0x017d42a0u, hle_game_017d42a0, "game_017d42a0_HumanModelComp_setScaleClamp" },
    { 0x017d7200u, hle_game_017d7200, "game_017d7200_HumanModelComp_getAttachBody" },
    { 0x017d8e10u, hle_game_017d8e10, "game_017d8e10_HumanModelComp_updEquipXform" },
    { 0x018051e0u, hle_game_018051e0, "game_018051e0_Vec3_stepLerp" },
    { 0x01aae7f0u, hle_game_01aae7f0, "game_01aae7f0_ItemParam_isToolCatMask" },
    { 0x01da4210u, hle_game_01da4210, "game_01da4210_Player_getIdxRef" },
    { 0x01da7b20u, hle_game_01da7b20, "game_01da7b20_Player_publishSnapshot" },
    { 0x01dacd40u, hle_game_01dacd40, "game_01dacd40_Player_getEffectivePos" },
    { 0x01e8b600u, hle_game_01e8b600, "game_01e8b600_PlayerSnap_mapStateEnum" },
    { 0x01e8bcb0u, hle_game_01e8bcb0, "game_01e8bcb0_PlayerSnapMgr_commit" },
    { 0x026629f0u, hle_game_026629f0, "game_026629f0_ASController_calcFootIkBlend" },
    { 0x02ab6e20u, hle_game_02ab6e20, "game_02ab6e20_ModelUnit_getBoneParent" },
    { 0x02f00280u, hle_game_02f00280, "game_02f00280_Vec3_angleRadians" },
    // Batch 4: NPC P2/P3 & Player P2 (10 PCs)
    { 0x014be250u, hle_game_014be250, "game_014be250_TaskQueue_allocSlot" },
    { 0x017c05d0u, hle_game_017c05d0, "game_017c05d0_Player_probeRing8" },
    { 0x017cc9e0u, hle_game_017cc9e0, "game_017cc9e0_Player_syncActorBody" },
    { 0x017efd40u, hle_game_017efd40, "game_017efd40_Npc_enqueueTaskSlot" },
    { 0x01bec4b0u, hle_game_01bec4b0, "game_01bec4b0_Npc_calcP3_state" },
    { 0x01bec630u, hle_game_01bec630, "game_01bec630_Npc_calcP2_wrap" },
    { 0x01c5f350u, hle_game_01c5f350, "game_01c5f350_Npc_stepVec3Lerp" },
    { 0x01c65080u, hle_game_01c65080, "game_01c65080_Npc_flagCheckTail" },
    { 0x01c8ccd0u, hle_game_01c8ccd0, "game_01c8ccd0_NpcState_dispatch" },
    { 0x01c8e1a0u, hle_game_01c8e1a0, "game_01c8e1a0_NpcState_pushCopy" },
    // Batch 5: FishSwim / PutItem P3 / Critter P2 (9 PCs)
    { 0x01598cb0u, hle_game_01598cb0, "game_01598cb0_ModelCb_FishSwim" },
    { 0x015fce60u, hle_game_015fce60, "game_015fce60_PutItem_calcP3_wrap" },
    { 0x015fcf10u, hle_game_015fcf10, "game_015fcf10_PutItem_syncVisFlags" },
    { 0x0160b100u, hle_game_0160b100, "game_0160b100_PutItemModel_calcP3" },
    { 0x0164ea20u, hle_game_0164ea20, "game_0164ea20_PutItem_childBoneMtx" },
    { 0x018db900u, hle_game_018db900, "game_018db900_Critter_checkReact" },
    { 0x018dba80u, hle_game_018dba80, "game_018dba80_Critter_calcP2_wrap" },
    { 0x02f588e0u, hle_game_02f588e0, "game_02f588e0_PhiveBone_postSync" },
    { 0x02f58c60u, hle_game_02f58c60, "game_02f58c60_PhiveBone_preSync" },
    // Batch 6: XLink P3 & Camera P2 (7 PCs)
    { 0x010716b0u, hle_game_010716b0, "game_010716b0_XLink_skipGate" },
    { 0x0107d2a0u, hle_game_0107d2a0, "game_0107d2a0_XLink_fishObjP3" },
    { 0x0107ebb0u, hle_game_0107ebb0, "game_0107ebb0_XLink_ftrSoundName" },
    { 0x0107ed60u, hle_game_0107ed60, "game_0107ed60_XLink_ftrObjP3" },
    { 0x01112840u, hle_game_01112840, "game_01112840_Camera_setupBlend" },
    { 0x01115ab0u, hle_game_01115ab0, "game_01115ab0_Camera_calcFollow" },
    { 0x015abc60u, hle_game_015abc60, "game_015abc60_XLink_exportState" },
    // Wave Q17: Camera P2 angle & param lerp HLEs (2 PCs)
    { 0x0101c8a0u, hle_game_0101c8a0, "game_0101c8a0_Angle32_lerp" },
    { 0x01116550u, hle_game_01116550, "game_01116550_CameraParam_lerp" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_M)
    // Wave M G3: Camera P2 native HLEs (2 PCs)
    { 0x01110320u, hle_game_01110320, "game_01110320_CameraParam_snapshot" },
    { 0x01115f30u, hle_game_01115f30, "game_01115f30_Camera_evalParamBlend" },
#endif
};

const uint32_t g_game_hot_hle_t35_human_p23_count =
    (uint32_t)(sizeof(g_game_hot_hle_t35_human_p23_table) /
               sizeof(g_game_hot_hle_t35_human_p23_table[0]));

const GameHotHleEntry *game_hot_hle_t35_human_p23_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t35_human_p23_count;
    }
    return g_game_hot_hle_t35_human_p23_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t35_human_p23_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t35_human_p23_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t35_human_p23_table[i].guest_pc,
                     g_game_hot_hle_t35_human_p23_table[i].fn,
                     g_game_hot_hle_t35_human_p23_table[i].name);
    }
}
#endif
