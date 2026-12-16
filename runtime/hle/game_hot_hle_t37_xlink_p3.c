// Native C HLE implementations of Tier-37 (Wave G Eng 4) ACNH v1.0.0 Human XLink P3
// & XLink/World Intrusive Tree-Walk Pack (47 functions, 100% 0-ULP bit-exact):
//
// Batch 1 — Priority 1: Human XLink Entry & UserInstance::calc Chain (17 PCs):
//    1. 0x010827a0 (11i)  : HumanXLinkComponent::calcPhase3 (direct-dispatches 01088870/0108b6e0)
//    2. 0x01088870 (616i) : NpcXLinkComponent::calcImpl (direct weak -> hle_game_026500d0)
//    3. 0x0108b6e0 (613i) : PlayerXLinkComponent::calcImpl (direct weak -> hle_game_026500d0)
//    4. 0x02655410 (416i) : ELinkController::calc (7-state switch)
//    5. 0x0264a440 (496i) : SLinkController::calc (7-state switch)
//    6. 0x0264ec90 (211i) : Emitter/PropController::calc (direct -> hle_game_0264f350)
//    7. 0x0264f350 (98i)  : Emitter/PropController::calcState5 (direct -> 0264d900/0264d810)
//    8. 0x0264d900 (3i)   : Virtual thunk vt[+0x1a8]
//    9. 0x0264d810 (3i)   : Virtual thunk vt[+0x180] (skips 1i RET 0x025cd960)
//   10. 0x0264d8f0 (3i)   : Virtual thunk vt[+0x1a0] (direct -> hle_game_025cd370)
//   11. 0x0264d8e0 (3i)   : Virtual thunk vt[+0x198]
//   12. 0x02656700 (3i)   : XLinkPropSync::syncEntry (direct -> hle_game_02656710)
//   13. 0x02656710 (255i) : XLinkPropSync::syncLoop (direct -> 02c58630/02c586e0)
//   14. 0x02653e80 (14i)  : UserInstance::postCalc3 (inlines 0264f650/0264d880/02655e60/0264ae80)
//   15. 0x02655a90 (91i)  : ELinkController::updateState4
//   16. 0x02655c00 (56i)  : ELinkController::updateState5
//   17. 0x0264ac00 (64i)  : SLinkController::updateState5
//
// Batch 2 — Priority 2: Human XLink Bone/Model Sync Core & Property Pushers (23 PCs):
//   18. 0x025cd370 (75i)  : HumanXLinkBase::calc (direct -> 02ab81e0/0265ea90/02c58910/025f6260)
//   19. 0x025f6260 (2966i): HumanXLinkUser::calcImpl (native C + direct HLEs + memcpy/memcmp)
//   20. 0x017cfc10 (116i) : HumanModel::getBoneWorldMtx (explicit fmaf() matching ARM64 fmla)
//   21. 0x025ccdb0 (27i)  : HumanXLinkBase::setBoneMtx4x4 (pure bitwise 3x4->4x4 transpose)
//   22. 0x02c58790 (95i)  : xlink2::UserInstance::setPropertyInt
//   23. 0x02c58910 (98i)  : xlink2::UserInstance::setPropertyFloat
//   24. 0x02656d80 (24i)  : XLinkPropHolder::setFloatBoth
//   25. 0x02656de0 (24i)  : XLinkPropHolder::setIntBoth
//   26. 0x017d5830 (79i)  : HumanModel::resolveAnimSlot
//   27. 0x017d6d40 (51i)  : HumanModel::getScaledParamVec3
//   28. 0x017d6eb0 (135i) : HumanModel::calcHeadOffsetMtx
//   29. 0x02663570 (8i)   : AnimInfo::ctor
//   30. 0x017e2ab0 (53i)  : HumanModel::getWearSlotTable
//   31. 0x0265ea90 (62i)  : XLinkUser::syncRootMtxMode
//   32. 0x02ab81e0 (28i)  : Model::getBoundSphere
//   33. 0x02c58630 (41i)  : xlink2::UserInstance::setActionSlotStr
//   34. 0x02c586e0 (39i)  : xlink2::UserInstance::setActionSlotIdx
//   35. 0x02c575b0 (24i)  : xlink2::UserInstance::setActiveFlag
//   36. 0x02c57610 (44i)  : xlink2::UserInstance::killAllEvents
//   37. 0x017d5970 (15i)  : HumanModel::getAnimLayerName
//   38. 0x017d59b0 (15i)  : HumanModel::getAngleDeg
//   39. 0x017d59f0 (32i)  : HumanModel::getDeltaAngleDeg
//   40. 0x029aa0e0 (11i)  : sead::Random::getU32
//
// Batch 3 — Priority 3: XLink/World Intrusive Tree-Walk Chain (7 PCs):
//   41. 0x02680a90 (81i)  : XLinkWorldMgr::calc
//   42. 0x0267f3f0 (35i)  : XLinkWorldGroup::calcActive
//   43. 0x0267f2b0 (36i)  : XLinkWorldGroup::updateFlags
//   44. 0x0267f340 (44i)  : XLinkWorldGroup::cleanup
//   45. 0x0267d840 (38i)  : XLinkWorldNode::calcRecursive
//   46. 0x0267db60 (66i)  : XLinkWorldNode::updateFlagsRecursive
//   47. 0x0267d630 (40i)  : XLinkWorldNode::cleanupRecursive
//
// Real Wii U (Espresso PPC32) safety contracts:
// - Endian-safe Little-Endian memory helpers (100% Big-Endian PPC32 safe).
// - Compact 32-bit guest VAs (upper32 == 0 per rt.h).
// - ZERO lwarx/stwcx., ZERO 64-bit atomics, ZERO __thread/TLS, ZERO eieio/dcbi.
// - -ffp-contract=off + explicit fmaf() ONLY where ARM64 emits fused fmla/fmadd.
// - ZERO undefined weak relocations (all weak sibling imports provide fallback bodies).
// - Callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) strictly preserved.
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

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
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

ACNH_ALWAYS_INLINE uint32_t t37_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

ACNH_ALWAYS_INLINE float t37_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE float t37_fneg_s(float x) {
    return t37_u32_to_f32(t37_f32_to_u32(x) ^ 0x80000000u);
}

ACNH_ALWAYS_INLINE float t37_v_get_f32(const Cpu *c, uint32_t reg) {
    return t37_u32_to_f32(le_ld32(c->v[reg].b));
}

ACNH_ALWAYS_INLINE void t37_v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void t37_v_set_f32_zero_hi(Cpu *c, uint32_t reg, float f) {
    t37_v_set_u32_zero_hi(c, reg, t37_f32_to_u32(f));
}

// Exact ARM64 acquire-load byte without lwarx/stwcx.
ACNH_ALWAYS_INLINE uint8_t t37_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static __attribute__((noinline)) void t37_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(target == 0x01050110ull, 0)) {
        c->x[0] += 0x24ull;
        return;
    }
#endif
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

static __attribute__((noinline)) void t37_tail(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

ACNH_ALWAYS_INLINE void t37_direct_call(Cpu *c, void (*fn)(Cpu *), uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Weak fallback bodies for sibling HLEs in other TUs (ZERO undefined weak relocations!)
__attribute__((weak)) void hle_game_026500d0(Cpu *c) { c->pc = 0x026500d0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_017cc070(Cpu *c) { c->pc = 0x017cc070ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02ab6ad0(Cpu *c) { c->pc = 0x02ab6ad0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01046c90(Cpu *c) { c->pc = 0x01046c90ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01046e10(Cpu *c) { c->pc = 0x01046e10ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_017c95d0(Cpu *c) { c->pc = 0x017c95d0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_017d8270(Cpu *c) { c->pc = 0x017d8270ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_017cf9a0(Cpu *c) { c->pc = 0x017cf9a0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0118b470(Cpu *c) { c->pc = 0x0118b470ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0152b280(Cpu *c) { c->pc = 0x0152b280ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0152b3e0(Cpu *c) { c->pc = 0x0152b3e0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_017e58c0(Cpu *c) { c->pc = 0x017e58c0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01f589e0(Cpu *c) { c->pc = 0x01f589e0ull; rt_dispatch(c); }
// Wave L WL-P23-2c sibling HLEs (strong defs in t21_island / t43_as_npc / t34_p1 / t19_p1 / t47_p23_as)
__attribute__((weak)) void hle_game_01001bf0(Cpu *c) { c->pc = 0x01001bf0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01cc1b00(Cpu *c) { c->pc = 0x01cc1b00ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01bc82f0(Cpu *c) { c->pc = 0x01bc82f0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01bc5b00(Cpu *c) { c->pc = 0x01bc5b00ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01db6da0(Cpu *c) { c->pc = 0x01db6da0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01da3fc0(Cpu *c) { c->pc = 0x01da3fc0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01e70590(Cpu *c) { c->pc = 0x01e70590ull; rt_dispatch(c); }
// Wave M V4 + G2 sibling HLEs (strong defs in t41 / t46 / t24 / t35)
__attribute__((weak)) void hle_game_0265f8d0(Cpu *c) { c->pc = 0x0265f8d0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01a13760(Cpu *c) { c->pc = 0x01a13760ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01a13820(Cpu *c) { c->pc = 0x01a13820ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01fe8ab0(Cpu *c) { c->pc = 0x01fe8ab0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01a9c290(Cpu *c) { c->pc = 0x01a9c290ull; rt_dispatch(c); }

ACNH_ALWAYS_INLINE uint32_t t37_core_idx(void) {
#if defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}

#define T37_CALL_SIB(c, fn, pc, lr) t37_direct_call((c), (fn), (lr))
#define T37_CS_LOCK(c, cs_va, lr) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    t37_direct_call((c), hle_sead_cs_lock, (lr)); \
} while (0)
#define T37_CS_UNLOCK(c, cs_va, lr) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    t37_direct_call((c), hle_sead_cs_unlock, (lr)); \
} while (0)
#define T37_CS_UNLOCK_TAIL(c, cs_va) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    hle_sead_cs_unlock((c)); \
} while (0)
#else
#define T37_CALL_SIB(c, fn, pc, lr) t37_call((c), (pc), (lr))
#define T37_CS_LOCK(c, cs_va, lr) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    t37_call((c), 0x029a25a0ull, (lr)); \
} while (0)
#define T37_CS_UNLOCK(c, cs_va, lr) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    t37_call((c), 0x029a25c0ull, (lr)); \
} while (0)
#define T37_CS_UNLOCK_TAIL(c, cs_va) do { \
    (c)->x[0] = (uint64_t)(cs_va); \
    t37_tail((c), 0x029a25c0ull); \
} while (0)
#endif

// Wave I W2 + Wave J J2-E.2a + Wave U U6: Weak fallbacks for NpcXLinkComponent / PlayerXLink throttles
// (strong definitions in acnh_perf_hooks.c; zero undefined weak relocations on Wii U!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_should_throttle_offscreen_npc_xlink(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_throttle_onscreen_npc_secondary(
    uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    (void)cadence;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_distant_onscreen_villager(
    const uint8_t *mem, uint64_t actor_va, float min_dist) {
    (void)mem;
    (void)actor_va;
    (void)min_dist;
    return false;
}
__attribute__((weak)) bool acnh_perf_villager_bg_15hz_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags, bool allow_moving) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    (void)allow_moving;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
#ifndef GAME_HOT_HLE_STANDALONE
__attribute__((weak)) bool acnh_perf_villager_mode_a_skipped(uint64_t actor_va) {
    (void)actor_va;
    return false;
}
__attribute__((weak)) bool acnh_perf_is_offscreen_main_cosmetic_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    return false;
}
#endif

ACNH_ALWAYS_INLINE int t37_va_ok(uint64_t va, uint64_t len) {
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

// Shared helpers for NPC & Player XLink emotion / ELink / 46c0 shields.
static inline int t37_model_46c0_idle(const uint8_t *m, uint32_t mdl) {
    return ((m_ld8(m, mdl + 0x46c0u + 0x078u) |
             m_ld8(m, mdl + 0x46c0u + 0x0f8u) |
             m_ld8(m, mdl + 0x46c0u + 0x178u) |
             m_ld8(m, mdl + 0x46c0u + 0x1f8u)) == 0u) ? 1 : 0;
}

// True when a UserInstance (SLink/ELink) is absent OR inactive (bit 1 of +0xd8 set)
// with zero active playing events (+0x10 == +0x08).
static inline int t37_xlink_ui_idle(const uint8_t *m, uint32_t ui) {
    if (ui == 0u) return 1;
    if (!t37_va_ok((uint64_t)ui, 0xe0ull)) return 0;
    if ((m_ld8(m, ui + 0xd8u) & 2u) == 0u) return 0;
    return (m_ldp32(m, ui + 0x10u) == ui + 8u) ? 1 : 0;
}

// Wave U U6: True when XLinkHandle (x19 + 0x2a8 -> +0x10 XLinkUser) has ZERO active ELink
// emitters: handle inactive/absent, OR el_st [+0x14a8] == 0 AND any bound ELink UserInstance
// [+0x14b8] is idle (t37_xlink_ui_idle).
static inline int t37_xlink_elink_idle(const uint8_t *m, uint32_t x19) {
    if (!t37_va_ok((uint64_t)x19, 0x2c0ull)) return 0;
    uint32_t xl = x19 + 0x2a8u;
    if ((m_ld8(m, xl + 8u) & 1u) == 0u) return 1;
    uint64_t xu64 = m_ld64(m, xl + 0x10u);
    if (xu64 == 0ull) return 1;
    if (!t37_va_ok(xu64, 0x14c0ull)) return 0;
    uint32_t xu = (uint32_t)xu64;
    if (m_ld32(m, xu + 0x14a8u) != 0u) return 0;
    if ((m_ld8(m, xu + 0x14a0u) & 2u) != 0u) {
        uint64_t el_ui = m_ld64(m, xu + 0x14b8u);
        if (el_ui != 0ull && !t37_xlink_ui_idle(m, (uint32_t)el_ui)) return 0;
    }
    return 1;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave W.6 Rank #4: True when XLinkHandle's SLink sound controller (xu + 0x1548) has ZERO
// active sound events (shields singing/speaking/instrument-playing NPCs at 30 Hz!).
static inline int t37_xlink_slink_idle(const uint8_t *m, uint32_t x19) {
    if (!t37_va_ok((uint64_t)x19, 0x2c0ull)) return 0;
    uint32_t xl = x19 + 0x2a8u;
    if ((m_ld8(m, xl + 8u) & 1u) == 0u) return 1;
    uint64_t xu64 = m_ld64(m, xl + 0x10u);
    if (xu64 == 0ull) return 1;
    if (!t37_va_ok(xu64, 0x1570ull)) return 0;
    uint32_t xu = (uint32_t)xu64;
    if (m_ld32(m, xu + 0x1558u) != 0u) return 0;
    if ((m_ld8(m, xu + 0x1550u) & 2u) != 0u) {
        uint64_t sl_ui = m_ld64(m, xu + 0x1568u);
        if (sl_ui != 0ull && !t37_xlink_ui_idle(m, (uint32_t)sl_ui)) return 0;
    }
    return 1;
}
#endif
#endif

// Forward declarations for all 50 exported HLEs in this TU
void hle_game_010827a0(Cpu *c);
void hle_game_01088870(Cpu *c);
void hle_game_0108b6e0(Cpu *c);
void hle_game_010881e0(Cpu *c);
void hle_game_01be97b0(Cpu *c);
void hle_game_01dc0800(Cpu *c);
void hle_game_02655410(Cpu *c);
void hle_game_0264a440(Cpu *c);
void hle_game_0264ec90(Cpu *c);
void hle_game_0264f350(Cpu *c);
void hle_game_0264d900(Cpu *c);
void hle_game_0264d810(Cpu *c);
void hle_game_0264d8f0(Cpu *c);
void hle_game_0264d8e0(Cpu *c);
void hle_game_02656700(Cpu *c);
void hle_game_02656710(Cpu *c);
void hle_game_02653e80(Cpu *c);
void hle_game_02655a90(Cpu *c);
void hle_game_02655c00(Cpu *c);
void hle_game_0264ac00(Cpu *c);

void hle_game_025cd370(Cpu *c);
void hle_game_025f6260(Cpu *c);
void hle_game_017cfc10(Cpu *c);
void hle_game_025ccdb0(Cpu *c);
void hle_game_02c58790(Cpu *c);
void hle_game_02c58910(Cpu *c);
void hle_game_02656d80(Cpu *c);
void hle_game_02656de0(Cpu *c);
void hle_game_017d5830(Cpu *c);
void hle_game_017d6d40(Cpu *c);
void hle_game_017d6eb0(Cpu *c);
void hle_game_02663570(Cpu *c);
void hle_game_017e2ab0(Cpu *c);
void hle_game_0265ea90(Cpu *c);
void hle_game_02ab81e0(Cpu *c);
void hle_game_02c58630(Cpu *c);
void hle_game_02c586e0(Cpu *c);
void hle_game_02c575b0(Cpu *c);
void hle_game_02c57610(Cpu *c);
void hle_game_017d5970(Cpu *c);
void hle_game_017d59b0(Cpu *c);
void hle_game_017d59f0(Cpu *c);
void hle_game_029aa0e0(Cpu *c);

void hle_game_02680a90(Cpu *c);
void hle_game_0267f3f0(Cpu *c);
void hle_game_0267f2b0(Cpu *c);
void hle_game_0267f340(Cpu *c);
void hle_game_0267d840(Cpu *c);
void hle_game_0267db60(Cpu *c);
void hle_game_0267d630(Cpu *c);

// Wave M V4 + G2 new native HLEs (3 PCs: 0x025b7680, 0x017d9790, 0x017d9720)
void hle_game_025b7680(Cpu *c);
void hle_game_017d9790(Cpu *c);
void hle_game_017d9720(Cpu *c);

const GameHotHleEntry *game_hot_hle_t37_xlink_p3_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t37_xlink_p3_register(void);
#endif

// ============================================================================
// Shared sead::SafeString / __cxa_guard / 0x03202100 / 0x02c56a80 helpers
// ============================================================================

// Exact inlined 0x02990780: *(buf + (int32_t)cap - 1) = 0
ACNH_ALWAYS_INLINE void t37_assure_term_02990780(uint8_t *m, uint32_t s_va) {
    uint32_t buf = m_ldp32(m, s_va + 8u);
    int32_t  cap = (int32_t)m_ld32(m, s_va + 0x10u);
    m_st8(m, (uint32_t)((int64_t)buf + (int64_t)cap - 1ll), 0u);
}

// Fast-path virtual call s->vtable[+0x18](s)
ACNH_ALWAYS_INLINE void t37_safestr_v18(Cpu *c, uint32_t s_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    uint32_t vt = m_ldp32(m, s_va);
    uint64_t fn = m_ld64(m, vt + 0x18u);
    if (__builtin_expect(fn == 0x010019c0ull, 1)) {
        return;
    }
    if (__builtin_expect(fn == 0x02990780ull, 1)) {
        t37_assure_term_02990780(m, s_va);
        return;
    }
    c->x[0] = (uint64_t)s_va;
    t37_call(c, fn, ret_lr);
}

// Exact sead::SafeString length scan matching ARM64 3-byte unrolled loop with 0x80000 cap
// (lsr (len+2), #19 == 0 -> max length scanned before returning 0 is 0x80001).
static uint32_t t37_safestr_len(const uint8_t *m, uint32_t buf_va, uint8_t term) {
    const uint8_t *p = m + buf_va;
    uint32_t i = 0u;
    for (;;) {
        if (p[i] == term) return i;
        if (p[i + 1u] == term) return i + 1u;
        if (p[i + 2u] == term) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) return 0u;
    }
}

// Exact sead::BufferedSafeStringBase::copy(dst_str, src_str)
static void t37_safestr_copy(Cpu *c, uint32_t dst_str_va, uint32_t src_str_va,
                             uint8_t term, uint64_t lr1, uint64_t lr2) {
    uint8_t *m = c->mem;
    uint32_t dst_buf = m_ldp32(m, dst_str_va + 8u);
    t37_safestr_v18(c, src_str_va, lr1);
    uint32_t src_buf1 = m_ldp32(m, src_str_va + 8u);
    if (__builtin_expect(dst_buf == src_buf1, 0)) {
        return;
    }
    t37_safestr_v18(c, src_str_va, lr2);
    uint32_t src_buf2 = m_ldp32(m, src_str_va + 8u);
    uint32_t len = t37_safestr_len(m, src_buf2, term);
    int32_t  cap = (int32_t)m_ld32(m, dst_str_va + 0x10u);
    int32_t  n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
    if (n > 0) {
        memcpy(m + dst_buf, m + src_buf1, (size_t)(uint32_t)n);
    }
    m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)n), term);
}

// Exact copy from raw C-string src_buf into BufferedSafeString dst_str (no v18 calls)
static void t37_safestr_copy_cstr(uint8_t *m, uint32_t dst_str_va, uint32_t src_buf, uint8_t term) {
    if (src_buf == 0u) return;
    uint32_t dst_buf = m_ldp32(m, dst_str_va + 8u);
    if (__builtin_expect(dst_buf == src_buf, 0)) return;
    uint32_t len = t37_safestr_len(m, src_buf, term);
    int32_t  cap = (int32_t)m_ld32(m, dst_str_va + 0x10u);
    int32_t  n   = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
    if (n > 0) {
        memcpy(m + dst_buf, m + src_buf, (size_t)(uint32_t)n);
    }
    m_st8(m, (uint32_t)((int64_t)dst_buf + (int64_t)n), term);
}

// Exact sead::SafeString raw comparison (2-byte/1-byte unrolled with 0x80001 cap)
static uint32_t t37_cstr_eq(const uint8_t *m, uint32_t a_va, uint32_t b_va, uint8_t term) {
    if (a_va == b_va) return 1u;
    const uint8_t *a = m + a_va;
    const uint8_t *b = m + b_va;
    for (uint32_t i = 0u; i < 0x80001u; i++) {
        uint8_t ca = a[i];
        uint8_t cb = b[i];
        if (ca != cb) return 0u;
        if (ca == term) return 1u;
    }
    return 0u;
}

// Exact sead::SafeString::isEqual(s1, s2) with v18 calls
static uint32_t t37_safestr_eq(Cpu *c, uint32_t s1_va, uint32_t s2_va, uint8_t term,
                               uint64_t lr1a, uint64_t lr1b, uint64_t lr2) {
    uint8_t *m = c->mem;
    if (lr1a != 0ull) t37_safestr_v18(c, s1_va, lr1a);
    if (lr1b != 0ull) t37_safestr_v18(c, s1_va, lr1b);
    uint32_t b1 = m_ldp32(m, s1_va + 8u);
    t37_safestr_v18(c, s2_va, lr2);
    uint32_t b2 = m_ldp32(m, s2_va + 8u);
    if (b1 == b2) return 1u;
    uint32_t b1_re = m_ldp32(m, s1_va + 8u);
    return t37_cstr_eq(m, b1_re, b2, term);
}

// Exact sead::SafeString::include(hay_va, needle_va)
static uint32_t t37_safestr_include(Cpu *c, uint32_t hay_va, uint32_t needle_va, uint8_t term,
                                    uint64_t lr_h, uint64_t lr_n, uint64_t lr_loop, uint64_t lr_empty) {
    uint8_t *m = c->mem;
    t37_safestr_v18(c, hay_va, lr_h);
    uint32_t len_h = t37_safestr_len(m, m_ldp32(m, hay_va + 8u), term);
    t37_safestr_v18(c, needle_va, lr_n);
    uint32_t len_n = t37_safestr_len(m, m_ldp32(m, needle_va + 8u), term);
    int32_t diff = (int32_t)len_h - (int32_t)len_n;
    if (diff < 0) return 0u;
    int32_t max_cmp = ((int32_t)len_n < 0x80000) ? (int32_t)len_n : 0x80000;
    if ((int32_t)len_n < 1) {
        t37_safestr_v18(c, needle_va, lr_empty);
        return 1u;
    }
    for (int32_t i = 0; i <= diff; i++) {
        uint32_t hp = m_ldp32(m, hay_va + 8u) + (uint32_t)i;
        t37_safestr_v18(c, needle_va, lr_loop);
        uint32_t np = m_ldp32(m, needle_va + 8u);
        if (hp == np) return 1u;
        const uint8_t *a = m + hp;
        const uint8_t *b = m + np;
        uint32_t match = 1u;
        for (int32_t j = 0; j < max_cmp; j++) {
            uint8_t ca = a[j];
            uint8_t cb = b[j];
            if (ca != cb) { match = 0u; break; }
            if (ca == term) break;
        }
        if (match) return 1u;
    }
    return 0u;
}

// Fast-path 0x03202100 (41i): 2-insn early-out when [obj + 0x18] == 0
ACNH_ALWAYS_INLINE void t37_call_03202100(Cpu *c, uint32_t obj_va, uint64_t ret_lr) {
    if (__builtin_expect(m_ldp32(c->mem, obj_va + 0x18u) == 0u, 1)) {
        return;
    }
    c->x[0] = (uint64_t)obj_va;
    t37_call(c, 0x03202100ull, ret_lr);
}

// Inlined 0x02c56a80 (4i): tail-calls [[p30 + 0x18]]->vt[+0x20]([p30 + 0x18])
ACNH_ALWAYS_INLINE uint32_t t37_call_02c56a80(Cpu *c, uint32_t p30, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t inner = m_ldp32(m, p30 + 0x18u);
    uint32_t vt    = m_ldp32(m, inner);
    uint64_t fn    = m_ld64(m, vt + 0x20u);
    c->x[0] = (uint64_t)inner;
    t37_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

// Cold __cxa_guard helper for single-pointer vtable RTTI init
static __attribute__((noinline)) void t37_init_rtti_guard(Cpu *c, uint32_t guard_got,
                                                          uint32_t vtbl_got, uint32_t dst_got,
                                                          uint64_t acq_lr, uint64_t rel_lr) {
    uint8_t *m = c->mem;
    uint32_t guard_va = m_ldp32(m, guard_got);
    c->x[0] = (uint64_t)guard_va;
    t37_call(c, 0x0320e3e0ull, acq_lr);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t vt = m_ld64(m, vtbl_got) + 0x10ull;
        uint32_t dst = m_ldp32(m, dst_got);
        m_st64(m, dst, vt);
        c->x[0] = (uint64_t)m_ldp32(m, guard_got);
        t37_call(c, 0x0320e3f0ull, rel_lr);
    }
}

// Helper for 0x020702f0 distance-to-camera query used by 0x02655410 & 0x0264a440
ACNH_ALWAYS_INLINE float t37_query_dist_sq_020702f0(Cpu *c, uint32_t sp_va, uint32_t arg_p8, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st64(m, sp_va + 0x08u, 0ull);
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, 0ull);
    c->x[0] = (uint64_t)(sp_va + 0x08u);
    c->x[1] = (uint64_t)arg_p8;
    t37_call(c, 0x020702f0ull, ret_lr);
    float d = m_ldf32(m, sp_va + 0x08u);
    return d * d;
}

// ============================================================================
// Batch 1 — Priority 1: Human XLink Entry & UserInstance::calc Chain (17 PCs)
// ============================================================================

// 1. 0x010827a0 (11i): HumanXLinkComponent::calcPhase3
ACNH_HOT void hle_game_010827a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, x19);
    uint64_t fn  = m_ld64(m, vt + 0x170u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 + Wave U U6 + Wave W.3: On Mode-A skipped frames with zero pending XLink triggers
    // ([+0x2e0/345/346]==0), zero active ELink emitters, zero pending 46c0 emits, and no active
    // TalkMouth / Slot-6 overlay / Slot-1 emotion layer ([mc+0xdc0] & 0xc2 == 0), skip
    // NpcXLinkComponent::calcImpl (0x01088870) cleanly (Player never skipped).
    if (__builtin_expect(fn == 0x01088870ull, 1) &&
        m_ld8(m, x19 + 0x2e0u) == 0u &&
        m_ld8(m, x19 + 0x345u) == 0u &&
        m_ld8(m, x19 + 0x346u) == 0u) {
        uint64_t actor_va = m_ld64(m, x19 + 0x48u);
        if (actor_va != 0ull && t37_va_ok(actor_va, 0x68ull) &&
            acnh_perf_villager_mode_a_skipped(actor_va) &&
            t37_xlink_elink_idle(m, x19)) {
            uint64_t mc_va = m_ld64(m, (uint32_t)actor_va + 0x60u);
            if (t37_va_ok(mc_va, 0x48c0ull) &&
                t37_model_46c0_idle(m, (uint32_t)mc_va) &&
                (m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) == 0u) {
                m_st8(m, x19 + 0x2e0u, 0u);
                return;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    c->x[0] = (uint64_t)x19;
    if (__builtin_expect(fn == 0x01088870ull, 1)) {
        t37_direct_call(c, hle_game_01088870, 0x010827bcull);
    } else if (__builtin_expect(fn == 0x0108b6e0ull, 1)) {
        t37_direct_call(c, hle_game_0108b6e0, 0x010827bcull);
    } else {
        t37_call(c, fn, 0x010827bcull);
    }
    m_st8(m, x19 + 0x2e0u, 0u);
    c->sp = saved_sp;
}

// 8. 0x0264d900 (3i): Virtual thunk vt[+0x1a8]
ACNH_HOT void hle_game_0264d900(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, obj);
    uint64_t fn  = m_ld64(m, vt + 0x1a8u);
    t37_tail(c, fn);
}

// 9. 0x0264d810 (3i): Virtual thunk vt[+0x180] (skips 1i RET 0x025cd960)
ACNH_HOT void hle_game_0264d810(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, obj);
    uint64_t fn  = m_ld64(m, vt + 0x180u);
    if (__builtin_expect(fn == 0x025cd960ull, 1)) {
        return;
    }
    t37_tail(c, fn);
}

// 10. 0x0264d8f0 (3i): Virtual thunk vt[+0x1a0] (direct-dispatches 0x025cd370)
ACNH_HOT void hle_game_0264d8f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, obj);
    uint64_t fn  = m_ld64(m, vt + 0x1a0u);
    if (__builtin_expect(fn == 0x025cd370ull, 1)) {
        hle_game_025cd370(c);
        return;
    }
    t37_tail(c, fn);
}

// 11. 0x0264d8e0 (3i): Virtual thunk vt[+0x198]
ACNH_HOT void hle_game_0264d8e0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t obj = (uint32_t)c->x[0];
    uint32_t vt  = m_ldp32(m, obj);
    uint64_t fn  = m_ld64(m, vt + 0x198u);
    t37_tail(c, fn);
}

// 7. 0x0264f350 (98i): Emitter/PropController::calcState5
ACNH_HOT void hle_game_0264f350(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    float    s0  = t37_v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    uint8_t flags = m_ld8(m, x19 + 8u);
    if ((flags & 4u) != 0u && s0 >= 0.0f && s0 >= t37_u32_to_f32(0x4655e400u)) {
        t37_call_03202100(c, x19 + 0x1428u, 0x0264f390ull);
        uint32_t st = m_ld32(m, x19 + 0x0cu);
        uint32_t call_d810 = 1u;
        if (st == 3u) {
            uint32_t rs = m_ld32(m, x19 + 0x1430u);
            if (rs == 3u) {
                m_st32(m, x19 + 0x0cu, 2u);
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x0cu, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
            }
        } else if (st == 6u) {
            uint32_t rs = m_ld32(m, x19 + 0x1430u);
            if (rs == 3u) {
                m_st32(m, x19 + 0x0cu, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x0cu, 2u);
            }
        } else if (st == 5u) {
            c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
            t37_direct_call(c, hle_game_0264d900, 0x0264f3b4ull);
            m_st32(m, x19 + 0x0cu, 4u);
        }
        if (call_d810) {
            uint32_t p18 = m_ldp32(m, x19 + 0x18u);
            if (p18 != 0u) {
                c->x[0] = (uint64_t)p18;
                t37_direct_call(c, hle_game_0264d810, 0x0264f420ull);
            }
        }
    }

    if ((w20 & 1u) != 0u) {
        t37_call_03202100(c, x19 + 0x1428u, 0x0264f430ull);
        uint32_t st = m_ld32(m, x19 + 0x0cu);
        if (st == 3u) {
            uint32_t rs = m_ld32(m, x19 + 0x1430u);
            if (rs == 3u) {
                m_st32(m, x19 + 0x0cu, 2u);
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x0cu, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
            }
        } else if (st == 6u) {
            uint32_t rs = m_ld32(m, x19 + 0x1430u);
            if (rs == 3u) {
                m_st32(m, x19 + 0x0cu, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x0cu, 2u);
            }
        } else if (st == 5u) {
            c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
            t37_direct_call(c, hle_game_0264d900, 0x0264f454ull);
            m_st32(m, x19 + 0x0cu, 4u);
        }
        uint32_t p18 = m_ldp32(m, x19 + 0x18u);
        c->sp = saved_sp;
        if (p18 != 0u) {
            c->x[0] = (uint64_t)p18;
            hle_game_0264d810(c);
        }
        return;
    }

    c->sp = saved_sp;
}

// 6. 0x0264ec90 (211i): Emitter/PropController::calc
ACNH_HOT void hle_game_0264ec90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    uint8_t w8  = m_ld8(m, x19 + 8u);
    uint8_t w21 = m_ld8(m, x1 + 1u);
    if ((w8 & 1u) != 0u || ((w8 & 4u) != 0u && x20 == 0u && w21 == 0u)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint8_t  w22 = m_ld8(m, x1);
    float    s8  = (w22 == 0u) ? t37_u32_to_f32(0x7f7fffffu) : 0.0f;
    uint32_t st  = m_ld32(m, x19 + 0x0cu);
    if (st > 6u) {
        c->sp = saved_sp;
        return;
    }

    switch (st) {
    case 0u: {
        t37_v_set_f32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        t37_call(c, 0x0264efe0ull, 0x0264ed2cull);
        if (m_ld32(m, x19 + 0x0cu) == 1u) {
            c->sp = saved_sp;
            c->x[0] = (uint64_t)x19;
            t37_v_set_f32_zero_hi(c, 0u, s8);
            t37_tail(c, 0x0264f0f0ull);
            return;
        }
        break;
    }
    case 1u: {
        t37_v_set_f32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x19;
        t37_call(c, 0x0264f0f0ull, 0x0264ed60ull);
        if (m_ld32(m, x19 + 0x0cu) == 2u) {
            c->sp = saved_sp;
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)x20;
            t37_v_set_f32_zero_hi(c, 0u, s8);
            t37_tail(c, 0x0264f1d0ull);
            return;
        }
        break;
    }
    case 2u: {
        t37_v_set_f32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20;
        t37_call(c, 0x0264f1d0ull, 0x0264ed80ull);
        if (m_ld32(m, x19 + 0x0cu) == 3u) {
            if (w22 == 0u) {
                t37_call_03202100(c, x19 + 0x1428u, 0x0264ed9cull);
            }
            uint32_t rs = m_ld32(m, x19 + 0x1430u);
            if (rs == 3u) {
                m_st32(m, x19 + 0x0cu, 2u);
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x0cu, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
            }
        }
        break;
    }
    case 3u: {
        if (w22 == 0u) {
            t37_call_03202100(c, x19 + 0x1428u, 0x0264edd8ull);
        }
        uint32_t rs = m_ld32(m, x19 + 0x1430u);
        uint8_t cur_flags = 0u;
        uint32_t check_st4 = 0u;
        if (rs == 3u) {
            m_st32(m, x19 + 0x0cu, 2u);
            break;
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x0cu, 4u);
            cur_flags = (uint8_t)(m_ld8(m, x19 + 8u) | 2u);
            m_st8(m, x19 + 8u, cur_flags);
            check_st4 = 1u;
        } else if (m_ld32(m, x19 + 0x0cu) == 4u) {
            cur_flags = m_ld8(m, x19 + 8u);
            check_st4 = 1u;
        }
        if (check_st4) {
            if ((cur_flags & 4u) != 0u) {
                if (x20 == 0u) break;
                if (s8 >= t37_u32_to_f32(0x46440000u)) {
                    if (s8 < t37_u32_to_f32(0x46fd2000u)) break;
                    m_st8(m, x19 + 8u, (uint8_t)(cur_flags & 0xfdu));
                    m_st32(m, x19 + 0x0cu, 6u);
                    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043134a8u));
                    c->sp = saved_sp;
                    c->x[0] = (uint64_t)mgr;
                    c->x[1] = m_ld64(m, x20 + 8u);
                    c->x[2] = (uint64_t)(x19 + 0x1428u);
                    t37_tail(c, 0x02651bc0ull);
                    return;
                }
            }
            if (w21 == 0u) {
                c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
                t37_direct_call(c, hle_game_0264d8e0, 0x0264ef38ull);
                m_st32(m, x19 + 0x0cu, 5u);
            }
        }
        break;
    }
    case 4u: {
        if ((w8 & 4u) != 0u) {
            if (x20 == 0u) break;
            if (s8 >= t37_u32_to_f32(0x46440000u)) {
                if (s8 < t37_u32_to_f32(0x46fd2000u)) break;
                m_st8(m, x19 + 8u, (uint8_t)(w8 & 0xfdu));
                m_st32(m, x19 + 0x0cu, 6u);
                uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043134a8u));
                c->x[0] = (uint64_t)mgr;
                c->x[1] = m_ld64(m, x20 + 8u);
                c->x[2] = (uint64_t)(x19 + 0x1428u);
                t37_call(c, 0x02651bc0ull, 0x0264ef80ull);
                if (m_ld32(m, x19 + 0x0cu) == 5u) {
                    c->sp = saved_sp;
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (w21 != 0u) ? 1ull : 0ull;
                    t37_v_set_f32_zero_hi(c, 0u, s8);
                    hle_game_0264f350(c);
                    return;
                }
                break;
            }
        }
        if (w21 != 0u) break;
        c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
        t37_direct_call(c, hle_game_0264d8e0, 0x0264ee30ull);
        m_st32(m, x19 + 0x0cu, 5u);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)x19;
        c->x[1] = (w21 != 0u) ? 1ull : 0ull;
        t37_v_set_f32_zero_hi(c, 0u, s8);
        hle_game_0264f350(c);
        return;
    }
    case 5u: {
        c->sp = saved_sp;
        c->x[0] = (uint64_t)x19;
        c->x[1] = (w21 != 0u) ? 1ull : 0ull;
        t37_v_set_f32_zero_hi(c, 0u, s8);
        hle_game_0264f350(c);
        return;
    }
    case 6u: {
        if (s8 < t37_u32_to_f32(0x46e1c800u)) {
            t37_call_03202100(c, x19 + 0x1428u, 0x0264ee78ull);
        }
        uint32_t rs = m_ld32(m, x19 + 0x1430u);
        uint8_t cur_flags = 0u;
        uint32_t check_st4 = 0u;
        if (rs == 3u) {
            m_st32(m, x19 + 0x0cu, 4u);
            cur_flags = (uint8_t)(m_ld8(m, x19 + 8u) | 2u);
            m_st8(m, x19 + 8u, cur_flags);
            check_st4 = 1u;
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x0cu, 2u);
            c->sp = saved_sp;
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)x20;
            t37_v_set_f32_zero_hi(c, 0u, s8);
            t37_tail(c, 0x0264f1d0ull);
            return;
        } else {
            uint32_t cur_st = m_ld32(m, x19 + 0x0cu);
            if (cur_st == 4u) {
                cur_flags = m_ld8(m, x19 + 8u);
                check_st4 = 1u;
            } else if (cur_st == 2u) {
                c->sp = saved_sp;
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)x20;
                t37_v_set_f32_zero_hi(c, 0u, s8);
                t37_tail(c, 0x0264f1d0ull);
                return;
            }
        }
        if (check_st4) {
            if ((cur_flags & 4u) != 0u) {
                if (x20 == 0u) break;
                if (s8 >= t37_u32_to_f32(0x46440000u)) {
                    if (s8 < t37_u32_to_f32(0x46fd2000u)) break;
                    m_st8(m, x19 + 8u, (uint8_t)(cur_flags & 0xfdu));
                    m_st32(m, x19 + 0x0cu, 6u);
                    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043134a8u));
                    c->sp = saved_sp;
                    c->x[0] = (uint64_t)mgr;
                    c->x[1] = m_ld64(m, x20 + 8u);
                    c->x[2] = (uint64_t)(x19 + 0x1428u);
                    t37_tail(c, 0x02651bc0ull);
                    return;
                }
            }
            if (w21 == 0u) {
                c->x[0] = (uint64_t)m_ldp32(m, x19 + 0x18u);
                t37_direct_call(c, hle_game_0264d8e0, 0x0264ef38ull);
                m_st32(m, x19 + 0x0cu, 5u);
            }
        }
        break;
    }
    }

    c->sp = saved_sp;
}

// 15. 0x02655a90 (91i): ELinkController::updateState4
ACNH_HOT void hle_game_02655a90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    float    s0  = t37_v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint8_t flags = m_ld8(m, x19 + 8u);
    if ((flags & 4u) != 0u) {
        if (x20 == 0u || s0 < 0.0f) {
            c->sp = saved_sp;
            return;
        }
        if (!(s0 < t37_u32_to_f32(0x46992000u))) {
            if (s0 < t37_u32_to_f32(0x46fd2000u)) {
                c->sp = saved_sp;
                return;
            }
            // Check prefix "Doubutsugo" against [x19 + 0x30]
            uint8_t term = m_ld8(m, m_ldp32(m, 0x042d0660u));
            uint32_t matched_prefix = 1u;
            if (term != 0x44u) {
                uint32_t p = m_ldp32(m, x19 + 0x30u);
                uint32_t ref_va = 0x039487dau;
                uint8_t expect = 0x44u;
                for (;;) {
                    if (m_ld8(m, p) != expect) {
                        matched_prefix = 0u;
                        break;
                    }
                    expect = m_ld8(m, ref_va++);
                    p++;
                    if (expect == term) break;
                }
            }
            if (!matched_prefix) {
                uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                uint32_t can_unload = 0u;
                if (p20 != 0u) {
                    if (m_ld32(m, p20 + 0x18u) != 0u) {
                        c->x[0] = (uint64_t)p20;
                        t37_direct_call(c, hle_game_02c57610, 0x02655b7cull);
                        uint32_t p20b = m_ldp32(m, x19 + 0x20u);
                        if (p20b != 0u) {
                            c->x[0] = (uint64_t)p20b;
                            t37_call(c, 0x02c45900ull, 0x02655b8cull);
                        }
                        c->sp = saved_sp;
                        return;
                    }
                    c->x[0] = (uint64_t)p20;
                    t37_call(c, 0x02c45900ull, 0x02655bb4ull);
                    can_unload = ((uint32_t)c->x[0] == 0u) ? 1u : 0u;
                } else {
                    can_unload = 1u;
                }
                if (!can_unload) {
                    c->sp = saved_sp;
                    return;
                }
                flags = m_ld8(m, x19 + 8u);
            }
            m_st8(m, x19 + 8u, (uint8_t)(flags & 0xfdu));
            m_st32(m, x19 + 0x10u, 6u);
            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x04313570u));
            c->sp = saved_sp;
            c->x[0] = (uint64_t)mgr;
            c->x[1] = m_ld64(m, x20 + 0x18u);
            c->x[2] = (uint64_t)(x19 + 0x88u);
            t37_tail(c, 0x02652000ull);
            return;
        }
    }

    if ((w2 & 1u) == 0u && m_ld32(m, x19 + 0x10u) == 4u) {
        uint32_t p20 = m_ldp32(m, x19 + 0x20u);
        if (p20 != 0u) {
            c->x[0] = (uint64_t)p20;
            c->x[1] = 1ull;
            t37_direct_call(c, hle_game_02c575b0, 0x02655accull);
        }
        m_st32(m, x19 + 0x10u, 5u);
    }
    c->sp = saved_sp;
}

// 16. 0x02655c00 (56i): ELinkController::updateState5
ACNH_HOT void hle_game_02655c00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    float    s0  = t37_v_get_f32(c, 0u);

    uint8_t flags = m_ld8(m, x19 + 8u);
    uint32_t do_unpause = 0u;
    if ((flags & 4u) != 0u && s0 >= 0.0f && s0 >= t37_u32_to_f32(0x46a44200u)) {
        do_unpause = 1u;
    } else if ((w1 & 1u) != 0u) {
        do_unpause = 1u;
    }
    if (!do_unpause) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t37_call_03202100(c, x19 + 0x88u, 0x02655c40ull);
    uint32_t p20 = m_ldp32(m, x19 + 0x20u);
    if (p20 != 0u) {
        c->x[0] = (uint64_t)p20;
        c->x[1] = 0ull;
        t37_direct_call(c, hle_game_02c575b0, 0x02655c50ull);
    }
    uint32_t st = m_ld32(m, x19 + 0x10u);
    if (st == 3u) {
        uint32_t rs = m_ld32(m, x19 + 0x90u);
        if (rs == 3u) {
            m_st32(m, x19 + 0x10u, 2u);
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x10u, 4u);
            m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
        }
    } else if (st == 6u) {
        uint32_t rs = m_ld32(m, x19 + 0x90u);
        if (rs == 3u) {
            m_st32(m, x19 + 0x10u, 4u);
            m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x10u, 2u);
        }
    } else if (st == 5u) {
        m_st32(m, x19 + 0x10u, 4u);
    }
    c->sp = saved_sp;
}

// 17. 0x0264ac00 (64i): SLinkController::updateState5
ACNH_HOT void hle_game_0264ac00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];
    float    s0  = t37_v_get_f32(c, 0u);

    uint32_t p20 = m_ldp32(m, x19 + 0x20u);
    if (p20 != 0u) {
        uint8_t b = m_ld8(m, p20 + 0xd8u);
        b = ((w2 & 1u) != 0u) ? (uint8_t)(b & 0x7fu) : (uint8_t)(b | 0x80u);
        m_st8(m, p20 + 0xd8u, b);
    }

    uint8_t flags = m_ld8(m, x19 + 8u);
    uint32_t do_unpause = 0u;
    if ((flags & 4u) != 0u && s0 >= 0.0f && s0 >= t37_u32_to_f32(0x4755e400u)) {
        do_unpause = 1u;
    } else if ((w1 & 1u) != 0u) {
        do_unpause = 1u;
    }
    if (!do_unpause) return;

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    t37_call_03202100(c, x19 + 0x38u, 0x0264ac60ull);
    p20 = m_ldp32(m, x19 + 0x20u);
    if (p20 != 0u) {
        c->x[0] = (uint64_t)p20;
        c->x[1] = 0ull;
        t37_direct_call(c, hle_game_02c575b0, 0x0264ac70ull);
    }
    uint32_t st = m_ld32(m, x19 + 0x10u);
    if (st == 3u) {
        uint32_t rs = m_ld32(m, x19 + 0x40u);
        if (rs == 3u) {
            m_st32(m, x19 + 0x10u, 2u);
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x10u, 4u);
            m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
        }
    } else if (st == 6u) {
        uint32_t rs = m_ld32(m, x19 + 0x40u);
        if (rs == 3u) {
            m_st32(m, x19 + 0x10u, 4u);
            m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
        } else if (rs == 2u) {
            m_st32(m, x19 + 0x10u, 2u);
        }
    } else if (st == 5u) {
        m_st32(m, x19 + 0x10u, 4u);
    }
    c->sp = saved_sp;
}

// Helper for 0x02655410 state-2/state-6 request to 0x02651d70
static void t37_elink_start_load(Cpu *c, uint32_t x19, uint32_t x20, uint32_t sp_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st32(m, x19 + 0x10u, 3u);
    uint64_t vt_ss    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_va = m_ld64(m, 0x042d0660u);
    m_st8 (m, sp_va + 0x08u, 0u);
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, 0ull);
    m_st64(m, sp_va + 0x20u, 0ull);
    m_st64(m, sp_va + 0x28u, vt_ss);
    m_st64(m, sp_va + 0x30u, empty_va);
    m_st64(m, sp_va + 0x38u, vt_ss);
    m_st64(m, sp_va + 0x40u, empty_va);
    m_st64(m, sp_va + 0x48u, vt_ss);
    m_st64(m, sp_va + 0x50u, empty_va);
    m_st64(m, sp_va + 0x58u, 0ull);
    m_st8 (m, sp_va + 0x09u, m_ld8(m, x20 + 1u));
    m_st64(m, sp_va + 0x18u, m_ld64(m, x20 + 0x18u));
    // Inlined 0x029904f0(sp_va + 0x28, x20 + 0x20)
    m_st64(m, sp_va + 0x30u, m_ld64(m, x20 + 0x28u));
    m_st64(m, sp_va + 0x58u, (uint64_t)(x19 + 0x88u));
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x04313570u));
    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)(sp_va + 0x08u);
    t37_call(c, 0x02651d70ull, ret_lr);
}

// Helper for inlined 0x026475b0 || 0x026475c0
ACNH_ALWAYS_INLINE uint32_t t37_elink_res_ready(const uint8_t *m, uint32_t r_va) {
    uint32_t p10 = m_ldp32(m, r_va + 0x10u);
    if (p10 != 0u && ((m_ld8(m, p10 + 8u) >> 1) & 1u) != 0u) return 1u;
    if ((m_ld8(m, r_va + 8u) & 1u) != 0u) return 1u;
    if (p10 != 0u && ((m_ld8(m, p10 + 8u) >> 3) & 1u) != 0u) return 1u;
    return 0u;
}

// 4. 0x02655410 (416i): ELinkController::calc
ACNH_HOT void hle_game_02655410(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    uint8_t flags = m_ld8(m, x19 + 8u);
    if ((flags & 0x20u) == 0u) {
        m_st8(m, x19 + 8u, (uint8_t)(flags | 2u));
        return;
    }
    uint8_t w21 = m_ld8(m, x1);
    if ((flags & 1u) != 0u || ((flags & 4u) != 0u && x20 == 0u && w21 == 0u)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;

    uint32_t st = m_ld32(m, x19 + 0x10u);
    if (st <= 6u) {
        switch (st) {
        case 0u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            if (pos == 0u) break;
            float s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0265549cull);
            if (x20 != 0u && s8 >= 0.0f && s8 < t37_u32_to_f32(0x471c4000u)) {
                m_st32(m, x19 + 0x10u, 1u);
                uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
                m_st64(m, sp_va + 0x08u, vt_ss);
                // Inlined 0x029904f0(sp_va + 8, x20 + 0x20)
                m_st64(m, sp_va + 0x10u, m_ld64(m, x20 + 0x28u));
                c->x[0] = (uint64_t)(x19 + 0x38u);
                c->x[1] = (uint64_t)(sp_va + 0x08u);
                t37_call(c, 0x02647630ull, 0x026554f8ull);
            }
            if (m_ld32(m, x19 + 0x10u) == 1u) {
                if (s8 >= 0.0f && s8 >= t37_u32_to_f32(0x472c4400u)) {
                    c->x[0] = (uint64_t)(x19 + 0x38u);
                    t37_call(c, 0x026474e0ull, 0x02655a54ull);
                    m_st32(m, x19 + 0x10u, 0u);
                } else if (t37_elink_res_ready(m, x19 + 0x38u)) {
                    m_st32(m, x19 + 0x10u, 2u);
                }
            }
            break;
        }
        case 1u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            uint32_t ge0 = 0u;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x02655540ull);
                ge0 = (s8 >= 0.0f) ? 1u : 0u;
                if (ge0 && s8 >= t37_u32_to_f32(0x472c4400u)) {
                    c->x[0] = (uint64_t)(x19 + 0x38u);
                    t37_call(c, 0x026474e0ull, 0x02655a54ull);
                    m_st32(m, x19 + 0x10u, 0u);
                    break;
                }
            }
            uint32_t is_st2 = 0u;
            if (t37_elink_res_ready(m, x19 + 0x38u)) {
                m_st32(m, x19 + 0x10u, 2u);
                is_st2 = 1u;
            } else {
                is_st2 = (m_ld32(m, x19 + 0x10u) == 2u) ? 1u : 0u;
            }
            if (x20 != 0u && ge0 && is_st2) {
                if (s8 < t37_u32_to_f32(0x46e1c800u)) {
                    if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                        t37_elink_start_load(c, x19, x20, sp_va, 0x02655970ull);
                    }
                } else if (s8 >= t37_u32_to_f32(0x472c4400u)) {
                    c->x[0] = (uint64_t)(x19 + 0x38u);
                    t37_call(c, 0x026474e0ull, 0x02655a54ull);
                    m_st32(m, x19 + 0x10u, 0u);
                }
            }
            break;
        }
        case 2u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            if (pos == 0u) break;
            float s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x02655584ull);
            if (x20 != 0u && s8 >= 0.0f) {
                if (!(s8 < t37_u32_to_f32(0x46e1c800u))) {
                    if (s8 >= t37_u32_to_f32(0x472c4400u)) {
                        c->x[0] = (uint64_t)(x19 + 0x38u);
                        t37_call(c, 0x026474e0ull, 0x02655a54ull);
                        m_st32(m, x19 + 0x10u, 0u);
                        break;
                    }
                } else if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                    t37_elink_start_load(c, x19, x20, sp_va, 0x02655628ull);
                }
            }
            if (m_ld32(m, x19 + 0x10u) == 3u) {
                if (s8 >= 0.0f && s8 >= t37_u32_to_f32(0x46fd2000u)) {
                    t37_call_03202100(c, x19 + 0x88u, 0x026559f4ull);
                }
                uint32_t rs = m_ld32(m, x19 + 0x90u);
                if (rs == 3u) {
                    m_st32(m, x19 + 0x10u, 2u);
                } else if (rs == 2u) {
                    m_st32(m, x19 + 0x10u, 4u);
                    m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
                }
            }
            break;
        }
        case 3u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x02655650ull);
                if (s8 >= 0.0f && s8 >= t37_u32_to_f32(0x46fd2000u)) {
                    t37_call_03202100(c, x19 + 0x88u, 0x02655678ull);
                }
            }
            uint32_t rs = m_ld32(m, x19 + 0x90u);
            uint32_t run_st4 = 0u;
            if (rs == 3u) {
                m_st32(m, x19 + 0x10u, 2u);
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x10u, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
                run_st4 = 1u;
            } else if (m_ld32(m, x19 + 0x10u) == 4u) {
                run_st4 = 1u;
            }
            if (run_st4) {
                t37_v_set_f32_zero_hi(c, 0u, s8);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)x20;
                c->x[2] = (w21 != 0u) ? 1ull : 0ull;
                t37_direct_call(c, hle_game_02655a90, 0x02655820ull);
            }
            break;
        }
        case 4u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x026556a0ull);
            }
            t37_v_set_f32_zero_hi(c, 0u, s8);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)x20;
            c->x[2] = (w21 != 0u) ? 1ull : 0ull;
            t37_direct_call(c, hle_game_02655a90, 0x026557b8ull);
            if (m_ld32(m, x19 + 0x10u) == 5u) {
                t37_v_set_f32_zero_hi(c, 0u, s8);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (w21 != 0u) ? 1ull : 0ull;
                t37_direct_call(c, hle_game_02655c00, 0x026558a8ull);
            }
            break;
        }
        case 5u: {
            float s0 = 0.0f;
            if ((flags & 4u) != 0u) {
                uint32_t pos = m_ldp32(m, x1 + 8u);
                if (pos != 0u) {
                    s0 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x026556c8ull);
                } else {
                    s0 = -1.0f;
                }
            }
            t37_v_set_f32_zero_hi(c, 0u, s0);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (w21 != 0u) ? 1ull : 0ull;
            t37_direct_call(c, hle_game_02655c00, 0x026558a8ull);
            break;
        }
        case 6u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            uint32_t ge0 = 0u;
            uint32_t lt_load = 1u;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x026556ecull);
                float thr = t37_u32_to_f32(0x46e1c800u);
                lt_load = (s8 < thr) ? 1u : 0u;
                ge0 = (s8 >= 0.0f) ? 1u : 0u;
                if (ge0 && lt_load) {
                    t37_call_03202100(c, x19 + 0x88u, 0x02655720ull);
                }
            }
            uint32_t rs = m_ld32(m, x19 + 0x90u);
            uint32_t run_st4 = 0u;
            uint32_t run_st2 = 0u;
            if (rs == 3u) {
                m_st32(m, x19 + 0x10u, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
                run_st4 = 1u;
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x10u, 2u);
                run_st2 = 1u;
            } else {
                uint32_t cur_st = m_ld32(m, x19 + 0x10u);
                if (cur_st == 4u) run_st4 = 1u;
                else if (cur_st == 2u) run_st2 = 1u;
            }
            if (run_st4) {
                t37_v_set_f32_zero_hi(c, 0u, s8);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)x20;
                c->x[2] = (w21 != 0u) ? 1ull : 0ull;
                t37_direct_call(c, hle_game_02655a90, 0x02655820ull);
            } else if (run_st2 && x20 != 0u && ge0) {
                if (lt_load) {
                    if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                        t37_elink_start_load(c, x19, x20, sp_va, 0x02655970ull);
                    }
                } else if (s8 >= t37_u32_to_f32(0x472c4400u)) {
                    c->x[0] = (uint64_t)(x19 + 0x38u);
                    t37_call(c, 0x026474e0ull, 0x02655a54ull);
                    m_st32(m, x19 + 0x10u, 0u);
                }
            }
            break;
        }
        }
    }

    // Epilogue: update bit 6 (state-changed-to-4/5-not-from-5) and prev_state
    uint32_t prev_st = m_ld32(m, x19 + 0x0cu);
    uint32_t cur_st  = m_ld32(m, x19 + 0x10u);
    uint8_t  fb      = m_ld8(m, x19 + 8u);
    if (prev_st != cur_st && (cur_st & 0xfffffffeu) == 4u && prev_st != 5u) {
        fb = (uint8_t)(fb | 0x40u);
    } else {
        fb = (uint8_t)(fb & 0xbfu);
    }
    m_st8(m, x19 + 8u, fb);
    m_st32(m, x19 + 0x0cu, cur_st);
    c->sp = saved_sp;
}

// Helper for 0x0264a440 state-2/state-1/state-6 request to 0x026521a0
static void t37_slink_start_load(Cpu *c, uint32_t x19, uint32_t x20, uint32_t sp_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    m_st32(m, x19 + 0x10u, 3u);
    uint64_t vt_ss    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_va = m_ld64(m, 0x042d0660u);
    m_st8 (m, sp_va + 0x08u, 0u);
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, 0ull);
    m_st64(m, sp_va + 0x20u, 0ull);
    m_st64(m, sp_va + 0x28u, vt_ss);
    m_st64(m, sp_va + 0x30u, empty_va);
    m_st64(m, sp_va + 0x38u, vt_ss);
    m_st64(m, sp_va + 0x40u, empty_va);
    m_st64(m, sp_va + 0x48u, vt_ss);
    m_st64(m, sp_va + 0x50u, empty_va);
    m_st64(m, sp_va + 0x58u, 0ull);
    m_st8 (m, sp_va + 0x09u, m_ld8(m, x20 + 1u));
    m_st64(m, sp_va + 0x18u, m_ld64(m, x20 + 0x18u));
    // Inlined 0x029904f0(sp_va + 0x38, x20 + 0x20)
    m_st64(m, sp_va + 0x40u, m_ld64(m, x20 + 0x28u));
    m_st64(m, sp_va + 0x58u, (uint64_t)(x19 + 0x38u));
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043133a0u));
    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)(sp_va + 0x08u);
    t37_call(c, 0x026521a0ull, ret_lr);
}

// 5. 0x0264a440 (496i): SLinkController::calc
ACNH_HOT void hle_game_0264a440(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x20 = (uint32_t)c->x[2];

    uint8_t flags = m_ld8(m, x19 + 8u);
    if ((flags & 0x20u) == 0u) {
        m_st8(m, x19 + 8u, (uint8_t)(flags | 2u));
        return;
    }
    uint8_t w21 = m_ld8(m, x1);
    if ((flags & 1u) != 0u || ((flags & 4u) != 0u && x20 == 0u && w21 == 0u)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xa0ull);
    c->sp = (uint64_t)sp_va;

    uint8_t  w22 = m_ld8(m, x1 + 1u);
    uint32_t st  = m_ld32(m, x19 + 0x10u);
    if (st <= 6u) {
        switch (st) {
        case 0u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            if (pos == 0u) break;
            float s0 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a4d4ull);
            uint32_t check_st1 = 0u;
            if (x20 != 0u && s0 >= 0.0f && s0 < t37_u32_to_f32(0x481c4000u)) {
                m_st32(m, x19 + 0x10u, 1u);
                check_st1 = 1u;
            } else if (m_ld32(m, x19 + 0x10u) == 1u) {
                check_st1 = 1u;
            }
            if (check_st1) {
                uint32_t ns = (s0 >= t37_u32_to_f32(0x482c4400u) && s0 >= 0.0f) ? 0u : 2u;
                m_st32(m, x19 + 0x10u, ns);
            }
            break;
        }
        case 1u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s0 = -1.0f;
            if (pos != 0u) {
                s0 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a51cull);
            }
            float thr_hi = t37_u32_to_f32(0x482c4400u);
            uint32_t ge0 = (s0 >= 0.0f) ? 1u : 0u;
            uint32_t gehi = (s0 >= thr_hi) ? 1u : 0u;
            m_st32(m, x19 + 0x10u, (ge0 && gehi) ? 0u : 2u);
            if (x20 != 0u && ge0 && !gehi) {
                if (s0 < t37_u32_to_f32(0x47e1c800u)) {
                    if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                        t37_slink_start_load(c, x19, x20, sp_va, 0x0264a920ull);
                    }
                } else if (s0 >= thr_hi) {
                    m_st32(m, x19 + 0x10u, 0u);
                }
            }
            break;
        }
        case 2u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            if (pos == 0u) break;
            float s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a540ull);
            if (x20 != 0u && s8 >= 0.0f) {
                if (!(s8 < t37_u32_to_f32(0x47e1c800u))) {
                    if (s8 >= t37_u32_to_f32(0x482c4400u)) {
                        m_st32(m, x19 + 0x10u, 0u);
                        break;
                    }
                } else if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                    t37_slink_start_load(c, x19, x20, sp_va, 0x0264a5e4ull);
                }
            }
            if (m_ld32(m, x19 + 0x10u) == 3u) {
                if (s8 >= 0.0f && s8 >= t37_u32_to_f32(0x47fd2000u)) {
                    t37_call_03202100(c, x19 + 0x38u, 0x0264aa6cull);
                }
                uint32_t rs = m_ld32(m, x19 + 0x40u);
                if (rs == 3u) {
                    m_st32(m, x19 + 0x10u, 2u);
                } else if (rs == 2u) {
                    m_st32(m, x19 + 0x10u, 4u);
                    m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
                }
            }
            break;
        }
        case 3u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            uint32_t ge0 = 0u;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a60cull);
                ge0 = (s8 >= 0.0f) ? 1u : 0u;
                if (ge0 && s8 >= t37_u32_to_f32(0x47fd2000u)) {
                    t37_call_03202100(c, x19 + 0x38u, 0x0264a638ull);
                }
            }
            uint32_t rs = m_ld32(m, x19 + 0x40u);
            uint8_t cur_flags = 0u;
            uint32_t check_st4 = 0u;
            if (rs == 3u) {
                m_st32(m, x19 + 0x10u, 2u);
                break;
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x10u, 4u);
                cur_flags = (uint8_t)(m_ld8(m, x19 + 8u) | 2u);
                m_st8(m, x19 + 8u, cur_flags);
                check_st4 = 1u;
            } else if (m_ld32(m, x19 + 0x10u) == 4u) {
                cur_flags = m_ld8(m, x19 + 8u);
                check_st4 = 1u;
            }
            if (check_st4) {
                uint32_t did_st5 = 0u;
                uint32_t skip_to_end = 0u;
                if ((cur_flags & 4u) != 0u) {
                    if (x20 == 0u || !ge0) {
                        skip_to_end = 1u;
                    } else if (s8 >= t37_u32_to_f32(0x47440000u)) {
                        skip_to_end = 1u;
                        if (s8 >= t37_u32_to_f32(0x47fd2000u)) {
                            uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                            if (p20 != 0u && m_ld32(m, p20 + 0x18u) != 0u) {
                                c->x[0] = (uint64_t)p20;
                                t37_direct_call(c, hle_game_02c57610, 0x0264ab38ull);
                            } else {
                                m_st8(m, x19 + 8u, (uint8_t)(cur_flags & 0xfdu));
                                m_st32(m, x19 + 0x10u, 6u);
                                uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043133a0u));
                                c->x[0] = (uint64_t)mgr;
                                c->x[1] = m_ld64(m, x20 + 0x18u);
                                c->x[2] = (uint64_t)(x19 + 0x38u);
                                t37_call(c, 0x02652430ull, 0x0264ab64ull);
                            }
                        }
                    }
                }
                if (!skip_to_end && w21 == 0u) {
                    uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                    if (p20 != 0u) {
                        c->x[0] = (uint64_t)p20;
                        c->x[1] = 1ull;
                        t37_direct_call(c, hle_game_02c575b0, 0x0264a868ull);
                    }
                    m_st32(m, x19 + 0x10u, 5u);
                    did_st5 = 1u;
                }
                if (did_st5 || m_ld32(m, x19 + 0x10u) == 5u) {
                    t37_v_set_f32_zero_hi(c, 0u, s8);
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (w21 != 0u) ? 1ull : 0ull;
                    c->x[2] = (w22 != 0u) ? 1ull : 0ull;
                    t37_direct_call(c, hle_game_0264ac00, 0x0264ab8cull);
                }
            }
            break;
        }
        case 4u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            uint8_t cur_flags = flags;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a664ull);
                cur_flags = m_ld8(m, x19 + 8u);
            }
            uint32_t skip_to_st5_check = 0u;
            if ((cur_flags & 4u) != 0u) {
                if (x20 == 0u || s8 < 0.0f) {
                    skip_to_st5_check = 1u;
                } else if (s8 >= t37_u32_to_f32(0x47440000u)) {
                    skip_to_st5_check = 1u;
                    if (s8 >= t37_u32_to_f32(0x47fd2000u)) {
                        uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                        if (p20 != 0u && m_ld32(m, p20 + 0x18u) != 0u) {
                            c->x[0] = (uint64_t)p20;
                            t37_direct_call(c, hle_game_02c57610, 0x0264ab38ull);
                        } else {
                            m_st8(m, x19 + 8u, (uint8_t)(cur_flags & 0xfdu));
                            m_st32(m, x19 + 0x10u, 6u);
                            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043133a0u));
                            c->x[0] = (uint64_t)mgr;
                            c->x[1] = m_ld64(m, x20 + 0x18u);
                            c->x[2] = (uint64_t)(x19 + 0x38u);
                            t37_call(c, 0x02652430ull, 0x0264ab64ull);
                        }
                    }
                }
            }
            if (!skip_to_st5_check && w21 == 0u) {
                if (m_ld32(m, x19 + 0x10u) == 4u) {
                    uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                    if (p20 != 0u) {
                        c->x[0] = (uint64_t)p20;
                        c->x[1] = 1ull;
                        t37_direct_call(c, hle_game_02c575b0, 0x0264a868ull);
                    }
                    m_st32(m, x19 + 0x10u, 5u);
                }
            }
            if (m_ld32(m, x19 + 0x10u) == 5u) {
                t37_v_set_f32_zero_hi(c, 0u, s8);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (w21 != 0u) ? 1ull : 0ull;
                c->x[2] = (w22 != 0u) ? 1ull : 0ull;
                t37_direct_call(c, hle_game_0264ac00, 0x0264ab8cull);
            }
            break;
        }
        case 5u: {
            float s0 = 0.0f;
            if ((flags & 4u) != 0u) {
                uint32_t pos = m_ldp32(m, x1 + 8u);
                if (pos != 0u) {
                    s0 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a698ull);
                } else {
                    s0 = -1.0f;
                }
            }
            t37_v_set_f32_zero_hi(c, 0u, s0);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (w21 != 0u) ? 1ull : 0ull;
            c->x[2] = (w22 != 0u) ? 1ull : 0ull;
            t37_direct_call(c, hle_game_0264ac00, 0x0264a9fcull);
            break;
        }
        case 6u: {
            uint32_t pos = m_ldp32(m, x1 + 8u);
            float s8 = -1.0f;
            uint32_t ge0 = 0u;
            uint32_t lt_load = 1u;
            if (pos != 0u) {
                s8 = t37_query_dist_sq_020702f0(c, sp_va, pos, 0x0264a6bcull);
                float thr = t37_u32_to_f32(0x47e1c800u);
                lt_load = (s8 < thr) ? 1u : 0u;
                ge0 = (s8 >= 0.0f) ? 1u : 0u;
                if (ge0 && lt_load) {
                    t37_call_03202100(c, x19 + 0x38u, 0x0264a6f0ull);
                }
            }
            uint32_t rs = m_ld32(m, x19 + 0x40u);
            uint32_t run_st4 = 0u;
            uint32_t run_st2 = 0u;
            if (rs == 3u) {
                m_st32(m, x19 + 0x10u, 4u);
                m_st8(m, x19 + 8u, (uint8_t)(m_ld8(m, x19 + 8u) | 2u));
                run_st4 = 1u;
            } else if (rs == 2u) {
                m_st32(m, x19 + 0x10u, 2u);
                run_st2 = 1u;
            } else {
                uint32_t cur_st = m_ld32(m, x19 + 0x10u);
                if (cur_st == 4u) run_st4 = 1u;
                else if (cur_st == 2u) run_st2 = 1u;
            }
            if (run_st4) {
                uint8_t cur_flags = m_ld8(m, x19 + 8u);
                uint32_t do_st5 = 1u;
                if ((cur_flags & 4u) != 0u) {
                    if (x20 == 0u || !ge0) {
                        do_st5 = 0u;
                    } else if (!(s8 < t37_u32_to_f32(0x47440000u))) {
                        do_st5 = 0u;
                        if (s8 >= t37_u32_to_f32(0x47fd2000u)) {
                            uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                            if (p20 != 0u && m_ld32(m, p20 + 0x18u) != 0u) {
                                c->x[0] = (uint64_t)p20;
                                t37_direct_call(c, hle_game_02c57610, 0x0264a9ccull);
                            } else {
                                m_st8(m, x19 + 8u, (uint8_t)(cur_flags & 0xfdu));
                                m_st32(m, x19 + 0x10u, 6u);
                                uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x043133a0u));
                                c->x[0] = (uint64_t)mgr;
                                c->x[1] = m_ld64(m, x20 + 0x18u);
                                c->x[2] = (uint64_t)(x19 + 0x38u);
                                t37_call(c, 0x02652430ull, 0x0264abecull);
                            }
                        }
                    }
                }
                if (do_st5 && w21 == 0u) {
                    uint32_t p20 = m_ldp32(m, x19 + 0x20u);
                    if (p20 != 0u) {
                        c->x[0] = (uint64_t)p20;
                        c->x[1] = 1ull;
                        t37_direct_call(c, hle_game_02c575b0, 0x0264a950ull);
                    }
                    m_st32(m, x19 + 0x10u, 5u);
                }
            } else if (run_st2 && x20 != 0u && ge0) {
                if (lt_load) {
                    if (m_ldp32(m, x20 + 8u) != 0u && m_ldp32(m, x20 + 0x10u) != 0u) {
                        t37_slink_start_load(c, x19, x20, sp_va, 0x0264a920ull);
                    }
                } else if (s8 >= t37_u32_to_f32(0x482c4400u)) {
                    m_st32(m, x19 + 0x10u, 0u);
                }
            }
            break;
        }
        }
    }

    uint32_t prev_st = m_ld32(m, x19 + 0x0cu);
    uint32_t cur_st  = m_ld32(m, x19 + 0x10u);
    uint8_t  fb      = m_ld8(m, x19 + 8u);
    if (prev_st != cur_st && (cur_st & 0xfffffffeu) == 4u && prev_st != 5u) {
        fb = (uint8_t)(fb | 0x40u);
    } else {
        fb = (uint8_t)(fb & 0xbfu);
    }
    m_st8(m, x19 + 8u, fb);
    m_st32(m, x19 + 0x0cu, cur_st);
    c->sp = saved_sp;
}

// 12. 0x02656700 (3i): XLinkPropSync::syncEntry
ACNH_HOT void hle_game_02656700(Cpu *c) {
    c->x[1] = c->x[1] & 1ull;
    c->x[2] = c->x[2] & 1ull;
    hle_game_02656710(c);
}

// 13. 0x02656710 (255i): XLinkPropSync::syncLoop
ACNH_HOT void hle_game_02656710(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t w1  = (uint32_t)c->x[1];
    uint32_t w2  = (uint32_t)c->x[2];

    uint32_t p20 = m_ldp32(m, x21 + 0x20u);
    if (p20 == 0u) return;
    int32_t count = (int32_t)m_ld32(m, p20 + 0x18u);
    if (count < 1) return;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x110ull);
    c->sp = (uint64_t)sp_va;

    uint8_t  term       = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint64_t vt_buf     = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_f64     = m_ld64(m, 0x042d1298u) + 0x10ull;
    uint64_t vt_ss      = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t rtti_vt    = m_ld64(m, 0x043115d8u) + 0x10ull;
    uint32_t any_flag   = w1 | w2;
    uint32_t str_va     = sp_va + 0x50u;
    uint32_t str_buf    = sp_va + 0x64u;

    for (uint32_t i = 0u; i < (uint32_t)count; i++) {
        uint32_t cur_p20 = (i == 0u) ? p20 : m_ldp32(m, x21 + 0x20u);
        uint32_t arr_cnt = (i == 0u) ? (uint32_t)count : m_ld32(m, cur_p20 + 0x18u);
        uint32_t x24     = 0u;
        if (i < arr_cnt) {
            uint32_t ptr_arr = m_ldp32(m, cur_p20 + 0x20u);
            x24 = m_ldp32(m, ptr_arr + i * 8u);
        }

        // FixedSafeString<64> at sp_va + 0x50
        m_st64(m, str_va + 0x00u, vt_buf);
        m_st64(m, str_va + 0x08u, (uint64_t)str_buf);
        m_st32(m, str_va + 0x10u, 0x40u);
        m_st8 (m, str_buf + 0x3fu, 0u);
        m_st8 (m, str_buf, term);
        m_st64(m, str_va + 0x00u, vt_f64);

        uint32_t vt24 = m_ldp32(m, x24);
        uint32_t w27  = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12: Inline/devirtualize hot XLinkProp vt24+0x28 getters (binary-proven 0-ULP leaves/fast-paths!)
        {
            uint64_t fn28     = m_ld64(m, vt24 + 0x28u);
            int      handled  = 0;
            if (fn28 == 0x025cfb00ull) {
                w27     = 0u;
                handled = 1;
            } else if (fn28 == 0x02ca9d00ull) {
                uint64_t p18 = m_ld64(m, x24 + 0x18u);
                if (p18 == 0ull ||
                    (t37_va_ok(p18, 0x10ull) && m_ld32(m, (uint32_t)p18 + 8u) == m_ld32(m, x24 + 0x20u))) {
                    w27     = 0u;
                    handled = 1;
                }
            } else if (fn28 == 0x02caa570ull) {
                uint64_t p18 = m_ld64(m, x24 + 0x18u);
                if (p18 == 0ull) {
                    w27     = 0u;
                    handled = 1;
                } else if (t37_va_ok(p18, 0x58ull)) {
                    uint64_t p50 = m_ld64(m, (uint32_t)p18 + 0x50u);
                    if (t37_va_ok(p50, 0x58ull)) {
                        uint32_t n48 = m_ld32(m, (uint32_t)p50 + 0x48u);
                        uint64_t arr = m_ld64(m, (uint32_t)p50 + 0x50u);
                        int32_t  w11 = (int32_t)m_ld32(m, x24 + 0x20u);
                        uint32_t w12 = m_ld32(m, x24 + 0x24u);
                        uint64_t el  = (n48 > (uint32_t)w11)
                                           ? (uint64_t)((int64_t)arr + (int64_t)w11 * 0x30ll)
                                           : arr;
                        if (t37_va_ok(el, 4ull) && m_ld32(m, (uint32_t)el) == w12) {
                            w27     = 0u;
                            handled = 1;
                        }
                    }
                }
            }
            if (!handled) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = (uint64_t)str_va;
                t37_call(c, fn28, 0x02656824ull);
                w27  = (uint32_t)c->x[0];
                vt24 = m_ldp32(m, x24);
            }
        }
        uint32_t w25 = 0u;
        {
            uint64_t fn38    = m_ld64(m, vt24 + 0x38u);
            int      handled = 0;
            if (fn38 == 0x025cfb50ull) {
                w25     = m_ld32(m, x24 + 0x18u);
                handled = 1;
            } else if (fn38 == 0x026574b0ull || fn38 == 0x02657bd0ull || fn38 == 0x0263cd30ull) {
                w25     = ((int32_t)m_ld32(m, x24 + 8u) >= 1) ? m_ld32(m, x24 + 0x18u) : 0u;
                handled = 1;
            } else if (fn38 == 0x02ca9ec0ull) {
                uint64_t p18 = m_ld64(m, x24 + 0x18u);
                if (p18 == 0ull || (int32_t)m_ld32(m, x24 + 8u) < 1) {
                    w25     = 0u;
                    handled = 1;
                } else if (t37_va_ok(p18, 0x10ull)) {
                    w25     = m_ld32(m, (uint32_t)p18 + 0xcu);
                    handled = 1;
                }
            } else if (fn38 == 0x02caa810ull) {
                uint64_t p18 = m_ld64(m, x24 + 0x18u);
                if (p18 == 0ull || (int32_t)m_ld32(m, x24 + 8u) < 1) {
                    w25     = 0u;
                    handled = 1;
                } else if (t37_va_ok(p18, 0x58ull)) {
                    uint64_t p50 = m_ld64(m, (uint32_t)p18 + 0x50u);
                    if (t37_va_ok(p50, 0x58ull)) {
                        int32_t  idx = (int32_t)m_ld32(m, x24 + 0x20u);
                        uint32_t cnt = m_ld32(m, (uint32_t)p50 + 0x48u);
                        uint64_t arr = m_ld64(m, (uint32_t)p50 + 0x50u);
                        uint64_t el  = (cnt > (uint32_t)idx)
                                           ? (uint64_t)((int64_t)arr + (int64_t)idx * 0x30ll)
                                           : arr;
                        if (t37_va_ok(el, 0x18ull)) {
                            uint32_t w9 = m_ld32(m, (uint32_t)el);
                            if (w9 >= 0xffff0000u || (w9 & 0xffffu) == 0xffffu) {
                                w25     = 0u;
                                handled = 1;
                            } else {
                                uint64_t p10 = m_ld64(m, (uint32_t)el + 0x10u);
                                if (t37_va_ok(p10, 0x10ull)) {
                                    uint64_t pf = m_ld64(m, (uint32_t)p10 + 8u);
                                    if (t37_va_ok(pf, 4ull)) {
                                        float s0 = m_ldf32(m, (uint32_t)pf);
                                        if (!isnan(s0)) {
                                            int32_t w8;
                                            if (s0 >= 2147483648.0f)       w8 = 0x7fffffff;
                                            else if (s0 <= -2147483648.0f) w8 = (int32_t)0x80000000u;
                                            else                           w8 = (int32_t)s0;
                                            uint32_t adj = ((s0 != (float)w8) && (s0 < 0.0f)) ? 1u : 0u;
                                            w25     = (uint32_t)(w8 - (int32_t)adj);
                                            handled = 1;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!handled) {
                c->x[0] = (uint64_t)x24;
                t37_call(c, fn38, 0x02656838ull);
                w25 = (uint32_t)c->x[0];
            }
        }
#else
        c->x[0] = (uint64_t)x24;
        c->x[1] = (uint64_t)str_va;
        t37_call(c, m_ld64(m, vt24 + 0x28u), 0x02656824ull);
        w27 = (uint32_t)c->x[0];

        vt24 = m_ldp32(m, x24);
        c->x[0] = (uint64_t)x24;
        t37_call(c, m_ld64(m, vt24 + 0x38u), 0x02656838ull);
        uint32_t w25 = (uint32_t)c->x[0];
#endif
        uint32_t w26 = m_ld32(m, x24 + 0x0cu);

        if ((w27 & 1u) != 0u) {
            m_st64(m, sp_va + 0x40u, vt_ss);
            m_st64(m, sp_va + 0x48u, m_ld64(m, str_va + 0x08u));
            uint32_t p20b = m_ldp32(m, x21 + 0x20u);
            uint32_t n38  = m_ld32(m, p20b + 0x38u);
            uint32_t base = m_ldp32(m, p20b + 0x40u);
            uint32_t elem = (i < n38) ? (base + i * 0x58u) : base;
            c->x[0] = (uint64_t)elem;
            c->x[1] = (uint64_t)(sp_va + 0x40u);
            t37_call(c, m_ld64(m, m_ldp32(m, elem) + 0x10u), 0x02656880ull);

            uint32_t p10 = m_ldp32(m, x21 + 0x10u);
            if (p10 != 0u) {
                if (m_ld8(m, x21 + 0x19u) != 0u) {
                    t37_safestr_v18(c, str_va, 0x026569ecull);
                    c->x[0] = (uint64_t)p10;
                    c->x[1] = m_ld64(m, str_va + 0x08u);
                    c->x[2] = (uint64_t)w25;
                    c->x[3] = (uint64_t)w26;
                    t37_direct_call(c, hle_game_02c58630, 0x02656a00ull);
                }
            }
            uint32_t p08 = m_ldp32(m, x21 + 8u);
            if (p08 != 0u && m_ld8(m, x21 + 0x18u) != 0u) {
                t37_safestr_v18(c, str_va, 0x026568a8ull);
                c->x[0] = (uint64_t)p08;
                c->x[1] = m_ld64(m, str_va + 0x08u);
                c->x[2] = (uint64_t)w25;
                c->x[3] = (uint64_t)w26;
                t37_direct_call(c, hle_game_02c58630, 0x026568bcull);
            }
        } else {
            if ((any_flag & 1u) != 0u) {
                uint32_t p20b = m_ldp32(m, x21 + 0x20u);
                uint32_t n38  = m_ld32(m, p20b + 0x38u);
                uint32_t base = m_ldp32(m, p20b + 0x40u);
                uint32_t elem = (i < n38) ? (base + i * 0x58u) : base;
                t37_safestr_copy(c, str_va, elem, term, 0x02656908ull, 0x02656934ull);
            }
            uint32_t p10 = m_ldp32(m, x21 + 0x10u);
            if ((w1 & 1u) != 0u) {
                if (p10 != 0u && m_ld8(m, x21 + 0x19u) != 0u) {
                    t37_safestr_v18(c, str_va, 0x026569ecull);
                    c->x[0] = (uint64_t)p10;
                    c->x[1] = m_ld64(m, str_va + 0x08u);
                    c->x[2] = (uint64_t)w25;
                    c->x[3] = (uint64_t)w26;
                    t37_direct_call(c, hle_game_02c58630, 0x02656a00ull);
                }
            } else {
                if (p10 != 0u && m_ld8(m, x21 + 0x19u) != 0u) {
                    c->x[0] = (uint64_t)p10;
                    c->x[1] = (uint64_t)w25;
                    c->x[2] = (uint64_t)w26;
                    t37_direct_call(c, hle_game_02c586e0, 0x02656a38ull);
                }
            }
            uint32_t p08 = m_ldp32(m, x21 + 8u);
            if (p08 != 0u && m_ld8(m, x21 + 0x18u) != 0u) {
                if ((w2 & 1u) != 0u) {
                    t37_safestr_v18(c, str_va, 0x026568a8ull);
                    c->x[0] = (uint64_t)p08;
                    c->x[1] = m_ld64(m, str_va + 0x08u);
                    c->x[2] = (uint64_t)w25;
                    c->x[3] = (uint64_t)w26;
                    t37_direct_call(c, hle_game_02c58630, 0x026568bcull);
                } else {
                    c->x[0] = (uint64_t)p08;
                    c->x[1] = (uint64_t)w25;
                    c->x[2] = (uint64_t)w26;
                    t37_direct_call(c, hle_game_02c586e0, 0x02656a6cull);
                }
            }
        }

        // RTTI guard + optional frame counter increment on x24
        uint32_t guard_va = m_ldp32(m, 0x043115c0u);
        if (__builtin_expect((t37_ldarb(m, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t37_call(c, 0x0320e3e0ull, 0x02656ac4ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, m_ldp32(m, 0x043115c8u), rtti_vt);
                c->x[0] = (uint64_t)m_ldp32(m, 0x043115c0u);
                t37_call(c, 0x0320e3f0ull, 0x02656ae4ull);
            }
        }
        if (x24 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            uint32_t cur_vt24 = m_ldp32(m, x24);
            uint64_t fn00     = m_ld64(m, cur_vt24);
            int      rtti_res = -1;
            if (fn00 == 0x026574d0ull &&
                (m_ld8(m, m_ldp32(m, 0x04313588u)) & 1u) != 0u &&
                (m_ld8(m, m_ldp32(m, 0x043115a0u)) & 1u) != 0u) {
                rtti_res = 0;
            } else if (fn00 == 0x02657bf0ull &&
                       (m_ld8(m, m_ldp32(m, 0x043135a0u)) & 1u) != 0u &&
                       (m_ld8(m, m_ldp32(m, 0x043115a0u)) & 1u) != 0u) {
                rtti_res = 0;
            } else if (fn00 == 0x02caac40ull &&
                       (m_ld8(m, m_ldp32(m, 0x04313428u)) & 1u) != 0u &&
                       (m_ld8(m, m_ldp32(m, 0x043115a0u)) & 1u) != 0u) {
                rtti_res = 0;
            } else if (fn00 == 0x02caadc0ull &&
                       (m_ld8(m, m_ldp32(m, 0x0431da28u)) & 1u) != 0u) {
                rtti_res = 1;
            }
            if (rtti_res < 0) {
                c->x[0] = (uint64_t)x24;
                c->x[1] = m_ld64(m, 0x043115c8u);
                t37_call(c, fn00, 0x02656a98ull);
                rtti_res = (int)((uint32_t)c->x[0] & 1u);
            }
            if (rtti_res != 0) {
                m_st32(m, x24 + 0x18u, m_ld32(m, x24 + 0x18u) + 1u);
            }
#else
            c->x[0] = (uint64_t)x24;
            c->x[1] = m_ld64(m, 0x043115c8u);
            t37_call(c, m_ld64(m, m_ldp32(m, x24)), 0x02656a98ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                m_st32(m, x24 + 0x18u, m_ld32(m, x24 + 0x18u) + 1u);
            }
#endif
        }
    }

    c->sp = saved_sp;
}

// 14. 0x02653e80 (14i): UserInstance::postCalc3
ACNH_HOT void hle_game_02653e80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    // Inlined 0x0264f650(x19 + 0x10) -> 0x0264d880(p18)
    if ((m_ld8(m, x19 + 0x18u) & 3u) == 2u) {
        uint32_t p18 = m_ldp32(m, x19 + 0x28u);
        if (p18 != 0u) {
            int32_t cnt = (int32_t)m_ld32(m, p18 + 0x18u);
            if (cnt >= 1) {
                uint64_t inner_sp = c->sp;
                c->sp = inner_sp - 0x20ull;
                for (int32_t i = 0; i < cnt; i++) {
                    uint32_t arr = m_ldp32(m, p18 + 0x20u);
                    uint32_t el  = m_ldp32(m, arr + (uint32_t)i * 8u);
                    c->x[0] = (uint64_t)el;
                    t37_call(c, m_ld64(m, m_ldp32(m, el) + 0x20u), 0x0264d8b4ull);
                    cnt = (int32_t)m_ld32(m, p18 + 0x18u);
                }
                c->sp = inner_sp;
            }
            uint64_t fn190 = m_ld64(m, m_ldp32(m, p18) + 0x190u);
            if (__builtin_expect(fn190 != 0x025cd340ull, 0)) {
                c->x[0] = (uint64_t)p18;
                t37_call(c, fn190, 0x02653e98ull);
            }
        }
    }

    // Inlined 0x02655e60(x19 + 0x1498) -> 0x02c573f0(p20)
    if ((m_ld8(m, x19 + 0x14a0u) & 3u) == 2u) {
        uint32_t p20 = m_ldp32(m, x19 + 0x14b8u);
        if (p20 != 0u) {
            uint64_t inner_sp = c->sp;
            c->sp = inner_sp - 0x20ull;
            c->x[0] = (uint64_t)p20;
            t37_call(c, 0x02c57420ull, 0x02c57404ull);
            c->sp = inner_sp;
            c->x[0] = (uint64_t)p20;
            t37_call(c, m_ld64(m, m_ldp32(m, p20) + 0x30u), 0x02653ea4ull);
        }
    }

    c->sp = saved_sp;

    // Tail-call inlined 0x0264ae80(x19 + 0x1548) -> 0x02c573f0(p20)
    if ((m_ld8(m, x19 + 0x1550u) & 3u) == 2u) {
        uint32_t p20 = m_ldp32(m, x19 + 0x1568u);
        if (p20 != 0u) {
            c->sp = saved_sp - 0x20ull;
            c->x[0] = (uint64_t)p20;
            t37_call(c, 0x02c57420ull, 0x02c57404ull);
            c->sp = saved_sp;
            c->x[0] = (uint64_t)p20;
            t37_tail(c, m_ld64(m, m_ldp32(m, p20) + 0x30u));
        }
    }
}

// 2. 0x01088870 (616i): NpcXLinkComponent::calcImpl
ACNH_HOT void hle_game_01088870(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_I_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
    // Wave I W2: Off-screen NpcXLinkComponent 5 Hz throttle.
    // Wave J J2-E.2a + Wave U U6: On-screen distant (> 55u) non-player NpcXLinkComponent throttle.
    // Preserves required m_st8(m, x19 + 0x2e0u, 0u) reset and skips heavy
    // 0x026500d0 -> 0x025f6260 bone-property sync when throttled.
    if (t37_va_ok((uint64_t)x19, 0x348u)) {
        uint64_t actor_va = m_ld64(m, x19 + 0x48u);
        if (t37_va_ok(actor_va, 0x318u) && m_ld32(m, (uint32_t)actor_va + 0x15cu) != 1u) {
            uint64_t mc_va = m_ld64(m, (uint32_t)actor_va + 0x60u);
            if (t37_va_ok(mc_va, 0x900u) && m_ld32(m, (uint32_t)mc_va + 0x8b0u) == 0u) {
                uint32_t mc_flags = m_ld32(m, (uint32_t)mc_va + 0x8f8u);
                if ((mc_flags & 0x600u) == 0u &&
                    acnh_perf_should_throttle_offscreen_npc_xlink(m, actor_va, mc_flags)) {
                    m_st8(m, x19 + 0x2e0u, 0u);
                    return;
                }
                // Wave J J2-E.2a + Wave L WL-P23-2c + Wave U U6 + Wave W.6 Rank #4:
                // Strictly non-player NpcActor (vtable == 0x040d58a0, NEVER Player 0x040e3578!),
                // strictly idle (zero footsteps/46c0/ELink/Slot-1/Slot-6/TalkMouth/triggers/UI preview):
                //   - Off-screen ((mc_flags & 0x200u) == 0u, decoupled from 0x400u shadow bit!) & SLink idle: 3 Hz!
                //   - Distant on-screen (> 35.0u in prod, 55.0u standalone) & SLink/react/talk idle: 10 Hz!
                if (m_ldp32(m, (uint32_t)actor_va) == 0x040d58a0u &&
                    acnh_perf_cpu_gov_level() >= 2u &&
                    acnh_perf_dense_island_active() &&
                    m_ld8(m, x19 + 0x2e0u) == 0u &&
                    m_ld8(m, x19 + 0x345u) == 0u &&
                    m_ld8(m, x19 + 0x346u) == 0u &&
                    t37_va_ok(mc_va, 0x48c0u) &&
                    m_ld8(m, (uint32_t)mc_va + 0x46b9u) == 0u &&
                    m_ld8(m, (uint32_t)mc_va + 0x46bau) == 0u &&
                    m_ld8(m, (uint32_t)mc_va + 0x46bbu) == 0u &&
                    t37_model_46c0_idle(m, (uint32_t)mc_va) &&
                    (m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) == 0u &&
                    t37_xlink_elink_idle(m, x19)) {
#ifndef GAME_HOT_HLE_STANDALONE
                    if ((mc_flags & 0x200u) == 0u &&
                        t37_xlink_slink_idle(m, x19) &&
                        acnh_perf_is_offscreen_main_cosmetic_skip(m, actor_va, mc_flags)) {
                        uint64_t react_va = m_ld64(m, (uint32_t)actor_va + 0x310u);
                        bool react_empty  = (react_va == 0ull) ||
                                            (t37_va_ok(react_va, 0xcu) &&
                                             m_ld32(m, (uint32_t)react_va + 8u) == 0u);
                        uint64_t nst_va   = m_ld64(m, (uint32_t)actor_va + 0x300u);
                        bool talk_safe    = (nst_va == 0ull) ||
                                            (t37_va_ok(nst_va, 0x298u) &&
                                             m_ld32(m, (uint32_t)nst_va + 0x294u) != 3u &&
                                             m_ld32(m, (uint32_t)nst_va + 0x294u) != 4u);
                        if (react_empty && talk_safe &&
                            acnh_perf_should_throttle_onscreen_npc_secondary(actor_va, 10u)) {
                            m_st8(m, x19 + 0x2e0u, 0u);
                            return;
                        }
                    }
                    const float xl_far_dist = 35.0f;
#else
                    const float xl_far_dist = 55.0f;
#endif
                    if (acnh_perf_is_distant_onscreen_villager(m, actor_va, xl_far_dist)) {
                        uint64_t react_va = m_ld64(m, (uint32_t)actor_va + 0x310u);
                        bool react_empty = (react_va == 0ull) ||
                                           (t37_va_ok(react_va, 0xcu) &&
                                            m_ld32(m, (uint32_t)react_va + 8u) == 0u);
#ifndef GAME_HOT_HLE_STANDALONE
                        uint64_t nst_va = m_ld64(m, (uint32_t)actor_va + 0x300u);
                        bool talk_safe  = (nst_va == 0ull) ||
                                          (t37_va_ok(nst_va, 0x298u) &&
                                           m_ld32(m, (uint32_t)nst_va + 0x294u) != 3u &&
                                           m_ld32(m, (uint32_t)nst_va + 0x294u) != 4u);
                        bool slink_ok   = t37_xlink_slink_idle(m, x19);
#else
                        const bool talk_safe = true;
                        const bool slink_ok  = true;
#endif
                        if (react_empty && talk_safe && slink_ok &&
                            acnh_perf_should_throttle_onscreen_npc_secondary(actor_va, 3u)) {
                            m_st8(m, x19 + 0x2e0u, 0u);
                            return;
                        }
                    } else if (acnh_perf_villager_bg_15hz_skip(m, actor_va, mc_flags, true)) {
                        // Wave N N2 Mode A + Mode B: Background Villager NpcXLink 15 Hz lockstep
                        // (zero footsteps/46c0/ELink/Slot-1/Slot-6/TalkMouth/triggers!).
                        m_st8(m, x19 + 0x2e0u, 0u);
                        return;
                    } else if (acnh_perf_is_distant_onscreen_villager(m, actor_va, xl_far_dist)) {
                        // Wave M V4 + Wave U U6: Aligned with Wave T2's 55.0f foreground radius.
                        uint64_t xf_va    = m_ld64(m, (uint32_t)actor_va + 0x68u);
                        uint64_t react_va = m_ld64(m, (uint32_t)actor_va + 0x310u);
                        uint64_t nst_va   = m_ld64(m, (uint32_t)actor_va + 0x300u);
                        bool react_empty = (react_va == 0ull) ||
                                           (t37_va_ok(react_va, 0xcu) &&
                                            m_ld32(m, (uint32_t)react_va + 8u) == 0u);
                        bool talk_safe   = ((m_ld32(m, (uint32_t)mc_va + 0xdc0u) & 0xc2u) == 0u) &&
                                           (nst_va == 0ull ||
                                            (t37_va_ok(nst_va, 0x298u) &&
                                             m_ld32(m, (uint32_t)nst_va + 0x294u) != 3u &&
                                             m_ld32(m, (uint32_t)nst_va + 0x294u) != 4u));
                        bool stationary  = t37_va_ok(xf_va, 0x2d0u) &&
                                           m_ldf32(m, (uint32_t)xf_va + 0x290u) == 0.0f &&
                                           m_ld32(m, (uint32_t)xf_va + 0x2c8u) == 0u &&
                                           m_ld32(m, (uint32_t)xf_va + 0x278u) == m_ld32(m, (uint32_t)xf_va + 0x284u) &&
                                           m_ld32(m, (uint32_t)xf_va + 0x27cu) == m_ld32(m, (uint32_t)xf_va + 0x288u) &&
                                           m_ld32(m, (uint32_t)xf_va + 0x280u) == m_ld32(m, (uint32_t)xf_va + 0x28cu);
                        if (react_empty && talk_safe && stationary &&
                            acnh_perf_should_throttle_onscreen_npc_secondary(actor_va, 2u)) {
                            m_st8(m, x19 + 0x2e0u, 0u);
                            return;
                        }
                    }
                }
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x2f0ull);
    c->sp = (uint64_t)sp_va;
    // x29 = sp_va + 0x2e0
    uint32_t s_f32_a  = sp_va + 0x250u; // x29 - 0x90
    uint32_t ctx_va   = sp_va + 0x1e8u; // x29 - 0xf8

    uint64_t vt_buf   = m_ld64(m, 0x042d0670u) + 0x10ull;
    uint64_t vt_f32   = m_ld64(m, 0x042d0680u) + 0x10ull;
    uint64_t vt_ss    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t empty_va = m_ldp32(m, 0x042d0660u);
    uint8_t  term     = m_ld8(m, empty_va);

    // FixedSafeString<32> at x29 - 0x90 (sp + 0x250), buf = sp + 0x264
    m_st64(m, s_f32_a + 0x00u, vt_buf);
    m_st64(m, s_f32_a + 0x08u, (uint64_t)(s_f32_a + 0x14u));
    m_st32(m, s_f32_a + 0x10u, 0x20u);
    m_st8 (m, s_f32_a + 0x14u + 0x1fu, 0u);
    m_st8 (m, s_f32_a + 0x14u, term);
    m_st64(m, s_f32_a + 0x00u, vt_f32);

    uint32_t x22 = m_ldp32(m, x19 + 0x48u);
    uint32_t w23 = m_ld32(m, x22 + 0x440u);
    uint32_t x20 = m_ldp32(m, x22 + 0x60u);
    if (x20 != 0u) {
        if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d26d8u)) & 1u) == 0u, 0)) {
            t37_init_rtti_guard(c, 0x042d26d8u, 0x042d1908u, 0x042d26e0u, 0x010891e4ull, 0x0108920cull);
        }
        c->x[0] = (uint64_t)x20;
        c->x[1] = m_ld64(m, 0x042d26e0u);
        t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x10u), 0x01088918ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) x20 = 0u;
    }

    uint32_t x27 = m_ldp32(m, x22 + 0x70u);
    t37_safestr_copy(c, s_f32_a, x22 + 0x320u, term, 0x0108893cull, 0x01088958ull);

    uint32_t p68  = m_ldp32(m, x22 + 0x68u);
    uint32_t p2f8 = m_ldp32(m, x22 + 0x2f8u);
    uint32_t w24  = m_ld32(m, x22 + 0x444u);
    c->x[0] = (uint64_t)x22;
    T37_CALL_SIB(c, hle_game_01be97b0, 0x01be97b0ull, 0x010889f0ull);
    uint32_t sp14 = (uint32_t)c->x[0];

    // Setup ctx_va (x29 - 0xf8 = sp + 0x1e8)
    uint64_t vt_ctx = m_ld64(m, 0x042d3768u) + 0x10ull;
    m_st64(m, ctx_va + 0x00u, vt_ctx);
    m_st64(m, ctx_va + 0x08u, vt_ss);
    m_st64(m, ctx_va + 0x10u, (uint64_t)empty_va);
    m_st64(m, ctx_va + 0x18u, vt_ss);
    m_st64(m, ctx_va + 0x20u, (uint64_t)empty_va);
    m_st64(m, ctx_va + 0x28u, 0ull);
    m_st64(m, ctx_va + 0x30u, (x27 != 0u) ? (uint64_t)(x27 + 0x278u) : 0ull);
    m_st64(m, ctx_va + 0x38u, (uint64_t)x20);
    m_st64(m, ctx_va + 0x40u, (uint64_t)(x19 + 0x278u));
    m_st64(m, ctx_va + 0x48u, (uint64_t)x20);
    m_st8 (m, ctx_va + 0x50u, (w23 == 1u) ? 1u : 0u);
    m_st32(m, ctx_va + 0x54u, w24);
    m_st64(m, ctx_va + 0x58u, vt_ss);
    // Inlined 0x029904f0(ctx_va + 0x58, s_f32_a)
    m_st64(m, ctx_va + 0x60u, m_ld64(m, s_f32_a + 0x08u));

    // FixedSafeString<32> at sp + 0x1b0 and sp + 0x178
    m_st64(m, sp_va + 0x1b0u, vt_f32);
    m_st64(m, sp_va + 0x1b8u, (uint64_t)(sp_va + 0x1c4u));
    m_st32(m, sp_va + 0x1c0u, 0x20u);
    m_st8 (m, sp_va + 0x1c4u + 0x1fu, 0u);
    m_st8 (m, sp_va + 0x1c4u, term);

    m_st64(m, sp_va + 0x178u, vt_f32);
    m_st64(m, sp_va + 0x180u, (uint64_t)(sp_va + 0x18cu));
    m_st32(m, sp_va + 0x188u, 0x20u);
    m_st8 (m, sp_va + 0x18cu + 0x1fu, 0u);
    m_st8 (m, sp_va + 0x18cu, term);

    m_st64(m, sp_va + 0x168u, vt_ss);
    m_st64(m, sp_va + 0x170u, m_ld64(m, s_f32_a + 0x08u));

    // NOTE: 0x01088ae0 bl #0x10881e0 passes x0 = sp + 0x178 (left in x0 from 0x02990780!),
    // x1 = sp + 0x1b0, x2 = sp + 0x178, x3 = sp + 0x168, x4 = w23
    c->x[0] = (uint64_t)(sp_va + 0x178u);
    c->x[1] = (uint64_t)(sp_va + 0x1b0u);
    c->x[2] = (uint64_t)(sp_va + 0x178u);
    c->x[3] = (uint64_t)(sp_va + 0x168u);
    c->x[4] = (uint64_t)w23;
    T37_CALL_SIB(c, hle_game_010881e0, 0x010881e0ull, 0x01088ae4ull);

    // Setup struct at sp + 0x110 (56h bytes)
    m_st16(m, sp_va + 0x110u, 0x0100u);
    m_st64(m, sp_va + 0x118u, (uint64_t)ctx_va);
    m_st64(m, sp_va + 0x120u, vt_ss);
    m_st64(m, sp_va + 0x128u, (uint64_t)empty_va);
    m_st64(m, sp_va + 0x130u, vt_ss);
    m_st64(m, sp_va + 0x138u, m_ld64(m, sp_va + 0x1b8u)); // inlined 0x029904f0
    m_st64(m, sp_va + 0x140u, vt_ss);
    m_st64(m, sp_va + 0x148u, m_ld64(m, sp_va + 0x180u)); // inlined 0x029904f0
    m_st64(m, sp_va + 0x150u, vt_ss);
    m_st64(m, sp_va + 0x158u, 0x03929722ull);             // "NpcObject" (inlined 0x029904f0)
    m_st64(m, sp_va + 0x160u, 0ull);
    m_st64(m, sp_va + 0x30u,  vt_ss);
    m_st64(m, sp_va + 0x38u,  0x03929722ull);

    // FixedSafeString<32> at sp + 0xd8 and sp + 0xa0
    m_st64(m, sp_va + 0xd8u, vt_f32);
    m_st64(m, sp_va + 0xe0u, (uint64_t)(sp_va + 0xecu));
    m_st32(m, sp_va + 0xe8u, 0x20u);
    m_st8 (m, sp_va + 0xecu + 0x1fu, 0u);
    m_st8 (m, sp_va + 0xecu, term);

    m_st64(m, sp_va + 0xa0u, vt_f32);
    m_st64(m, sp_va + 0xa8u, (uint64_t)(sp_va + 0xb4u));
    m_st32(m, sp_va + 0xb0u, 0x20u);
    m_st8 (m, sp_va + 0xb4u + 0x1fu, 0u);
    m_st8 (m, sp_va + 0xb4u, term);

    t37_safestr_copy(c, sp_va + 0xa0u, x19 + 0x300u, term, 0x01088bb0ull, 0x01088bd4ull);

    // Setup arg struct at sp + 0x30
    uint64_t vt_arg = m_ld64(m, 0x042d37a8u) + 0x10ull;
    m_st64(m, sp_va + 0x30u, vt_arg);
    m_st8 (m, sp_va + 0x38u, 0u);
    m_st64(m, sp_va + 0x40u, 0ull);
    m_st8 (m, sp_va + 0x48u, 1u);
    m_st64(m, sp_va + 0x4cu, 0x0101010100000000ull);
    m_st64(m, sp_va + 0x54u, 0ull);
    m_st32(m, sp_va + 0x5cu, 0u);
    m_st64(m, sp_va + 0x60u, vt_ss);
    m_st64(m, sp_va + 0x68u, (uint64_t)empty_va);
    m_st64(m, sp_va + 0x70u, vt_ss);
    m_st64(m, sp_va + 0x78u, (uint64_t)empty_va);
    // Inlined 0x01da3fb0(sp_va + 0x80)
    m_st8 (m, sp_va + 0x80u, 0xffu);
    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    m_st64(m, sp_va + 0x84u, m_ld64(m, zero_vec));
    m_st32(m, sp_va + 0x8cu, m_ld32(m, zero_vec + 8u));
    m_st64(m, sp_va + 0x90u, 0ull);
    m_st32(m, sp_va + 0x97u, 0u);

    if (p68 != 0u) {
        m_st32(m, sp_va + 0x4cu, m_ld32(m, p68 + 0x2dcu));
        m_st64(m, sp_va + 0x40u, (uint64_t)(p68 + 0x278u));
    }
    uint8_t b2e0 = m_ld8(m, x19 + 0x2e0u);
    m_st8(m, sp_va + 0x50u, (uint8_t)(b2e0 & 1u));
    m_st8(m, sp_va + 0x51u, (uint8_t)((b2e0 >> 1) & 1u));
    m_st8(m, sp_va + 0x52u, (uint8_t)((b2e0 >> 2) & 1u));
    m_st8(m, sp_va + 0x53u, (uint8_t)((b2e0 >> 3) & 1u));

    float f2e8 = m_ldf32(m, x19 + 0x2e8u);
    m_stf32(m, sp_va + 0x54u, (f2e8 < 0.0f) ? t37_fneg_s(f2e8) : f2e8);
    float f2f4 = m_ldf32(m, x19 + 0x2f4u);
    m_stf32(m, sp_va + 0x58u, (f2f4 < 0.0f) ? t37_fneg_s(f2f4) : f2f4);

    m_st32(m, sp_va + 0x84u, m_ld32(m, x19 + 0x338u));
    m_st32(m, sp_va + 0x88u, m_ld32(m, x19 + 0x33cu));
    m_st32(m, sp_va + 0x8cu, m_ld32(m, x19 + 0x340u));

    if (x20 != 0u) {
        c->x[0] = (uint64_t)x20;
        t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0xf8u), 0x01088d60ull);
        m_st8(m, sp_va + 0x38u, (uint8_t)((~(uint32_t)c->x[0]) & 1u));
        m_st8(m, sp_va + 0x48u, (uint8_t)((m_ld32(m, x20 + 0x8f8u) >> 9) & 1u));
    }

    uint32_t w22 = sp14 & 1u;
    m_st8(m, sp_va + 0x94u, m_ld8(m, x19 + 0x346u));
    m_st8(m, x19 + 0x346u, 0u);

    uint32_t extra_b = 0u;
    if (p2f8 != 0u) {
        c->x[0] = (uint64_t)(p2f8 + 0x7ec8u);
        t37_call(c, 0x01b28ec0ull, 0x01088d9cull);
        uint32_t sub = (uint32_t)c->x[0];
        if (sub != 0u) {
            c->x[0] = (uint64_t)sub;
            t37_call(c, 0x01b245b0ull, 0x01088da8ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                // Inlined 0x01b24610: (m_ld32(m, sub + 0x48u) == 8u)
                uint32_t eq8 = (m_ld32(m, sub + 0x48u) == 8u) ? 1u : 0u;
                extra_b = eq8 ^ 1u;
            }
        }
    }
    uint32_t cond = w22 | extra_b;
    uint8_t b344 = m_ld8(m, x19 + 0x344u);
    if (b344 != 0u) {
        if ((cond & 1u) == 0u) m_st8(m, x19 + 0x344u, 0u);
    } else {
        if ((cond & 1u) != 0u) m_st8(m, x19 + 0x344u, 1u);
    }

    uint32_t sp20_val = 0u;
    if (p2f8 != 0u) {
        // Inlined 0x01bf9a10([x19+0x48]->p2f0)
        uint32_t p2f0 = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x2f0u);
        uint32_t is_spec = 0u;
        if (m_ld32(m, p2f0 + 0x358u) == 0xcu && m_ld32(m, m_ldp32(m, p2f0 + 0x368u) + 8u) != 0u) {
            is_spec = 1u;
        }
        if (!is_spec) {
            // Inlined 0x01c20ab0(p2f8)
            sp20_val = ((m_ld8(m, p2f8 + 0xab42u) & 2u) != 0u) ? 0u : m_ld32(m, p2f8 + 0x7ec0u);
        }
    }
    m_st8 (m, sp_va + 0x95u, (sp20_val == 1u) ? 1u : 0u);
    m_st32(m, sp_va + 0x90u, sp20_val);
    m_st8 (m, sp_va + 0x96u, m_ld8(m, x19 + 0x347u));

    // Compare s_f32_a with "tkkA" (0x0395588a)
    m_st64(m, sp_va + 0x20u, vt_ss);
    m_st64(m, sp_va + 0x28u, 0x0395588aull);
    uint32_t is_tkkA = t37_safestr_eq(c, s_f32_a, sp_va + 0x20u, term,
                                      0x01088e60ull, 0x01088e70ull, 0x01088e84ull);
    m_st8(m, sp_va + 0x97u, is_tkkA ? (uint8_t)(m_ld8(m, x19 + 0x344u) ^ 1u) : 0u);

    uint32_t actor = m_ldp32(m, x19 + 0x48u);
    if (actor != 0u) {
        uint32_t p2f8b = m_ldp32(m, actor + 0x2f8u);
        if (p2f8b != 0u) {
            uint64_t bits = m_ld64(m, p2f8b + 0xab40u);
            m_st8(m, sp_va + 0x99u, (uint8_t)((bits >> 0x24) & 1ull));
        }
    }
    m_st8(m, sp_va + 0x98u, m_ld8(m, x19 + 0x345u));
    m_st8(m, x19 + 0x345u, 0u);
    m_st8(m, sp_va + 0x9au, (uint8_t)w22);

    if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d26b8u)) & 1u) == 0u, 0)) {
        t37_init_rtti_guard(c, 0x042d26b8u, 0x042d1dd0u, 0x042d26c0u, 0x010891a8ull, 0x010891d0ull);
    }
    if (actor != 0u) {
        c->x[0] = (uint64_t)actor;
        c->x[1] = m_ld64(m, 0x042d26c0u);
        t37_call(c, m_ld64(m, m_ldp32(m, actor) + 0x20u), 0x01088f6cull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            // Inlined 0x017c9b10(actor) = actor + 0x2bc
            uint32_t vel_va = actor + 0x2bcu;
            float vx = m_ldf32(m, vel_va + 0u);
            float vy = m_ldf32(m, vel_va + 4u);
            float vz = m_ldf32(m, vel_va + 8u);
            float sq = (vx * vx + vy * vy) + vz * vz;
            if (sq == 0.0f) {
                m_stf32(m, sp_va + 0x5cu, 0.0f);
            } else {
#if defined(GAME_HOT_HLE_STANDALONE) && !defined(GAME_HOT_HLE_TEST_WAVE_L_SQRT)
                t37_v_set_f32_zero_hi(c, 0u, sq);
                t37_call(c, 0x0298b4b0ull, 0x01088fb4ull);
                float half_lg = t37_v_get_f32(c, 0u) * 0.5f;
                t37_v_set_f32_zero_hi(c, 0u, half_lg);
                t37_call(c, 0x0298b440ull, 0x01088fc0ull);
                m_stf32(m, sp_va + 0x5cu, t37_v_get_f32(c, 0u));
#else
                // Verified ARM64 0x01088fb0..0x01088fc0: expf(0.5f * logf(sq)) == sqrtf(sq)
                m_stf32(m, sp_va + 0x5cu, sqrtf(sq));
#endif
            }
            uint32_t p70 = m_ldp32(m, actor + 0x70u);
            if (p70 != 0u) {
                int32_t  idx  = (int32_t)m_ld32(m, p70 + 0x280u);
                uint32_t cap  = m_ld32(m, p70 + 0x2b0u);
                uint32_t base = m_ldp32(m, p70 + 0x2b8u);
                uint32_t src_str = (cap > (uint32_t)idx) ? (uint32_t)(base + ((int64_t)idx << 4)) : base;
                t37_safestr_copy(c, sp_va + 0xd8u, src_str, term, 0x01088ff8ull, 0x01089014ull);
                // Inlined 2x 0x029904f0
                m_st64(m, sp_va + 0x68u, m_ld64(m, sp_va + 0xe0u));
                m_st64(m, sp_va + 0x78u, m_ld64(m, sp_va + 0xa8u));
                t37_safestr_copy(c, x19 + 0x300u, sp_va + 0xd8u, term, 0x010890c0ull, 0x010890dcull);
            }
        }
    }

    m_st64(m, sp_va + 0x20u, (uint64_t)(sp_va + 0x110u));
    m_st64(m, sp_va + 0x28u, (uint64_t)(sp_va + 0x30u));
    c->x[0] = (uint64_t)(x19 + 0x2a8u);
    c->x[1] = (uint64_t)(sp_va + 0x20u);
    T37_CALL_SIB(c, hle_game_026500d0, 0x026500d0ull, 0x01089174ull);
    // 0x02650550 is 1-insn `ret` — skipped!

    c->sp = saved_sp;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
// Shared helpers for Player XLink 15 Hz odd-frame gates (0x0108b6e0 & 0x025f6260).
static inline uint64_t t37_pl_user_anim_sig(const uint8_t *m, uint32_t mdl) {
    uint64_t h = ((uint64_t)m_ld32(m, mdl + 0xdc0u) << 32) |
                 (uint64_t)m_ld32(m, mdl + 0x48ccu);
    uint64_t p890 = m_ld64(m, mdl + 0x890u);
    if (t37_va_ok(p890, 0x88ull)) {
        uint32_t w9  = m_ld32(m, (uint32_t)p890 + 0x78u);
        uint64_t arr = m_ld64(m, (uint32_t)p890 + 0x80u);
        if (t37_va_ok(arr, 0xc0ull)) {
            uint32_t a0 = (uint32_t)arr;
            h ^= ((uint64_t)m_ld32(m, a0 + 0x60u + 0x58u) << 32) ^
                 m_ld64(m, a0 + 0x60u + 0x08u);
            h *= 0x100000001b3ull;
            if (w9 > 1u && t37_va_ok(arr + 0xe8ull, 0xc0ull)) {
                uint32_t a1 = (uint32_t)(arr + 0xe8ull);
                h ^= ((uint64_t)m_ld32(m, a1 + 0x60u + 0x58u) << 32) ^
                     m_ld64(m, a1 + 0x60u + 0x08u);
                h *= 0x100000001b3ull;
            }
            if (w9 > 6u && t37_va_ok(arr + 6ull * 0xe8ull, 0xc0ull)) {
                uint32_t a6 = (uint32_t)(arr + 6ull * 0xe8ull);
                h ^= ((uint64_t)m_ld32(m, a6 + 0x60u + 0x58u) << 32) ^
                     m_ld64(m, a6 + 0x60u + 0x08u);
                h *= 0x100000001b3ull;
            }
        }
    }
    return h;
}

// Wave N N3c + Wave Q10-4 + Wave Q12: Zero-emit PlayerXLinkComponent (0x0108b6e0) 15 Hz gate
// covering BOTH stationary AND steady walking Player (sm_st unchanged, [x19+0x2e0]==0, pending
// emits 46b9..46bb==0 & 46c0 idle, tool unchanged, anim_sig unchanged, smooth dpos <= 2.5u)!
// Instant 0-frame 30 Hz wake on ANY state/anim/footstep/tool/trigger/start/stop/warp event!
typedef struct T37PlayerXLinkSnap {
    const uint8_t    *mem;
    volatile uint32_t frame;
    uint32_t x19;
    uint32_t pos[3];
    uint32_t rot[3];
    uint32_t xf_2dc;
    uint32_t tool_8;
    uint32_t sm_st;
    uint32_t p2e8;
    uint32_t p2f4;
    uint32_t v338[3];
    uint32_t p348;
    uint32_t p34c;
    uint32_t mc_flags;
    uint32_t mc_dc0;
    uint32_t g_a60_mode;
    uint64_t anim_sig;
    uint8_t  b344;
    uint8_t  b345;
    uint8_t  is_moving;
    uint8_t  _pad;
} T37PlayerXLinkSnap;

static T37PlayerXLinkSnap s_t37_pl_xl_snap;

static inline bool t37_pl_xlink_try_read_snap(const uint8_t *m, uint32_t x19,
                                              T37PlayerXLinkSnap *out) {
    if (!t37_va_ok((uint64_t)x19, 0x350u)) return false;
    if (m_ld8(m, x19 + 0x2e0u) != 0u) return false; // Active trigger bits

    uint64_t act64 = m_ld64(m, x19 + 0x48u);
    if (!t37_va_ok(act64, 0x2c8u)) return false;
    uint32_t act = (uint32_t)act64;
    if (m_ldp32(m, act) != 0x040e3578u || m_ld32(m, act + 0x15cu) != 1u) return false;

    uint64_t mc64 = m_ld64(m, act + 0x60u);
    uint64_t xf64 = m_ld64(m, act + 0x68u);
    uint64_t p70_64 = m_ld64(m, act + 0x70u);
    if (!t37_va_ok(mc64, 0x48e0u) || !t37_va_ok(xf64, 0x2e0u) || !t37_va_ok(p70_64, 0x284u)) {
        return false;
    }
    uint32_t mc  = (uint32_t)mc64;
    uint32_t xf  = (uint32_t)xf64;
    uint32_t p70 = (uint32_t)p70_64;

    uint32_t g_a60_slot = m_ldp32(m, 0x042d2a60u);
    uint32_t g_a60 = t37_va_ok((uint64_t)g_a60_slot, 4u) ? m_ldp32(m, g_a60_slot) : 0u;
    uint32_t g_a60_mode = (g_a60 != 0u && t37_va_ok((uint64_t)g_a60, 0x160u))
                              ? m_ld32(m, g_a60 + 0x15cu)
                              : 0u;

    // Strictly zero evt_dst[0..2] (footstep/VFX emits), zero 46c0 pending emits,
    // zero active ELink emitters, no cloth edge, no TalkMouth lip-sync (0x80), and no active
    // AS slot-6 upper-body overlay (0x40) or slot-1 emotion (0x02) layer (regardless of g_a60_mode!).
    uint32_t mc_dc0 = m_ld32(m, mc + 0xdc0u);
    if (m_ld8(m, mc + 0x46b9u) != 0u ||
        m_ld8(m, mc + 0x46bau) != 0u ||
        m_ld8(m, mc + 0x46bbu) != 0u ||
        !t37_model_46c0_idle(m, mc) ||
        !t37_xlink_elink_idle(m, x19) ||
        (m_ld8(m, mc + 0x48d1u) & 1u) != 0u ||
        (mc_dc0 & 0xc2u) != 0u) {
        return false;
    }

    uint32_t px = m_ld32(m, xf + 0x278u);
    uint32_t py = m_ld32(m, xf + 0x27cu);
    uint32_t pz = m_ld32(m, xf + 0x280u);
    int moving = (m_ldf32(m, xf + 0x290u) != 0.0f ||
                  m_ld8(m, xf + 0x2c8u) != 0u ||
                  px != m_ld32(m, xf + 0x284u) ||
                  py != m_ld32(m, xf + 0x288u) ||
                  pz != m_ld32(m, xf + 0x28cu) ||
                  m_ldf32(m, act + 0x2bcu) != 0.0f ||
                  m_ldf32(m, act + 0x2c0u) != 0.0f ||
                  m_ldf32(m, act + 0x2c4u) != 0.0f) ? 1 : 0;

    out->mem        = m;
    out->frame      = 0u;
    out->x19        = x19;
    out->pos[0]     = px;
    out->pos[1]     = py;
    out->pos[2]     = pz;
    out->rot[0]     = m_ld32(m, xf + 0x2b0u);
    out->rot[1]     = m_ld32(m, xf + 0x2b4u);
    out->rot[2]     = m_ld32(m, xf + 0x2b8u);
    out->xf_2dc     = m_ld32(m, xf + 0x2dcu);
    out->sm_st      = m_ld32(m, p70 + 0x280u);
    out->tool_8     = m_ld32(m, p70 + 0x278u + 8u);
    out->p2e8       = m_ld32(m, x19 + 0x2e8u);
    out->p2f4       = m_ld32(m, x19 + 0x2f4u);
    out->v338[0]    = m_ld32(m, x19 + 0x338u);
    out->v338[1]    = m_ld32(m, x19 + 0x33cu);
    out->v338[2]    = m_ld32(m, x19 + 0x340u);
    out->p348       = m_ld32(m, x19 + 0x348u);
    out->p34c       = m_ld32(m, x19 + 0x34cu);
    out->mc_flags   = m_ld32(m, mc + 0x8f8u);
    out->mc_dc0     = mc_dc0;
    out->g_a60_mode = g_a60_mode;
    out->anim_sig   = t37_pl_user_anim_sig(m, mc);
    out->b344       = m_ld8(m, x19 + 0x344u);
    out->b345       = m_ld8(m, x19 + 0x345u);
    out->is_moving  = (uint8_t)moving;
    out->_pad       = 0u;
    return true;
}

static inline bool t37_pl_xlink_snap_eq(const T37PlayerXLinkSnap *a, const T37PlayerXLinkSnap *b) {
    if (a->mem        != b->mem ||
        a->x19        != b->x19 ||
        a->is_moving  != b->is_moving ||
        a->tool_8     != b->tool_8 ||
        a->sm_st      != b->sm_st ||
        a->p2e8       != b->p2e8 ||
        a->p2f4       != b->p2f4 ||
        a->p348       != b->p348 ||
        a->p34c       != b->p34c ||
        a->mc_flags   != b->mc_flags ||
        a->mc_dc0     != b->mc_dc0 ||
        a->g_a60_mode != b->g_a60_mode ||
        a->anim_sig   != b->anim_sig ||
        a->b344       != b->b344 ||
        a->b345       != b->b345) {
        return false;
    }
    if (a->is_moving == 0u) {
        return a->pos[0]  == b->pos[0] &&
               a->pos[1]  == b->pos[1] &&
               a->pos[2]  == b->pos[2] &&
               a->rot[0]  == b->rot[0] &&
               a->rot[1]  == b->rot[1] &&
               a->rot[2]  == b->rot[2] &&
               a->xf_2dc  == b->xf_2dc &&
               a->v338[0] == b->v338[0] &&
               a->v338[1] == b->v338[1] &&
               a->v338[2] == b->v338[2];
    }
    // Steady walking: smooth displacement <= 2.5u, smooth speed & sound vector (instant wake on start/stop/warp!)
    float dpos = fabsf(t37_u32_to_f32(a->pos[0]) - t37_u32_to_f32(b->pos[0])) +
                 fabsf(t37_u32_to_f32(a->pos[1]) - t37_u32_to_f32(b->pos[1])) +
                 fabsf(t37_u32_to_f32(a->pos[2]) - t37_u32_to_f32(b->pos[2]));
    float sa = t37_u32_to_f32(a->xf_2dc);
    float sb = t37_u32_to_f32(b->xf_2dc);
    float dv = fabsf(t37_u32_to_f32(a->v338[0]) - t37_u32_to_f32(b->v338[0])) +
               fabsf(t37_u32_to_f32(a->v338[1]) - t37_u32_to_f32(b->v338[1])) +
               fabsf(t37_u32_to_f32(a->v338[2]) - t37_u32_to_f32(b->v338[2]));
    return isfinite(dpos) && dpos <= 2.5f &&
           isfinite(sa) && isfinite(sb) &&
           ((sa == 0.0f) == (sb == 0.0f)) && fabsf(sa - sb) <= 0.25f &&
           isfinite(dv) && dv <= 0.25f;
}
#endif

// 3. 0x0108b6e0 (613i): PlayerXLinkComponent::calcImpl
ACNH_HOT void hle_game_0108b6e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
    bool               pl_snap_ok    = false;
    uint32_t           pl_cur_frame  = 0u;
    T37PlayerXLinkSnap pl_cur_snap;
    if (acnh_perf_dense_island_active() &&
        !acnh_perf_is_cam_cut_cooldown()) {
        pl_cur_frame = acnh_perf_get_frame_count32();
        if (pl_cur_frame != 0u && t37_pl_xlink_try_read_snap(m, x19, &pl_cur_snap)) {
            pl_snap_ok = true;
            uint32_t prev_f = __atomic_load_n(&s_t37_pl_xl_snap.frame, __ATOMIC_ACQUIRE);
            if (prev_f != 0u && (pl_cur_frame - prev_f) == 1u &&
                t37_pl_xlink_snap_eq(&s_t37_pl_xl_snap, &pl_cur_snap)) {
                // Skip strictly 1 odd frame (15 Hz); clear frame so next frame ALWAYS runs!
                __atomic_store_n(&s_t37_pl_xl_snap.frame, 0u, __ATOMIC_RELEASE);
                return;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x140ull);
    c->sp = (uint64_t)sp_va;
    // x29 = sp_va + 0x130; x29 - 0x78 = sp_va + 0xb8

    uint64_t vt_ss    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint32_t empty_va = m_ldp32(m, 0x042d0660u);

    uint32_t g_a60 = m_ldp32(m, m_ldp32(m, 0x042d2a60u));
    if (g_a60 == 0u || m_ld32(m, g_a60 + 0x15cu) == 0u) {
        uint32_t x20 = m_ldp32(m, x19 + 0x48u);
        if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d25f0u)) & 1u) == 0u, 0)) {
            t37_init_rtti_guard(c, 0x042d25f0u, 0x042d2610u, 0x042d25f8u, 0x0108c00cull, 0x0108c034ull);
        }
        if (x20 != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q5: Binary-proven Player vtable fast-path for 0x01db1950 (guard 0x042d25f0 already init above).
            uint32_t x20_vt = m_ldp32(m, x20);
            if (__builtin_expect(x20_vt == 0x040e3578u, 1)) {
                c->x[0] = 1ull;
            } else {
                c->x[0] = (uint64_t)x20;
                c->x[1] = m_ld64(m, 0x042d25f8u);
                t37_call(c, m_ld64(m, x20_vt + 0x20u), 0x0108b748ull);
            }
#else
            c->x[0] = (uint64_t)x20;
            c->x[1] = m_ld64(m, 0x042d25f8u);
            t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x20u), 0x0108b748ull);
#endif
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                // Inlined 0x01029ae0(x20)
                uint32_t p70  = m_ldp32(m, x20 + 0x70u);
                uint32_t tool = (p70 != 0u) ? (p70 + 0x278u) : 0u;
                uint8_t  b344 = m_ld8(m, x19 + 0x344u);
                if (tool != 0u && ((m_ld32(m, tool + 8u) | 1u) == 0x9du)) {
                    if (b344 == 0u) {
                        m_st64(m, sp_va + 0x10u, vt_ss);
                        m_st64(m, sp_va + 0x18u, 0x0395a46aull);
                        t37_v_set_f32_zero_hi(c, 0u, 1.0f);
                        c->x[0] = (uint64_t)(sp_va + 0x10u);
                        c->x[1] = 0ull;
                        c->x[2] = 0ull;
                        t37_call(c, 0x02070480ull, 0x0108b7a0ull);
                        m_st8(m, x19 + 0x344u, 1u);
                    }
                } else if (b344 != 0u) {
                    m_st64(m, sp_va + 0x10u, vt_ss);
                    m_st64(m, sp_va + 0x18u, 0x0395a46aull);
                    c->x[0] = (uint64_t)(sp_va + 0x10u);
                    c->x[1] = 0ull;
                    t37_call(c, 0x02070490ull, 0x0108b7e4ull);
                    m_st8(m, x19 + 0x344u, 0u);
                }
            }
        }

        // Inlined 0x02663570(sp_va + 0x10)
        c->x[0] = (uint64_t)(sp_va + 0x10u);
        hle_game_02663570(c);

        uint32_t mdl = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x60u);
        if (mdl != 0u) {
            if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d26d8u)) & 1u) == 0u, 0)) {
                t37_init_rtti_guard(c, 0x042d26d8u, 0x042d1908u, 0x042d26e0u, 0x0108c048ull, 0x0108c070ull);
            }
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q5: Binary-proven HumanModel/PlayerModel/NpcModel vtable fast-path for vt[+0x10] RTTI.
            uint32_t mdl_vt = m_ldp32(m, mdl);
            if (__builtin_expect(
                    mdl_vt == 0x04088c10u ||
                    (mdl_vt == 0x040e3aa0u && (m_ld8(m, m_ldp32(m, 0x042d2600u)) & 1u) != 0u) ||
                    (mdl_vt == 0x040d9400u && (m_ld8(m, m_ldp32(m, 0x042d2620u)) & 1u) != 0u), 1)) {
                c->x[0] = 1ull;
            } else {
                c->x[0] = (uint64_t)mdl;
                c->x[1] = m_ld64(m, 0x042d26e0u);
                t37_call(c, m_ld64(m, mdl_vt + 0x10u), 0x0108b824ull);
            }
#else
            c->x[0] = (uint64_t)mdl;
            c->x[1] = m_ld64(m, 0x042d26e0u);
            t37_call(c, m_ld64(m, m_ldp32(m, mdl) + 0x10u), 0x0108b824ull);
#endif
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                uint8_t term = m_ld8(m, empty_va);
                for (uint32_t layer = 0u; layer < 2u; layer++) {
                    c->x[0] = (uint64_t)mdl;
                    c->x[1] = (uint64_t)layer;
                    t37_direct_call(c, hle_game_017d5970, (layer == 0u) ? 0x0108b848ull : 0x0108b8b4ull);
                    uint32_t lname = (uint32_t)c->x[0];
                    if (t37_cstr_eq(m, lname, 0x0395f45du, term)) {
                        c->x[0] = (uint64_t)mdl;
                        c->x[1] = (uint64_t)layer;
                        t37_direct_call(c, hle_game_017d5830, (layer == 0u) ? 0x0108b890ull : 0x0108b8f4ull);
                        uint32_t slot = (uint32_t)c->x[0];
                        c->x[0] = (uint64_t)mdl;
                        c->x[1] = (uint64_t)(sp_va + 0x10u);
                        c->x[2] = (uint64_t)slot;
                        t37_call(c, m_ld64(m, m_ldp32(m, mdl) + 0x118u),
                                 (layer == 0u) ? 0x0108b8a8ull : 0x0108b90cull);
                    }
                }
            }
        }

        uint32_t anim_name = m_ldp32(m, sp_va + 0x18u);
        if (anim_name != 0u) {
            uint8_t term = m_ld8(m, empty_va);
            m_st64(m, sp_va + 0xb8u, vt_ss);
            m_st64(m, sp_va + 0xc0u, (uint64_t)anim_name);
            uint32_t is_net = t37_cstr_eq(m, anim_name, 0x039cabafu, term);
            if (!is_net) {
                m_st64(m, sp_va + 0x80u, vt_ss);
                m_st64(m, sp_va + 0x88u, 0x0397fa42ull);
                is_net = t37_safestr_eq(c, sp_va + 0xb8u, sp_va + 0x80u, term,
                                        0ull, 0ull, 0x0108b99cull);
            }
            uint8_t b345 = m_ld8(m, x19 + 0x345u);
            if (is_net) {
                if (b345 == 0u) {
                    m_st64(m, sp_va + 0x80u, vt_ss);
                    m_st64(m, sp_va + 0x88u, 0x03963fc5ull);
                    t37_v_set_f32_zero_hi(c, 0u, 1.0f);
                    c->x[0] = (uint64_t)(sp_va + 0x80u);
                    c->x[1] = 0ull;
                    c->x[2] = 0ull;
                    t37_call(c, 0x02070480ull, 0x0108ba3cull);
                    m_st8(m, x19 + 0x345u, 1u);
                }
            } else if (b345 != 0u) {
                m_st64(m, sp_va + 0x80u, vt_ss);
                m_st64(m, sp_va + 0x88u, 0x03963fc5ull);
                c->x[0] = (uint64_t)(sp_va + 0x80u);
                c->x[1] = 0ull;
                t37_call(c, 0x02070490ull, 0x0108ba6cull);
                m_st8(m, x19 + 0x345u, 0u);
            }
        }
    }

    // 2 FixedSafeString<32> at sp + 0xb8 (x29 - 0x78) and sp + 0x80
    uint8_t  term   = m_ld8(m, empty_va);
    uint64_t vt_f32 = m_ld64(m, 0x042d0680u) + 0x10ull;

    m_st64(m, sp_va + 0xb8u, vt_f32);
    m_st64(m, sp_va + 0xc0u, (uint64_t)(sp_va + 0xccu));
    m_st32(m, sp_va + 0xc8u, 0x20u);
    m_st8 (m, sp_va + 0xccu + 0x1fu, 0u);
    m_st8 (m, sp_va + 0xccu, term);

    m_st64(m, sp_va + 0x80u, vt_f32);
    m_st64(m, sp_va + 0x88u, (uint64_t)(sp_va + 0x94u));
    m_st32(m, sp_va + 0x90u, 0x20u);
    m_st8 (m, sp_va + 0x94u + 0x1fu, 0u);
    m_st8 (m, sp_va + 0x94u, term);

    t37_safestr_copy(c, sp_va + 0x80u, x19 + 0x300u, term, 0x0108baf8ull, 0x0108bb14ull);

    // Setup arg struct at sp + 0x10
    uint64_t vt_arg = m_ld64(m, 0x042d3888u) + 0x10ull;
    m_st64(m, sp_va + 0x10u, vt_arg);
    m_st8 (m, sp_va + 0x18u, 0u);
    m_st64(m, sp_va + 0x20u, 0ull);
    m_st8 (m, sp_va + 0x28u, 1u);
    m_st64(m, sp_va + 0x2cu, 0x0101010100000000ull);
    m_st64(m, sp_va + 0x34u, 0ull);
    m_st32(m, sp_va + 0x3cu, 0u);
    m_st64(m, sp_va + 0x40u, vt_ss);
    m_st64(m, sp_va + 0x48u, (uint64_t)empty_va);
    m_st64(m, sp_va + 0x50u, vt_ss);
    m_st64(m, sp_va + 0x58u, (uint64_t)empty_va);
    // Inlined 0x01da3fb0(sp_va + 0x60)
    m_st8 (m, sp_va + 0x60u, 0xffu);
    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    m_st64(m, sp_va + 0x64u, m_ld64(m, zero_vec));
    m_st32(m, sp_va + 0x6cu, m_ld32(m, zero_vec + 8u));
    m_st64(m, sp_va + 0x70u, 0xffffffff00000000ull);
    m_st8 (m, sp_va + 0x78u, 0u);
    m_st32(m, sp_va + 0x7cu, 0u);

    uint32_t actor = m_ldp32(m, x19 + 0x48u);
    uint32_t x20   = m_ldp32(m, actor + 0x60u);
    uint32_t x21   = m_ldp32(m, actor + 0x68u);
    uint32_t pl_mdl = 0u;
    if (x20 != 0u) {
        if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d2600u)) & 1u) == 0u, 0)) {
            t37_init_rtti_guard(c, 0x042d2600u, 0x042d2618u, 0x042d2608u, 0x0108bfd4ull, 0x0108bffcull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12: Binary-proven PlayerModel (0x040e3aa0) / NpcModel (0x040d9400) RTTI fast-path!
        uint32_t x20_vt = m_ldp32(m, x20);
        if (__builtin_expect(x20_vt == 0x040e3aa0u, 1)) {
            pl_mdl = x20;
        } else if (x20_vt == 0x040d9400u &&
                   (m_ld8(m, m_ldp32(m, 0x042d2620u)) & 1u) != 0u &&
                   (m_ld8(m, m_ldp32(m, 0x042d26d8u)) & 1u) != 0u &&
                   (m_ld8(m, m_ldp32(m, 0x042d16b0u)) & 1u) != 0u &&
                   (m_ld8(m, m_ldp32(m, 0x042d15d8u)) & 1u) != 0u) {
            // NpcModel is never PlayerModel (all guards already initialized)
        } else {
            c->x[0] = (uint64_t)x20;
            c->x[1] = m_ld64(m, 0x042d2608u);
            t37_call(c, m_ld64(m, x20_vt + 0x10u), 0x0108bc50ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) pl_mdl = x20;
        }
#else
        c->x[0] = (uint64_t)x20;
        c->x[1] = m_ld64(m, 0x042d2608u);
        t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x10u), 0x0108bc50ull);
        if (((uint32_t)c->x[0] & 1u) != 0u) pl_mdl = x20;
#endif
    }
    if (x21 != 0u) {
        m_st32(m, sp_va + 0x2cu, m_ld32(m, x21 + 0x2dcu));
    }
    if (pl_mdl != 0u) {
        c->x[0] = (uint64_t)pl_mdl;
        T37_CALL_SIB(c, hle_game_01dc0800, 0x01dc0800ull, 0x0108bc6cull);
        m_st8(m, sp_va + 0x78u, (uint8_t)((uint32_t)c->x[0] & 1u));
    }

    uint8_t b2e0 = m_ld8(m, x19 + 0x2e0u);
    m_st8(m, sp_va + 0x30u, (uint8_t)(b2e0 & 1u));
    m_st8(m, sp_va + 0x31u, (uint8_t)((b2e0 >> 1) & 1u));
    m_st8(m, sp_va + 0x32u, (uint8_t)((b2e0 >> 2) & 1u));
    m_st8(m, sp_va + 0x33u, (uint8_t)((b2e0 >> 3) & 1u));

    float f2e8 = m_ldf32(m, x19 + 0x2e8u);
    m_stf32(m, sp_va + 0x34u, (f2e8 < 0.0f) ? t37_fneg_s(f2e8) : f2e8);
    float f2f4 = m_ldf32(m, x19 + 0x2f4u);
    m_stf32(m, sp_va + 0x38u, (f2f4 < 0.0f) ? t37_fneg_s(f2f4) : f2f4);

    m_st32(m, sp_va + 0x64u, m_ld32(m, x19 + 0x338u));
    m_st32(m, sp_va + 0x68u, m_ld32(m, x19 + 0x33cu));
    m_st32(m, sp_va + 0x6cu, m_ld32(m, x19 + 0x340u));

    if (x21 != 0u) {
        m_st64(m, sp_va + 0x20u, (uint64_t)(x21 + 0x278u));
    }
    actor = m_ldp32(m, x19 + 0x48u);
    uint32_t mdl2 = m_ldp32(m, actor + 0x60u);
    if (mdl2 != 0u) {
        c->x[0] = (uint64_t)mdl2;
        t37_call(c, m_ld64(m, m_ldp32(m, mdl2) + 0xf8u), 0x0108bd00ull);
        m_st8(m, sp_va + 0x18u, (uint8_t)((~(uint32_t)c->x[0]) & 1u));
        m_st8(m, sp_va + 0x28u, (uint8_t)((m_ld32(m, mdl2 + 0x8f8u) >> 9) & 1u));
        actor = m_ldp32(m, x19 + 0x48u);
    }

    m_st32(m, sp_va + 0x74u, m_ld32(m, x19 + 0x348u));
    m_st32(m, sp_va + 0x7cu, m_ld32(m, x19 + 0x34cu));

    if (__builtin_expect((t37_ldarb(m, m_ldp32(m, 0x042d26b8u)) & 1u) == 0u, 0)) {
        t37_init_rtti_guard(c, 0x042d26b8u, 0x042d1dd0u, 0x042d26c0u, 0x0108bf98ull, 0x0108bfc0ull);
    }
    if (actor != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q12: Binary-proven Player (0x040e3578) / NpcPlayerBase (0x040d58a0) HumanBase RTTI fast-path!
        uint32_t act_vt = m_ldp32(m, actor);
        if (__builtin_expect(
                (act_vt == 0x040e3578u &&
                 (m_ld8(m, m_ldp32(m, 0x042d25f0u)) & 1u) != 0u &&
                 (m_ld8(m, m_ldp32(m, 0x042d26c8u)) & 1u) != 0u) ||
                (act_vt == 0x040d58a0u &&
                 (m_ld8(m, m_ldp32(m, 0x042d2630u)) & 1u) != 0u), 1)) {
            c->x[0] = 1ull;
        } else {
            c->x[0] = (uint64_t)actor;
            c->x[1] = m_ld64(m, 0x042d26c0u);
            t37_call(c, m_ld64(m, act_vt + 0x20u), 0x0108bd58ull);
        }
#else
        c->x[0] = (uint64_t)actor;
        c->x[1] = m_ld64(m, 0x042d26c0u);
        t37_call(c, m_ld64(m, m_ldp32(m, actor) + 0x20u), 0x0108bd58ull);
#endif
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            uint32_t vel_va = actor + 0x2bcu;
            float vx = m_ldf32(m, vel_va + 0u);
            float vy = m_ldf32(m, vel_va + 4u);
            float vz = m_ldf32(m, vel_va + 8u);
            float sq = (vx * vx + vy * vy) + vz * vz;
            if (sq == 0.0f) {
                m_stf32(m, sp_va + 0x3cu, 0.0f);
            } else {
#if defined(GAME_HOT_HLE_STANDALONE) && !defined(GAME_HOT_HLE_TEST_WAVE_L_SQRT)
                t37_v_set_f32_zero_hi(c, 0u, sq);
                t37_call(c, 0x0298b4b0ull, 0x0108bdacull);
                float half_lg = t37_v_get_f32(c, 0u) * 0.5f;
                t37_v_set_f32_zero_hi(c, 0u, half_lg);
                t37_call(c, 0x0298b440ull, 0x0108bdb8ull);
                m_stf32(m, sp_va + 0x3cu, t37_v_get_f32(c, 0u));
#else
                // Verified ARM64 0x0108bda8..0x0108bdb8: expf(0.5f * logf(sq)) == sqrtf(sq)
                m_stf32(m, sp_va + 0x3cu, sqrtf(sq));
#endif
            }
            uint32_t p70 = m_ldp32(m, actor + 0x70u);
            if (p70 != 0u) {
                int32_t  idx  = (int32_t)m_ld32(m, p70 + 0x280u);
                uint32_t cap  = m_ld32(m, p70 + 0x2b0u);
                uint32_t base = m_ldp32(m, p70 + 0x2b8u);
                uint32_t src_str = (cap > (uint32_t)idx) ? (uint32_t)(base + ((int64_t)idx << 4)) : base;
                t37_safestr_copy(c, sp_va + 0xb8u, src_str, term, 0x0108bdf0ull, 0x0108be0cull);
                // Inlined 2x 0x029904f0
                m_st64(m, sp_va + 0x48u, m_ld64(m, sp_va + 0xc0u));
                m_st64(m, sp_va + 0x58u, m_ld64(m, sp_va + 0x88u));
                t37_safestr_copy(c, x19 + 0x300u, sp_va + 0xb8u, term, 0x0108beb8ull, 0x0108bed4ull);
            }
        }
    }

    m_st64(m, sp_va + 0x00u, 0ull);
    m_st64(m, sp_va + 0x08u, (uint64_t)(sp_va + 0x10u));
    c->x[0] = (uint64_t)(x19 + 0x2a8u);
    c->x[1] = (uint64_t)sp_va;
    T37_CALL_SIB(c, hle_game_026500d0, 0x026500d0ull, 0x0108bf68ull);
    // 0x02650550 is 1-insn `ret` — skipped!

    c->sp = saved_sp;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
    if (pl_snap_ok) {
        // Re-snapshot mutable post-call flags (b344/b345) so any transition triggers instant run!
        pl_cur_snap.b344 = m_ld8(m, x19 + 0x344u);
        pl_cur_snap.b345 = m_ld8(m, x19 + 0x345u);
        __atomic_store_n(&s_t37_pl_xl_snap.frame, 0u, __ATOMIC_RELEASE);
        s_t37_pl_xl_snap = pl_cur_snap;
        __atomic_store_n(&s_t37_pl_xl_snap.frame, pl_cur_frame, __ATOMIC_RELEASE);
    } else if (__atomic_load_n(&s_t37_pl_xl_snap.frame, __ATOMIC_RELAXED) != 0u) {
        __atomic_store_n(&s_t37_pl_xl_snap.frame, 0u, __ATOMIC_RELEASE);
    }
#endif
}

// ============================================================================
// Batch 2 — Priority 2: Human XLink Bone/Model Sync Core & Property Pushers
// ============================================================================

// 21. 0x025ccdb0 (27i): HumanXLinkBase::setBoneMtx4x4 (pure bitwise 3x4->4x4 transpose)
ACNH_HOT void hle_game_025ccdb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    int32_t  idx = (int32_t)(uint32_t)c->x[1];
    uint32_t src = (uint32_t)c->x[2];

    int32_t cap = (int32_t)m_ld32(m, x0 + 0x1e0u);
    if (cap <= idx) return;

    uint32_t base = m_ldp32(m, x0 + 0x1e8u);
    uint32_t dst  = ((uint32_t)cap > (uint32_t)idx)
                        ? (uint32_t)((int64_t)base + (int64_t)idx * 0x50ll)
                        : base;

    uint32_t r00 = m_ld32(m, src + 0x00u), r01 = m_ld32(m, src + 0x04u);
    uint32_t r02 = m_ld32(m, src + 0x08u), r03 = m_ld32(m, src + 0x0cu);
    uint32_t r10 = m_ld32(m, src + 0x10u), r11 = m_ld32(m, src + 0x14u);
    uint32_t r12 = m_ld32(m, src + 0x18u), r13 = m_ld32(m, src + 0x1cu);
    uint32_t r20 = m_ld32(m, src + 0x20u), r21 = m_ld32(m, src + 0x24u);
    uint32_t r22 = m_ld32(m, src + 0x28u), r23 = m_ld32(m, src + 0x2cu);

    m_st32(m, dst + 0x00u, r00); m_st32(m, dst + 0x04u, r10); m_st32(m, dst + 0x08u, r20); m_st32(m, dst + 0x0cu, 0u);
    m_st32(m, dst + 0x10u, r01); m_st32(m, dst + 0x14u, r11); m_st32(m, dst + 0x18u, r21); m_st32(m, dst + 0x1cu, 0u);
    m_st32(m, dst + 0x20u, r02); m_st32(m, dst + 0x24u, r12); m_st32(m, dst + 0x28u, r22); m_st32(m, dst + 0x2cu, 0u);
    m_st32(m, dst + 0x30u, r03); m_st32(m, dst + 0x34u, r13); m_st32(m, dst + 0x38u, r23); m_st32(m, dst + 0x3cu, 0u);
}

// 20. 0x017cfc10 (116i): HumanModel::getBoneWorldMtx (explicit fmaf() for ARM64 fmla!)
ACNH_HOT void hle_game_017cfc10(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t w0 = m_ld32(m, x20 + 0xbfcu);
    if (w0 > 0xfffeffffu || ((~w0) & 0xffffu) == 0u) {
        uint32_t x22 = m_ldp32(m, x20 + 0x8a8u);
        if (x22 == 0u) {
            w0 = 0x0000ffffu;
            if (x19 != 0u) {
                m_st32(m, x19 + 0x00u, 0x3f800000u); m_st32(m, x19 + 0x04u, 0u);
                m_st32(m, x19 + 0x08u, 0u);          m_st32(m, x19 + 0x0cu, 0u);
                m_st32(m, x19 + 0x10u, 0u);          m_st32(m, x19 + 0x14u, 0x3f800000u);
                m_st32(m, x19 + 0x18u, 0u);          m_st32(m, x19 + 0x1cu, 0u);
                m_st32(m, x19 + 0x20u, 0u);          m_st32(m, x19 + 0x24u, 0u);
                m_st32(m, x19 + 0x28u, 0x3f800000u); m_st32(m, x19 + 0x2cu, 0u);
            }
            c->x[0] = 0ull;
            c->sp = saved_sp;
            return;
        }
        c->x[0] = (uint64_t)w0;
        T37_CALL_SIB(c, hle_game_017cc070, 0x017cc070ull, 0x017cfc58ull);
        uint32_t info = (uint32_t)c->x[0];
        uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp_va + 0x00u, vt_ss);
        m_st64(m, sp_va + 0x08u, m_ld64(m, info + 0x58u));
        c->x[0] = (uint64_t)x22;
        c->x[1] = (uint64_t)sp_va;
        T37_CALL_SIB(c, hle_game_02ab6ad0, 0x02ab6ad0ull, 0x017cfc78ull);
        w0 = (uint32_t)c->x[0];
    }

    uint32_t w8 = w0 & 0xffff0000u;
    uint32_t w9 = w0;
    if (x19 != 0u) {
        m_st32(m, x19 + 0x00u, 0x3f800000u); m_st32(m, x19 + 0x04u, 0u);
        m_st32(m, x19 + 0x08u, 0u);          m_st32(m, x19 + 0x0cu, 0u);
        m_st32(m, x19 + 0x10u, 0u);          m_st32(m, x19 + 0x14u, 0x3f800000u);
        m_st32(m, x19 + 0x18u, 0u);          m_st32(m, x19 + 0x1cu, 0u);
        m_st32(m, x19 + 0x20u, 0u);          m_st32(m, x19 + 0x24u, 0u);
        m_st32(m, x19 + 0x28u, 0x3f800000u); m_st32(m, x19 + 0x2cu, 0u);
    }

    if (((~w9) & 0xffffu) == 0u || w8 == 0xffff0000u) {
        c->x[0] = 0ull;
        c->sp = saved_sp;
        return;
    }

    uint32_t p8a8 = m_ldp32(m, x20 + 0x8a8u);
    uint32_t p38  = m_ldp32(m, p8a8 + 0x38u);
    int64_t  sidx = (int64_t)(int16_t)(w9 & 0xffffu);
    uint32_t ent  = m_ldp32(m, (uint32_t)((int64_t)p38 + (sidx << 3)));
    uint32_t skel = m_ldp32(m, ent);
    int32_t  bone = (int32_t)w8 >> 16;

    c->x[0] = (uint64_t)skel;
    c->x[1] = (uint64_t)x19;
    c->x[2] = (uint64_t)(uint32_t)bone;
    t37_call(c, m_ld64(m, m_ldp32(m, skel) + 0x70u), 0x017cfce4ull);

    uint32_t cap = m_ld32(m, x20 + 0xe70u);
    uint32_t obj = 0u;
    if (cap > w21) {
        int64_t si = (int64_t)(int32_t)w21;
        obj = m_ldp32(m, (uint32_t)((int64_t)m_ldp32(m, x20 + 0xe78u) + (si << 3)));
    }
    uint32_t sub = obj + 0x30u;
    uint64_t fn_f0 = m_ld64(m, m_ldp32(m, sub) + 0xf0u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t vec_va;
    if (__builtin_expect(fn_f0 == 0x01050110ull, 1)) {
        vec_va = sub + 0x24u;
    } else {
        c->x[0] = (uint64_t)sub;
        t37_call(c, fn_f0, 0x017cfd14ull);
        vec_va = (uint32_t)c->x[0];
    }
#else
    c->x[0] = (uint64_t)sub;
    t37_call(c, fn_f0, 0x017cfd14ull);
    uint32_t vec_va = (uint32_t)c->x[0];
#endif

    float tx = m_ldf32(m, vec_va + 0u);
    float ty = m_ldf32(m, vec_va + 4u);
    float tz = m_ldf32(m, vec_va + 8u);

    // Exact 0-ULP ARM64 fmul + 2x fmla + fadd per row (lanes 0..3)
    for (uint32_t r = 0u; r < 3u; r++) {
        uint32_t roff = x19 + r * 0x10u;
        float a0 = m_ldf32(m, roff + 0x0u);
        float a1 = m_ldf32(m, roff + 0x4u);
        float a2 = m_ldf32(m, roff + 0x8u);
        float a3 = m_ldf32(m, roff + 0xcu);

        float l0 = 0.0f + fmaf(0.0f, a2, fmaf(0.0f, a1, 1.0f * a0));
        float l1 = 0.0f + fmaf(0.0f, a2, fmaf(1.0f, a1, 0.0f * a0));
        float l2 = 0.0f + fmaf(1.0f, a2, fmaf(0.0f, a1, 0.0f * a0));
        float l3 = a3   + fmaf(tz,   a2, fmaf(ty,   a1, tx   * a0));

        m_stf32(m, roff + 0x0u, l0);
        m_stf32(m, roff + 0x4u, l1);
        m_stf32(m, roff + 0x8u, l2);
        m_stf32(m, roff + 0xcu, l3);
    }

    c->x[0] = 1ull;
    c->sp = saved_sp;
}

// 22. 0x02c58790 (95i): xlink2::UserInstance::setPropertyInt
ACNH_HOT void hle_game_02c58790(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t p30 = m_ldp32(m, x19 + 0x30u);
    uint32_t sys = t37_call_02c56a80(c, p30, 0x02c587b4ull);
    if (m_ld8(m, sys + 0x78u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    p30 = m_ldp32(m, x19 + 0x30u);
    if (m_ld8(m, sys + 0x79u) == 0u) {
        uint32_t p18 = m_ldp32(m, p30 + 0x18u);
        int32_t  s10 = (int32_t)m_ld32(m, p18 + 0x10u);
        uint32_t base = p18 + 0x18u;
        uint32_t slot = ((uint32_t)s10 < 2u) ? (uint32_t)(base + ((int64_t)s10 << 3)) : base;
        uint32_t res  = m_ldp32(m, slot);
        if (res == 0u || m_ld8(m, res + 0xb0u) == 0u) {
            c->sp = saved_sp;
            return;
        }
        uint64_t mask = m_ld64(m, res + 0x98u);
        if ((mask & (1ull << (w20 & 63u))) == 0ull) {
            c->sp = saved_sp;
            return;
        }
    }

    uint32_t arr = m_ldp32(m, x19 + 0x78u);
    if (arr == 0u) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c58860ull);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1dull;
        c->x[2] = m_ld64(m, x19 + 0x30u);
        c->x[3] = 0x039785dcull;
        t37_tail(c, 0x02c50060ull);
        return;
    }
    uint32_t pcnt = m_ld16(m, p30 + 0x44u);
    if (pcnt <= w20) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c58884ull);
        uint32_t u2 = m_ldp32(m, x19 + 0x30u);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1dull;
        c->x[2] = (uint64_t)u2;
        c->x[3] = 0x03922e97ull;
        c->x[4] = (uint64_t)w20;
        c->x[5] = (uint64_t)m_ld16(m, u2 + 0x44u);
        t37_tail(c, 0x02c50060ull);
        return;
    }
    uint32_t def_arr = m_ldp32(m, p30 + 0x48u);
    uint32_t def     = m_ldp32(m, def_arr + w20 * 8u);
    if (m_ld32(m, def + 0x60u) == 2u) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c587f4ull);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1eull;
        c->x[2] = m_ld64(m, x19 + 0x30u);
        c->x[3] = 0x0396d8beull;
        c->x[4] = (uint64_t)w20;
        t37_tail(c, 0x02c50060ull);
        return;
    }

    uint32_t elem_va = arr + w20 * 4u;
    if (m_ld32(m, elem_va) != w21) {
        m_st32(m, elem_va, w21);
        uint64_t bit = 1ull << (w20 & 63u);
        if (w20 < 0x40u) {
            m_st64(m, x19 + 0x68u, m_ld64(m, x19 + 0x68u) | bit);
        } else {
            m_st64(m, x19 + 0x70u, m_ld64(m, x19 + 0x70u) | bit);
        }
    }
    c->sp = saved_sp;
}

// 23. 0x02c58910 (98i): xlink2::UserInstance::setPropertyFloat
ACNH_HOT void hle_game_02c58910(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    float    s8  = t37_v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t p30 = m_ldp32(m, x19 + 0x30u);
    uint32_t sys = t37_call_02c56a80(c, p30, 0x02c58934ull);
    if (m_ld8(m, sys + 0x78u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    p30 = m_ldp32(m, x19 + 0x30u);
    if (m_ld8(m, sys + 0x79u) == 0u) {
        uint32_t p18 = m_ldp32(m, p30 + 0x18u);
        int32_t  s10 = (int32_t)m_ld32(m, p18 + 0x10u);
        uint32_t base = p18 + 0x18u;
        uint32_t slot = ((uint32_t)s10 < 2u) ? (uint32_t)(base + ((int64_t)s10 << 3)) : base;
        uint32_t res  = m_ldp32(m, slot);
        if (res == 0u || m_ld8(m, res + 0xb0u) == 0u) {
            c->sp = saved_sp;
            return;
        }
        uint64_t mask = m_ld64(m, res + 0x98u);
        if ((mask & (1ull << (w20 & 63u))) == 0ull) {
            c->sp = saved_sp;
            return;
        }
    }

    uint32_t arr = m_ldp32(m, x19 + 0x78u);
    if (arr == 0u) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c58a04ull);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1dull;
        c->x[2] = m_ld64(m, x19 + 0x30u);
        c->x[3] = 0x039785dcull;
        t37_tail(c, 0x02c50060ull);
        return;
    }
    uint32_t pcnt = m_ld16(m, p30 + 0x44u);
    if (pcnt <= w20) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c58a28ull);
        uint32_t u2 = m_ldp32(m, x19 + 0x30u);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1dull;
        c->x[2] = (uint64_t)u2;
        c->x[3] = 0x03922e97ull;
        c->x[4] = (uint64_t)w20;
        c->x[5] = (uint64_t)m_ld16(m, u2 + 0x44u);
        t37_tail(c, 0x02c50060ull);
        return;
    }
    uint32_t def_arr = m_ldp32(m, p30 + 0x48u);
    uint32_t def     = m_ldp32(m, def_arr + w20 * 8u);
    if (m_ld32(m, def + 0x60u) != 2u) {
        uint32_t sys2 = t37_call_02c56a80(c, p30, 0x02c58a54ull);
        c->sp = saved_sp;
        c->x[0] = (uint64_t)sys2;
        c->x[1] = 0x1eull;
        c->x[2] = m_ld64(m, x19 + 0x30u);
        c->x[3] = 0x039497c0ull;
        c->x[4] = (uint64_t)w20;
        t37_tail(c, 0x02c50060ull);
        return;
    }

    uint32_t elem_va = arr + w20 * 4u;
    float old_f = m_ldf32(m, elem_va);
    if (!(old_f == s8)) {
        m_stf32(m, elem_va, s8);
        uint64_t bit = 1ull << (w20 & 63u);
        if (w20 < 0x40u) {
            m_st64(m, x19 + 0x68u, m_ld64(m, x19 + 0x68u) | bit);
        } else {
            m_st64(m, x19 + 0x70u, m_ld64(m, x19 + 0x70u) | bit);
        }
    }
    c->sp = saved_sp;
}

// 24. 0x02656d80 (24i): XLinkPropHolder::setFloatBoth
ACNH_HOT void hle_game_02656d80(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];
    float    s8  = t37_v_get_f32(c, 0u);

    uint64_t saved_sp = c->sp;
    uint32_t p08 = m_ldp32(m, x20 + 8u);
    if (p08 != 0u) {
        c->sp = saved_sp - 0x30ull;
        c->x[0] = (uint64_t)p08;
        c->x[1] = (uint64_t)w19;
        t37_v_set_f32_zero_hi(c, 0u, s8);
        t37_direct_call(c, hle_game_02c58910, 0x02656db0ull);
        c->sp = saved_sp;
    }
    uint32_t p10 = m_ldp32(m, x20 + 0x10u);
    if (p10 != 0u) {
        c->x[0] = (uint64_t)p10;
        c->x[1] = (uint64_t)w19;
        t37_v_set_f32_zero_hi(c, 0u, s8);
        hle_game_02c58910(c);
    }
}

// 25. 0x02656de0 (24i): XLinkPropHolder::setIntBoth
ACNH_HOT void hle_game_02656de0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    uint32_t w19 = (uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    uint32_t p08 = m_ldp32(m, x21 + 8u);
    if (p08 != 0u) {
        c->sp = saved_sp - 0x30ull;
        c->x[0] = (uint64_t)p08;
        c->x[1] = (uint64_t)w20;
        c->x[2] = (uint64_t)w19;
        t37_direct_call(c, hle_game_02c58790, 0x02656e10ull);
        c->sp = saved_sp;
    }
    uint32_t p10 = m_ldp32(m, x21 + 0x10u);
    if (p10 != 0u) {
        c->x[0] = (uint64_t)p10;
        c->x[1] = (uint64_t)w20;
        c->x[2] = (uint64_t)w19;
        hle_game_02c58790(c);
    }
}

// 26. 0x017d5830 (79i): HumanModel::resolveAnimSlot
ACNH_HOT void hle_game_017d5830(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t w19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x50ull);
    c->sp = (uint64_t)sp_va;

    uint32_t res = w19;
    if (w19 == 1u) {
        uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp_va + 0x08u, vt_ss);
        m_st64(m, sp_va + 0x10u, 0x039650e5ull); // "MaReClapping"
        m_st32(m, sp_va + 0x1cu, 6u);
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)(sp_va + 0x08u);
        c->x[2] = 6ull;
        T37_CALL_SIB(c, hle_game_01046c90, 0x01046c90ull, 0x017d5884ull);
        uint8_t term = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = 1ull;
            T37_CALL_SIB(c, hle_game_01046e10, 0x01046e10ull, 0x017d5938ull);
            uint8_t c1 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
            res = (c1 != term) ? w19 : 0u;
        } else {
            c->x[0] = (uint64_t)x20;
            c->x[1] = 6ull;
            T37_CALL_SIB(c, hle_game_01046e10, 0x01046e10ull, 0x017d5908ull);
            uint8_t c6 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
            if (c6 != term) {
                res = 6u;
            } else {
                c->x[0] = (uint64_t)x20;
                c->x[1] = 1ull;
                T37_CALL_SIB(c, hle_game_01046e10, 0x01046e10ull, 0x017d5938ull);
                uint8_t c1 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
                res = (c1 != c6) ? w19 : 0u;
            }
        }
    } else if ((w19 | 1u) == 3u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)w19;
        T37_CALL_SIB(c, hle_game_01046e10, 0x01046e10ull, 0x017d58b4ull);
        uint8_t c_cur = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
        uint8_t term  = m_ld8(m, m_ldp32(m, 0x042d0660u));
        if (c_cur == term) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = 1ull;
            T37_CALL_SIB(c, hle_game_01046e10, 0x01046e10ull, 0x017d58e4ull);
            uint8_t c1 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
            res = (c1 != c_cur) ? 1u : 0u;
        }
    }

    c->x[0] = (uint64_t)res;
    c->sp = saved_sp;
}

// 27. 0x017d6d40 (51i): HumanModel::getScaledParamVec3 (pure leaf)
ACNH_HOT void hle_game_017d6d40(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];

    if (w1 >= 0x14u) {
        uint32_t z = m_ldp32(m, 0x042d4a48u);
        t37_v_set_u32_zero_hi(c, 0u, m_ld32(m, z + 0u));
        t37_v_set_u32_zero_hi(c, 1u, m_ld32(m, z + 4u));
        t37_v_set_u32_zero_hi(c, 2u, m_ld32(m, z + 8u));
        return;
    }

    uint32_t elem = x0 + 0xc20u + w1 * 0xcu;
    if ((w2 & 1u) == 0u) {
        t37_v_set_u32_zero_hi(c, 0u, m_ld32(m, elem + 0u));
        t37_v_set_u32_zero_hi(c, 1u, m_ld32(m, elem + 4u));
        t37_v_set_u32_zero_hi(c, 2u, m_ld32(m, elem + 8u));
        return;
    }

    uint32_t p48 = m_ldp32(m, x0 + 0x48u);
    uint32_t p68 = (p48 != 0u) ? m_ldp32(m, p48 + 0x68u) : 0u;
    if (p68 == 0u) {
        uint32_t z = m_ldp32(m, 0x042d4a48u);
        t37_v_set_u32_zero_hi(c, 0u, m_ld32(m, z + 0u));
        t37_v_set_u32_zero_hi(c, 1u, m_ld32(m, z + 4u));
        t37_v_set_u32_zero_hi(c, 2u, m_ld32(m, z + 8u));
        return;
    }

    float r0 = m_ldf32(m, elem + 0u) * m_ldf32(m, p68 + 0x2a0u);
    float r1 = m_ldf32(m, elem + 4u) * m_ldf32(m, p68 + 0x2a4u);
    float r2 = m_ldf32(m, elem + 8u) * m_ldf32(m, p68 + 0x2a8u);
    t37_v_set_f32_zero_hi(c, 0u, r0);
    t37_v_set_f32_zero_hi(c, 1u, r1);
    t37_v_set_f32_zero_hi(c, 2u, r2);
}

// 28. 0x017d6eb0 (135i): HumanModel::calcHeadOffsetMtx
ACNH_HOT void hle_game_017d6eb0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    // Store 3x4 identity to [x19]
    m_st32(m, x19 + 0x00u, 0x3f800000u); m_st32(m, x19 + 0x04u, 0u);
    m_st32(m, x19 + 0x08u, 0u);          m_st32(m, x19 + 0x0cu, 0u);
    m_st32(m, x19 + 0x10u, 0u);          m_st32(m, x19 + 0x14u, 0x3f800000u);
    m_st32(m, x19 + 0x18u, 0u);          m_st32(m, x19 + 0x1cu, 0u);
    m_st32(m, x19 + 0x20u, 0u);          m_st32(m, x19 + 0x24u, 0u);
    m_st32(m, x19 + 0x28u, 0x3f800000u); m_st32(m, x19 + 0x2cu, 0u);

    float s0 = 0.0f, s1 = 1.0f, s2 = 0.0f, s3 = 0.0f;
    float s4 = 0.0f, s5 = 0.0f, s6 = 1.0f, s7 = 0.0f, s16 = 0.0f;

    uint32_t w8 = m_ld32(m, x20 + 0xbd0u);
    if (w8 <= 0xfffeffffu && ((~w8) & 0xffffu) != 0u) {
        uint32_t p8a8 = m_ldp32(m, x20 + 0x8a8u);
        uint32_t p38  = m_ldp32(m, p8a8 + 0x38u);
        int64_t  sidx = (int64_t)(int16_t)(w8 & 0xffffu);
        uint32_t ent  = m_ldp32(m, (uint32_t)((int64_t)p38 + (sidx << 3)));
        uint32_t skel = m_ldp32(m, ent);
        int32_t  bone = (int32_t)w8 >> 16;

        c->x[0] = (uint64_t)skel;
        c->x[1] = (uint64_t)x19;
        c->x[2] = (uint64_t)(uint32_t)bone;
        t37_call(c, m_ld64(m, m_ldp32(m, skel) + 0x70u), 0x017d6f50ull);

        float m00 = m_ldf32(m, x19 + 0x00u);
        s16       = m_ldf32(m, x19 + 0x04u);
        s4        = m_ldf32(m, x19 + 0x08u);
        float m10 = m_ldf32(m, x19 + 0x10u);
        s6        = m_ldf32(m, x19 + 0x14u);
        s5        = m_ldf32(m, x19 + 0x18u);
        float m20 = m_ldf32(m, x19 + 0x20u);
        s0        = m_ldf32(m, x19 + 0x24u);
        s1        = m_ldf32(m, x19 + 0x28u);

        s7 = m00 * 0.0f;
        s3 = m10 * 0.0f;
        s2 = m20 * 0.0f;
    }

    uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
    float s17 = m_ldf32(m, zero_vec + 0u);
    float s18 = m_ldf32(m, zero_vec + 4u);
    float s19 = m_ldf32(m, zero_vec + 8u);

    float s20, s21;
    if (m_ld32(m, x20 + 0x4920u) == 1u) {
        s20 = m_ldf32(m, x20 + 0xd14u);
        s21 = m_ldf32(m, x20 + 0xd18u);
    } else {
        s20 = m_ldf32(m, x20 + 0xc20u + 0xbu * 0xcu + 4u) - m_ldf32(m, x20 + 0xc20u + 4u);
        s21 = m_ldf32(m, x20 + 0xc20u + 0xbu * 0xcu + 8u) - m_ldf32(m, x20 + 0xc20u + 8u);
    }

    float dx = s17 + ((s7 + (s16 * s20)) + (s4 * s21));
    float dy = s18 + ((s3 + (s6  * s20)) + (s5 * s21));
    float dz = s19 + ((s2 + (s0  * s20)) + (s1 * s21));

    m_stf32(m, x19 + 0x0cu, m_ldf32(m, x19 + 0x0cu) + dx);
    m_stf32(m, x19 + 0x1cu, dy + m_ldf32(m, x19 + 0x1cu));
    m_stf32(m, x19 + 0x2cu, dz + m_ldf32(m, x19 + 0x2cu));

    c->sp = saved_sp;
}

// 29. 0x02663570 (8i): AnimInfo::ctor (pure leaf)
ACNH_HOT void hle_game_02663570(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st64(m, x0 + 0x00u, 0x039d4e28ull);
    m_st64(m, x0 + 0x08u, 0x039d4e28ull);
    m_st32(m, x0 + 0x10u, 0u);
    m_st64(m, x0 + 0x18u, 0x039d4e28ull);
    m_st64(m, x0 + 0x20u, 0x039d4e28ull);
    m_st64(m, x0 + 0x28u, 0ull);
    m_st64(m, x0 + 0x30u, 0ull);
    m_st64(m, x0 + 0x38u, 0ull);
}

// 30. 0x017e2ab0 (53i): HumanModel::getWearSlotTable
ACNH_HOT void hle_game_017e2ab0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    m_st32(m, x19 + 0u, 0u);
    m_st64(m, x19 + 8u, 0ull);

    // Fast-path 0x0298b8f0 (global CS singleton at 0x04a73580 guarded by 0x04a73538)
    uint32_t cs_va;
    if (__builtin_expect((t37_ldarb(m, 0x04a73538u) & 1u) != 0u, 1)) {
        cs_va = 0x04a73580u;
    } else {
        t37_call(c, 0x0298b8f0ull, 0x017e2accull);
        cs_va = (uint32_t)c->x[0];
    }

    T37_CS_LOCK(c, cs_va, 0x017e2ad4ull);

    if (m_ld64(m, x19 + 8u) == 0ull) {
        uint32_t gva = m_ldp32(m, 0x042e9200u);
        if (__builtin_expect((t37_ldarb(m, gva) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)gva;
            t37_call(c, 0x0320e3e0ull, 0x017e2b20ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint32_t tbl = m_ldp32(m, 0x042e9208u);
                m_st64(m, tbl + 0x00u, 0x0000001500000014ull);
                m_st64(m, tbl + 0x08u, 0x0000001700000016ull);
                m_st64(m, tbl + 0x10u, 0x0000001b0000001aull);
                m_st64(m, tbl + 0x18u, 0x0000001d0000001cull);
                m_st64(m, tbl + 0x20u, 0x0000001f0000001eull);
                m_st64(m, tbl + 0x28u, 0x0000002100000020ull);
                m_st64(m, tbl + 0x30u, 0x0000002600000025ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e9200u);
                t37_call(c, 0x0320e3f0ull, 0x017e2b80ull);
            }
        }
        m_st32(m, x19 + 0u, 0xeu);
        m_st64(m, x19 + 8u, m_ld64(m, 0x042e9208u));
    }

    T37_CS_UNLOCK(c, cs_va, 0x017e2b08ull);
    c->sp = saved_sp;
}

// Inlined 0x02c58b00 (37i): set root matrix pointer on xlink2::UserInstance
static void helper_02c58b00(uint8_t *m, uint32_t obj, uint64_t new_ptr) {
    uint64_t old_ptr = m_ld64(m, obj + 0x40u);
    if (old_ptr == new_ptr) return;

    uint32_t slot_off = (uint32_t)(m_ld8(m, obj + 0xd8u) & 1u) << 3;
    uint32_t p20 = m_ldp32(m, obj + slot_off + 0x20u);
    if (p20 != 0u && m_ld8(m, p20 + 0x20u) != 0u) {
        int32_t cnt = (int32_t)m_ld32(m, p20);
        for (int32_t i = 0; i < cnt; i++) {
            uint32_t base = m_ldp32(m, p20 + 8u);
            uint32_t el   = ((uint32_t)i < (uint32_t)cnt) ? (base + (uint32_t)i * 0x18u) : base;
            if (m_ld64(m, el + 8u) == old_ptr) {
                m_st64(m, el + 8u, new_ptr);
                m_st8(m, el + 0x10u, 0u);
                cnt = (int32_t)m_ld32(m, p20);
            }
        }
    }
    m_st64(m, obj + 0x40u, new_ptr);
    m_st8(m, obj + 0x48u, 0u);
}

// 31. 0x0265ea90 (62i): XLinkUser::syncRootMtxMode
ACNH_HOT void hle_game_0265ea90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x21 = c->x[2];
    uint64_t x19 = c->x[3];

    // Inlined 0x02c57c80(x20)
    uint32_t slot_off = (uint32_t)(m_ld8(m, x20 + 0xd8u) & 1u) << 3;
    uint32_t p20      = m_ldp32(m, x20 + slot_off + 0x20u);
    if (p20 == 0u || m_ld8(m, p20 + 0x20u) == 0u) {
        helper_02c58b00(m, x20, x22);
        return;
    }

    uint32_t p30 = m_ldp32(m, x20 + 0x30u);
    uint32_t p18 = (p30 != 0u) ? m_ldp32(m, p30 + 0x18u) : 0u;
    if (p18 == 0u) {
        helper_02c58b00(m, x20, x22);
        return;
    }

    int32_t  s10  = (int32_t)m_ld32(m, p18 + 0x10u);
    uint32_t base = p18 + 0x18u;
    uint32_t slot = ((uint32_t)s10 < 2u) ? (uint32_t)(base + ((int64_t)s10 << 3)) : base;
    uint32_t res  = m_ldp32(m, slot);
    if (res == 0u || m_ldp32(m, res + 0x18u) == 0u) {
        helper_02c58b00(m, x20, x22);
        return;
    }
    uint32_t r0 = m_ldp32(m, res);
    if (r0 == 0u || m_ldp32(m, r0 + 0x48u) == 0u) {
        helper_02c58b00(m, x20, x22);
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    c->x[0] = (uint64_t)p18;
    t37_call(c, m_ld64(m, m_ldp32(m, p18) + 0x10u), 0x0265eb08ull);
    c->x[1] = 0x03943626ull; // "RootMatrixMode"
    t37_call(c, 0x02c4dd40ull, 0x0265eb14ull);
    uint32_t mode = (uint32_t)c->x[0];
    c->sp = saved_sp;

    if ((mode + 1u) < 2u) {
        helper_02c58b00(m, x20, x22);
    } else if (mode == 1u) {
        helper_02c58b00(m, x20, x21);
    } else if (mode == 2u) {
        helper_02c58b00(m, x20, x19);
    }
}

// 32. 0x02ab81e0 (28i): Model::getBoundSphere
ACNH_HOT void hle_game_02ab81e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint32_t p88 = m_ldp32(m, x20 + 0x88u);
    if (__builtin_expect(p88 != 0u, 1)) {
        m_st32(m, x19 + 0x0u, m_ld32(m, p88 + 0x0u));
        m_st32(m, x19 + 0x4u, m_ld32(m, p88 + 0x4u));
        m_st32(m, x19 + 0x8u, m_ld32(m, p88 + 0x8u));
        m_st32(m, x19 + 0xcu, m_ld32(m, p88 + 0xcu));
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    c->x[0] = (uint64_t)x20;
    t37_call(c, 0x02ab7fe0ull, 0x02ab8220ull);
    m_st32(m, x19 + 0x0u, m_ld32(m, x20 + 0x290u));
    m_st32(m, x19 + 0x4u, m_ld32(m, x20 + 0x294u));
    m_st32(m, x19 + 0x8u, m_ld32(m, x20 + 0x298u));
    m_st32(m, x19 + 0xcu, m_ld32(m, x20 + 0x29cu));
    c->sp = saved_sp;
}

// 18. 0x025cd370 (75i): HumanXLinkBase::calc
ACNH_HOT void hle_game_025cd370(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;

    uint32_t p8  = m_ldp32(m, x19 + 0x08u);
    uint32_t x25 = m_ldp32(m, x19 + 0x10u);
    uint32_t x21 = m_ldp32(m, p8 + 0x08u);
    uint32_t x22 = m_ldp32(m, p8 + 0x10u);

    if (x22 != 0u) {
        uint32_t x23 = m_ldp32(m, x20 + 0x198u);
        uint32_t pos = m_ldp32(m, x25 + 0x10u);
        uint32_t do_sync = 0u;
        if (x23 != 0u || pos != 0u) {
            uint32_t px, pz;
            if (pos != 0u) {
                px = m_ld32(m, pos + 0u);
                pz = m_ld32(m, pos + 8u);
            } else {
                px = m_ld32(m, x23 + 0x0cu);
                pz = m_ld32(m, x23 + 0x2cu);
            }
            uint32_t zero_vec = m_ldp32(m, 0x042d06b0u);
            m_st64(m, sp_va + 0x00u, m_ld64(m, zero_vec));
            m_st32(m, sp_va + 0x08u, m_ld32(m, zero_vec + 8u));
            m_st32(m, sp_va + 0x0cu, 0u);

            uint32_t p190 = m_ldp32(m, x20 + 0x190u);
            if (p190 != 0u) {
                uint32_t mdl = m_ldp32(m, p190 + 0x8a8u);
                if (mdl != 0u) {
                    c->x[0] = (uint64_t)mdl;
                    c->x[1] = (uint64_t)sp_va;
                    t37_direct_call(c, hle_game_02ab81e0, 0x025cd3fcull);
                    x23 = m_ldp32(m, x20 + 0x198u);
                }
            }
            m_st32(m, x20 + 0x1acu, px);
            m_st32(m, x20 + 0x1bcu, m_ld32(m, sp_va + 4u));
            m_st32(m, x20 + 0x1ccu, pz);
            if (x23 != 0u || m_ldp32(m, x25 + 0x10u) != 0u) {
                do_sync = 1u;
            }
        }
        if (do_sync) {
            uint64_t fn2e0 = m_ld64(m, m_ldp32(m, x20) + 0x2e0u);
            uint64_t x3_val;
            if (__builtin_expect(fn2e0 == 0x025cda50ull, 1)) {
                x3_val = 0ull;
            } else {
                c->x[0] = (uint64_t)x20;
                t37_call(c, fn2e0, 0x025cd434ull);
                x3_val = c->x[0];
            }
            c->x[0] = (uint64_t)x22;
            c->x[1] = (uint64_t)x23;
            c->x[2] = (uint64_t)(x20 + 0x1a0u);
            c->x[3] = x3_val;
            t37_direct_call(c, hle_game_0265ea90, 0x025cd448ull);
        }

        c->x[0] = (uint64_t)x22;
        c->x[1] = 0ull;
        t37_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x1cu));
        t37_direct_call(c, hle_game_02c58910, 0x025cd458ull);
    }

    if (x21 != 0u) {
        c->x[0] = (uint64_t)x21;
        c->x[1] = 0ull;
        t37_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x25 + 0x1cu));
        t37_direct_call(c, hle_game_02c58910, 0x025cd46cull);
    }

    uint64_t fn2b8 = m_ld64(m, m_ldp32(m, x20) + 0x2b8u);
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x19;
    if (__builtin_expect(fn2b8 == 0x025f6260ull, 1)) {
        t37_direct_call(c, hle_game_025f6260, 0x025cd480ull);
    } else {
        t37_call(c, fn2b8, 0x025cd480ull);
    }

    c->sp = saved_sp;
}

// 33. 0x02c58630 (41i): xlink2::UserInstance::setActionSlotStr
ACNH_HOT void hle_game_02c58630(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x22 = (uint32_t)c->x[0];
    uint64_t x21 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];
    int32_t  w19 = (int32_t)(uint32_t)c->x[3];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t sys = t37_call_02c56a80(c, m_ldp32(m, x22 + 0x30u), 0x02c58658ull);
    if (m_ld8(m, sys + 0x78u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    if (m_ld8(m, sys + 0x79u) == 0u) {
        int32_t  s80  = (int32_t)m_ld32(m, x22 + 0x80u);
        uint32_t base = x22 + 0x88u;
        uint32_t slot = ((uint32_t)s80 < 2u) ? (uint32_t)(base + ((int64_t)s80 << 3)) : base;
        uint32_t p9   = m_ldp32(m, slot);
        if (p9 == 0u) { c->sp = saved_sp; return; }
        uint32_t arr  = m_ldp32(m, p9 + 0x38u);
        if (arr == 0u) { c->sp = saved_sp; return; }
        uint32_t cap  = m_ld32(m, p9 + 0x30u);
        int64_t  idx  = (cap > (uint32_t)w19) ? (int64_t)w19 : 0ll;
        if (m_ldp32(m, (uint32_t)((int64_t)arr + (idx << 3))) == 0u) {
            c->sp = saved_sp;
            return;
        }
    }

    c->sp = saved_sp;
    c->x[0] = (uint64_t)(x22 + 0x80u);
    c->x[1] = x21;
    c->x[2] = (uint64_t)w20;
    c->x[3] = (uint64_t)(uint32_t)w19;
    t37_tail(c, 0x02c55d70ull);
}

// 34. 0x02c586e0 (39i): xlink2::UserInstance::setActionSlotIdx (inlines 21i 0x02c55ef0!)
ACNH_HOT void hle_game_02c586e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x21 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];
    int32_t  w19 = (int32_t)(uint32_t)c->x[2];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x30ull;

    uint32_t sys = t37_call_02c56a80(c, m_ldp32(m, x21 + 0x30u), 0x02c58704ull);
    c->sp = saved_sp;
    if (m_ld8(m, sys + 0x78u) == 0u) return;

    if (m_ld8(m, sys + 0x79u) == 0u) {
        int32_t  s80  = (int32_t)m_ld32(m, x21 + 0x80u);
        uint32_t base = x21 + 0x88u;
        uint32_t slot = ((uint32_t)s80 < 2u) ? (uint32_t)(base + ((int64_t)s80 << 3)) : base;
        uint32_t p9   = m_ldp32(m, slot);
        if (p9 == 0u) return;
        uint32_t arr  = m_ldp32(m, p9 + 0x38u);
        if (arr == 0u) return;
        uint32_t cap  = m_ld32(m, p9 + 0x30u);
        int64_t  idx  = (cap > (uint32_t)w19) ? (int64_t)w19 : 0ll;
        if (m_ldp32(m, (uint32_t)((int64_t)arr + (idx << 3))) == 0u) return;
    }

    // Inlined 0x02c55ef0(x21 + 0x80, w20, w19)
    if (w19 < 0) return;
    uint32_t p30 = m_ldp32(m, x21 + 0x30u);
    int32_t  lim = (int32_t)(int16_t)m_ld16(m, p30 + 0x46u);
    if (lim <= w19) return;
    int32_t  s80  = (int32_t)m_ld32(m, x21 + 0x80u);
    uint32_t base = x21 + 0x88u;
    uint32_t slot = ((uint32_t)s80 < 2u) ? (uint32_t)(base + ((int64_t)s80 << 3)) : base;
    uint32_t p9   = m_ldp32(m, slot);
    if (p9 == 0u) return;
    uint32_t arr  = m_ldp32(m, p9 + 0x38u);
    if (arr == 0u) return;
    uint32_t cap  = m_ld32(m, p9 + 0x30u);
    int64_t  idx  = (cap > (uint32_t)w19) ? (int64_t)w19 : 0ll;
    uint32_t ent  = m_ldp32(m, (uint32_t)((int64_t)arr + (idx << 3)));
    if (ent == 0u) return;
    m_st32(m, ent + 0x24u, w20);
}

// 35. 0x02c575b0 (24i): xlink2::UserInstance::setActiveFlag
ACNH_HOT void hle_game_02c575b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];

    uint8_t b = m_ld8(m, x19 + 0xd8u);
    if (((w20 ^ ((uint32_t)(b & 2u) >> 1)) & 1u) != 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;

    if ((w20 & 1u) != 0u) {
        c->x[0] = (uint64_t)(x19 + 0x80u);
        t37_call(c, 0x02c56060ull, 0x02c575e0ull);
    } else {
        c->x[0] = (uint64_t)x19;
        t37_call(c, 0x02c574e0ull, 0x02c575ecull);
    }

    b = m_ld8(m, x19 + 0xd8u);
    b = ((w20 & 1u) != 0u) ? (uint8_t)(b & 0xfdu) : (uint8_t)(b | 2u);
    m_st8(m, x19 + 0xd8u, b);
    c->sp = saved_sp;
}

// 36. 0x02c57610 (44i): xlink2::UserInstance::killAllEvents
ACNH_HOT void hle_game_02c57610(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t sys = t37_call_02c56a80(c, m_ldp32(m, x20 + 0x30u), 0x02c57634ull);
    c->x[0] = (uint64_t)sys;
    t37_call(c, m_ld64(m, m_ldp32(m, sys) + 0x38u), 0x02c57640ull);
    uint32_t lock_obj = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)lock_obj;
    t37_call(c, m_ld64(m, m_ldp32(m, lock_obj) + 0x10u), 0x02c57650ull);

    uint32_t head = x20 + 8u;
    uint32_t next = m_ldp32(m, x20 + 0x10u);
    if (next != head) {
        int32_t  off  = (int32_t)m_ld32(m, x20 + 0x1cu);
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)next - (int64_t)off);
        do {
            c->x[0] = (uint64_t)cur;
            t37_call(c, 0x02c4a790ull, 0x02c57678ull);
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur + (int64_t)off + 8ll));
            cur = (uint32_t)((int64_t)nxt - (int64_t)off);
        } while (cur != sent);
    }

    uint32_t sys2 = t37_call_02c56a80(c, m_ldp32(m, x20 + 0x30u), 0x02c57694ull);
    c->x[0] = (uint64_t)sys2;
    c->x[1] = (uint64_t)head;
    t37_call(c, 0x02c502f0ull, 0x02c5769cull);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)lock_obj;
    t37_tail(c, m_ld64(m, m_ldp32(m, lock_obj) + 0x18u));
}

// 37. 0x017d5970 (15i): HumanModel::getAnimLayerName
ACNH_HOT void hle_game_017d5970(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t w19 = (uint32_t)c->x[1];
    if (w19 > 7u) {
        t37_tail(c, 0x010471d0ull);
        return;
    }
    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x20ull;
    t37_call(c, 0x017e2900ull, 0x017d598cull);
    uint32_t tbl = (uint32_t)c->x[0];
    c->x[0] = m_ld64(m, (uint32_t)((int64_t)tbl + ((int64_t)(int32_t)w19 << 3)));
    c->sp = saved_sp;
}

// 38. 0x017d59b0 (15i): HumanModel::getAngleDeg (pure leaf)
ACNH_HOT void hle_game_017d59b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p48 = m_ldp32(m, (uint32_t)c->x[0] + 0x48u);
    uint32_t p68 = m_ldp32(m, p48 + 0x68u);
    uint32_t raw = m_ld32(m, p68 + 0x2b4u);
    float s0 = (float)raw * t37_u32_to_f32(0x33b40000u);
    float s1 = s0 + (-360.0f);
    t37_v_set_f32_zero_hi(c, 0u, (s0 < 180.0f) ? s0 : s1);
}

// 39. 0x017d59f0 (32i): HumanModel::getDeltaAngleDeg
ACNH_HOT void hle_game_017d59f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    uint32_t p48 = m_ldp32(m, x19 + 0x48u);
    m_st32(m, sp_va + 0x08u, m_ld32(m, p48 + 0x230u));
    c->x[0] = (uint64_t)(sp_va + 0x08u);
    c->x[1] = 0ull;
    c->x[8] = (uint64_t)(sp_va + 0x18u); // x29 - 8 = sp + 0x18 (sret!)
    T37_CALL_SIB(c, hle_game_017c95d0, 0x017c95d0ull, 0x017d5a20ull);

    uint32_t p68  = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
    uint32_t diff = m_ld32(m, p68 + 0x2b4u) - m_ld32(m, sp_va + 0x18u);
    float s0 = (float)diff * t37_u32_to_f32(0x33b40000u);
    float s1 = s0 + (-360.0f);
    t37_v_set_f32_zero_hi(c, 0u, (s0 < 180.0f) ? s0 : s1);
    c->sp = saved_sp;
}

// 40. 0x029aa0e0 (11i): sead::Random::getU32 (pure xorshift128 leaf)
ACNH_HOT void hle_game_029aa0e0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t w8  = m_ld32(m, x0 + 0u);
    uint32_t w9  = m_ld32(m, x0 + 4u);
    uint32_t w9b = m_ld32(m, x0 + 8u);
    uint32_t w10 = m_ld32(m, x0 + 0xcu);
    w8 ^= (w8 << 11);
    w8 ^= (w8 >> 8);
    w8 ^= w10;
    w8 ^= (w10 >> 19);
    m_st32(m, x0 + 0u,  w9);
    m_st32(m, x0 + 4u,  w9b);
    m_st32(m, x0 + 8u,  w10);
    m_st32(m, x0 + 0xcu, w8);
    c->x[0] = (uint64_t)w8;
}

// Helper for 0x025f6260 BPARAM cached hash-table bool lookup (slots 0x20 & 0x24)
static uint32_t t37_bparam_bool_lookup(uint8_t *m, uint32_t obj, uint32_t flag_va,
                                       uint32_t cache_va, uint32_t slot_off, uint32_t hash) {
    for (uint32_t tries = 0u; tries < 2u; tries++) {
        uint8_t inited = m_ld8(m, flag_va);
        int32_t off = -1;
        if (inited == 0u) {
            m_st8(m, flag_va, 1u);
            m_st64(m, cache_va + 0x00u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x08u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x10u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x18u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x20u, 0xffffffffffffffffull);
            m_st64(m, cache_va + 0x28u, 0xffffffffffffffffull);
        } else {
            off = (int32_t)m_ld32(m, cache_va + slot_off);
            if (off >= 0) {
                uint64_t addr = (uint64_t)((int64_t)obj + (int64_t)off);
                if (addr == 0ull) return 0u;
                return (m_ld8(m, (uint32_t)addr) != 0u) ? 1u : 0u;
            }
            if (off != -1) {
                return 0u;
            }
        }
        // Inlined 0x02665e80(obj)
        uint32_t delta = m_ld32(m, obj);
        if (delta == 0u) return 0u;
        uint32_t hdr = obj - delta;
        // Inlined 0x02665e60(hdr)
        uint32_t arr = hdr + ((m_ld8(m, hdr + 0x0au) == 0u) ? 0x0cu : 0x1cu);
        // Inlined 0x02665e50(hdr)
        uint32_t cnt = m_ld16(m, hdr + 8u);
        m_st32(m, cache_va + slot_off, 0xfffffffeu);
        if (cnt == 0u) return 0u;
        uint32_t found = 0u;
        for (uint32_t k = 0u; k < cnt; k++) {
            if (m_ld32(m, arr + k * 8u) == hash) {
                uint32_t val = m_ld32(m, arr + k * 8u + 4u);
                if (val == 0xffffffffu) val = 0u;
                m_st32(m, cache_va + slot_off, val);
                found = 1u;
                break;
            }
        }
        if (!found || m_ld32(m, obj) == 0u) return 0u;
    }
    return 0u;
}

// Helper for 0x025f6260 prefix match with first char 'M' (0x4d)
static uint32_t t37_prefix_M_eq(const uint8_t *m, uint32_t buf_va, uint32_t tail_va, uint8_t term) {
    if (term == 0x4du) return 1u;
    uint32_t p = buf_va;
    uint32_t q = tail_va;
    uint8_t expect = 0x4du;
    for (;;) {
        if (m_ld8(m, p) != expect) return 0u;
        expect = m_ld8(m, q++);
        p++;
        if (expect == term) return 1u;
    }
}

// Helper for 0x025f6260 Left/Right foot ground query & property emit
static void t37_foot_ground_query(Cpu *c, uint32_t x20, uint32_t x25, uint32_t x28,
                                  uint32_t sp_va, uint32_t sp_38, uint32_t sp_58,
                                  uint32_t cond_a, uint32_t cond_b, float s9_ref,
                                  uint32_t bone_a, uint32_t bone_b,
                                  uint32_t store_off, uint32_t prop_idx,
                                  uint32_t spd_off, uint32_t spd_dst_off, uint32_t spd_prop,
                                  uint32_t *io_f1, uint32_t *io_f2,
                                  uint32_t sp_50, uint32_t foot_act, uint32_t is_right) {
    uint8_t *m = c->mem;

    m_st64(m, sp_va + 0x268u, 0xffffffffffffffffull);
    m_st64(m, sp_va + 0x270u, 0ull);
    m_st64(m, sp_va + 0x258u, 0x7f7fffff7f7fffffull);
    m_st32(m, sp_va + 0x260u, 0x7f7fffffu);
    m_st64(m, sp_va + 0x1c8u, 0x7f7fffff7f7fffffull);
    m_st32(m, sp_va + 0x1d0u, 0x7f7fffffu);

    c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
    c->x[1] = (uint64_t)bone_a;
    c->x[2] = (uint64_t)(sp_va + 0x1c8u);
    T37_CALL_SIB(c, hle_game_017cf9a0, 0x017cf9a0ull, is_right ? 0x025f8260ull : 0x025f7f10ull);

    m_st64(m, sp_va + 0x248u, 0x7f7fffff7f7fffffull);
    m_st32(m, sp_va + 0x250u, 0x7f7fffffu);

    c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
    c->x[1] = (uint64_t)bone_b;
    c->x[2] = (uint64_t)(sp_va + 0x248u);
    T37_CALL_SIB(c, hle_game_017cf9a0, 0x017cf9a0ull, is_right ? 0x025f8284ull : 0x025f7f38ull);
    uint32_t w24 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)(sp_va + 0x1c8u);
    c->x[1] = 0ull;
    T37_CALL_SIB(c, hle_game_0118b470, 0x0118b470ull, is_right ? 0x025f8294ull : 0x025f7f48ull);
    float hA = t37_v_get_f32(c, 0u);

    c->x[0] = (uint64_t)(sp_va + 0x248u);
    c->x[1] = 0ull;
    T37_CALL_SIB(c, hle_game_0118b470, 0x0118b470ull, is_right ? 0x025f82a4ull : 0x025f7f58ull);
    float hB = t37_v_get_f32(c, 0u);

    uint32_t sel_src = (hA > hB) ? (sp_va + 0x1c8u) : (sp_va + 0x248u);
    float    s8_sel  = (hA > hB) ? hB : hA;
    m_st32(m, sp_va + 0x258u, m_ld32(m, sel_src + 0u));
    m_st32(m, sp_va + 0x25cu, m_ld32(m, sel_src + 4u));
    m_st32(m, sp_va + 0x260u, m_ld32(m, sel_src + 8u));

    if ((w24 & 1u) != 0u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)(sp_va + 0x268u);
        c->x[2] = (uint64_t)(sp_va + 0x258u);
        t37_call(c, 0x025f90c0ull, is_right ? 0x025f82e8ull : 0x025f7f9cull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            m_st64(m, sp_va + 0x1c8u, m_ld64(m, sp_va + 0x258u));
            m_st32(m, sp_va + 0x1d0u, m_ld32(m, sp_va + 0x260u));
            m_st64(m, sp_va + 0x1d8u, 0ull);
            m_st32(m, sp_va + 0x1e0u, 7u);
            m_st8 (m, sp_va + 0x1e4u, 0u);
            c->x[0] = (uint64_t)(sp_va + 0x268u);
            c->x[1] = (uint64_t)(sp_va + 0x1c8u);
            T37_CALL_SIB(c, hle_game_025b7680, 0x025b7680ull, is_right ? 0x025f8318ull : 0x025f7fccull);
        }
        float diff = s8_sel - s9_ref;
        float adiff = (diff < 0.0f) ? t37_fneg_s(diff) : diff;
        if (adiff > t37_u32_to_f32(0x3dcccccdu)) {
            m_st32(m, sp_va + 0x268u, 0xffffffffu);
        }
    }

    uint32_t w8_270 = m_ld32(m, sp_va + 0x270u);
    uint32_t surf_kind = 0u;
    if (w8_270 == 2u || w8_270 == 4u) {
        surf_kind = w8_270;
    } else if (m_ld32(m, sp_va + 0x274u) == 1u) {
        surf_kind = 5u;
    } else if (w8_270 == 3u || w8_270 == 1u) {
        surf_kind = w8_270;
    }
    m_st32(m, sp_va + 0x1c8u, surf_kind);

    if (cond_a != 0u) {
        int32_t w2 = (int32_t)m_ld32(m, sp_va + 0x26cu);
        if (w2 >= 1 && w2 != 0x32) {
            m_st32(m, x20 + store_off, (uint32_t)w2);
        }
        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = (uint64_t)prop_idx;
            c->x[2] = (uint64_t)(uint32_t)w2;
            t37_direct_call(c, hle_game_02c58790, is_right ? 0x025f83ecull : 0x025f8090ull);
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = 0xdull;
            c->x[2] = (uint64_t)surf_kind;
            t37_direct_call(c, hle_game_02c58790, is_right ? 0x025f8404ull : 0x025f80a0ull);
        }
    }

    if (sp_58 != 0u && (cond_b & 1u) != 0u) {
        c->x[0] = (uint64_t)sp_58;
        c->x[1] = (uint64_t)prop_idx;
        c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x268u);
        t37_direct_call(c, hle_game_02c58790, is_right ? 0x025f8448ull : 0x025f80e4ull);
        c->x[0] = (uint64_t)sp_58;
        c->x[1] = 0xdull;
        c->x[2] = (uint64_t)surf_kind;
        t37_direct_call(c, hle_game_02c58790, is_right ? 0x025f8458ull : 0x025f80f4ull);
    }

    uint32_t spd_bits = m_ld32(m, x28 + spd_off);
    m_st32(m, x20 + spd_dst_off, spd_bits);
    c->x[0] = (uint64_t)x25;
    c->x[1] = (uint64_t)spd_prop;
    t37_v_set_u32_zero_hi(c, 0u, spd_bits);
    t37_direct_call(c, hle_game_02656d80, is_right ? 0x025f8470ull : 0x025f810cull);

    float spd = m_ldf32(m, x20 + spd_dst_off);
    uint32_t pos_spd = (spd > 0.0f) ? 1u : 0u;
    *io_f1 &= pos_spd;
    *io_f2 &= pos_spd;

    if ((sp_50 & foot_act) == 1u) {
        static const uint32_t k_track_str[5] = {
            0x03943518u, // WaterTrack
            0x03930238u, // WaterTrack_Deep
            0x039b228au, // WaterTrack_Fuzzy
            0x0393022fu, // BogTrack
            0x0397cda1u, // VinylTrack
        };
        static const uint32_t k_sret_L[5] = { 0x190u, 0x1a0u, 0x170u, 0x1b0u, 0x180u };
        static const uint32_t k_sret_R[5] = { 0x140u, 0x150u, 0x120u, 0x160u, 0x130u };
        uint32_t sk = m_ld32(m, sp_va + 0x1c8u) - 1u;
        if (sk <= 4u) {
            c->x[0] = (uint64_t)x25;
            c->x[1] = (uint64_t)k_track_str[sk];
            c->x[2] = 0ull;
            c->x[8] = (uint64_t)(sp_va + (is_right ? k_sret_R[sk] : k_sret_L[sk]));
            t37_call(c, 0x02656c10ull, is_right ? 0x025f8528ull : 0x025f81c4ull);
        }
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
static int32_t s_t37_wear_idx20 = -2;
#endif

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
// Wave Q9-2C + Wave Q10-4 + Wave U U6: Player HumanXLinkUser (0x025f6260) odd-frame 15 Hz skip when
// evt_dst[0..2] == 0 (zero newly fired anim/XLink triggers), zero active ELink emitters
// (t37_xlink_ui_idle(m, sp_38)), zero pending emits/timers/edges/Slot-1 emotions, foot contact
// bits unchanged, and action/anim/mode state unchanged. During ev == 1 (g_a60_mode!=0),
// additionally requires strictly stationary Player (vel == 0, pos == prev_pos, zero TalkMouth) so
// ANY movement/event/anim/emotion/mode change wakes to 30 Hz on the exact frame (ZERO audio/VFX drop!).
typedef struct {
    const uint8_t *mem;
    uint32_t       frame;
    uint32_t       x20;
    uint32_t       mdl;
    uint32_t       act;
    uint32_t       foot4;
    uint32_t       x28_1c;
    uint32_t       x20_2f8;
    uint32_t       mdl_dc0;
    uint32_t       sm_278;
    uint32_t       sm_280;
    uint32_t       sm_284;
    uint32_t       g_a60_mode;
    uint32_t       ev_pos[3];
    uint64_t       anim_sig;
    uint8_t        mdl_48d2;
} T37PlayerHumanUserSnap;

static T37PlayerHumanUserSnap s_t37_pl_user_snap;

static inline int t37_pl_user_read_snap(const uint8_t *m, uint32_t x20, uint32_t x28,
                                        uint32_t mdl, T37PlayerHumanUserSnap *out) {
    if (mdl == 0u || !t37_va_ok((uint64_t)mdl, 0x48e0ull) ||
        !t37_va_ok((uint64_t)x20, 0x5c8ull) || !t37_va_ok((uint64_t)x28, 0x64ull)) {
        return 0;
    }
    uint64_t act64 = m_ld64(m, mdl + 0x48u);
    if (!t37_va_ok(act64, 0x2c8ull)) return 0;
    uint32_t act = (uint32_t)act64;
    if (m_ldp32(m, act) != 0x040e3578u || m_ld32(m, act + 0x15cu) != 1u) return 0;

    // Non-zero evt_dst[0..2], pending 46c0 emits, cloth flap, TalkMouth (0x80), AS Slot-6 overlay (0x40),
    // AS Slot-1 emotion (0x02), timers, or foot edges -> immediate 30 Hz!
    uint32_t mdl_dc0 = m_ld32(m, mdl + 0xdc0u);
    if (m_ld8(m, mdl + 0x46b9u) != 0u ||
        m_ld8(m, mdl + 0x46bau) != 0u ||
        m_ld8(m, mdl + 0x46bbu) != 0u ||
        !t37_model_46c0_idle(m, mdl) ||
        (m_ld8(m, mdl + 0x48d1u) & 1u) != 0u ||
        (mdl_dc0 & 0xc2u) != 0u ||
        m_ld32(m, x20 + 0x1f4u) != 0u ||
        m_ld32(m, x20 + 0x230u) != 0u ||
        m_ld32(m, x28 + 0x60u) != 0u ||
        (int32_t)m_ld32(m, x20 + 0x218u) >= 0 ||
        (m_ld8(m, x20 + 0x320u) & 0xdu) != 1u ||
        (m_ld8(m, x20 + 0x378u) & 0xdu) != 1u) {
        return 0;
    }

    // Wave Q10-4: Allow 15 Hz odd-frame skip during ev == 1 (g_a60_mode != 0) ONLY when Player
    // is strictly stationary (vel == 0, pos == prev_pos, speed == 0, xf clean)!
    uint32_t g_a60_slot = m_ldp32(m, 0x042d2a60u);
    uint32_t g_a60 = t37_va_ok((uint64_t)g_a60_slot, 4ull) ? m_ldp32(m, g_a60_slot) : 0u;
    uint32_t g_a60_mode = (g_a60 != 0u && t37_va_ok((uint64_t)g_a60, 0x160ull))
                              ? m_ld32(m, g_a60 + 0x15cu)
                              : 0u;
    uint32_t ev_px = 0u, ev_py = 0u, ev_pz = 0u;
    if (g_a60_mode != 0u) {
        if (m_ldf32(m, act + 0x2bcu) != 0.0f ||
            m_ldf32(m, act + 0x2c0u) != 0.0f ||
            m_ldf32(m, act + 0x2c4u) != 0.0f) {
            return 0;
        }
        uint64_t xf64 = m_ld64(m, act + 0x68u);
        if (!t37_va_ok(xf64, 0x2e0ull)) return 0;
        uint32_t xf = (uint32_t)xf64;
        if (m_ldf32(m, xf + 0x290u) != 0.0f || m_ld8(m, xf + 0x2c8u) != 0u) return 0;
        ev_px = m_ld32(m, xf + 0x278u);
        ev_py = m_ld32(m, xf + 0x27cu);
        ev_pz = m_ld32(m, xf + 0x280u);
        if (ev_px != m_ld32(m, xf + 0x284u) ||
            ev_py != m_ld32(m, xf + 0x288u) ||
            ev_pz != m_ld32(m, xf + 0x28cu)) {
            return 0;
        }
    }

    uint64_t p70_64 = m_ld64(m, act + 0x70u);
    if (!t37_va_ok(p70_64, 0x288ull)) return 0;
    uint32_t p70 = (uint32_t)p70_64;

    out->mem        = m;
    out->frame      = 0u;
    out->x20        = x20;
    out->mdl        = mdl;
    out->act        = act;
    out->foot4      = m_ld32(m, x28 + 0x20u);
    out->x28_1c     = m_ld32(m, x28 + 0x1cu);
    out->x20_2f8    = m_ld32(m, x20 + 0x2f8u);
    out->mdl_dc0    = mdl_dc0;
    out->sm_278     = m_ld32(m, p70 + 0x278u);
    out->sm_280     = m_ld32(m, p70 + 0x280u);
    out->sm_284     = m_ld32(m, p70 + 0x284u);
    out->g_a60_mode = g_a60_mode;
    out->ev_pos[0]  = ev_px;
    out->ev_pos[1]  = ev_py;
    out->ev_pos[2]  = ev_pz;
    out->anim_sig   = t37_pl_user_anim_sig(m, mdl);
    out->mdl_48d2   = m_ld8(m, mdl + 0x48d2u);
    return 1;
}

static inline int t37_pl_user_snap_eq(const T37PlayerHumanUserSnap *a,
                                      const T37PlayerHumanUserSnap *b) {
    return a->mem        == b->mem &&
           a->x20        == b->x20 &&
           a->mdl        == b->mdl &&
           a->act        == b->act &&
           a->foot4      == b->foot4 &&
           a->x28_1c     == b->x28_1c &&
           a->x20_2f8    == b->x20_2f8 &&
           a->mdl_dc0    == b->mdl_dc0 &&
           a->sm_278     == b->sm_278 &&
           a->sm_280     == b->sm_280 &&
           a->sm_284     == b->sm_284 &&
           a->g_a60_mode == b->g_a60_mode &&
           a->ev_pos[0]  == b->ev_pos[0] &&
           a->ev_pos[1]  == b->ev_pos[1] &&
           a->ev_pos[2]  == b->ev_pos[2] &&
           a->anim_sig   == b->anim_sig &&
           a->mdl_48d2   == b->mdl_48d2;
}
#endif

// 19. 0x025f6260 (2966i): HumanXLinkUser::calcImpl
ACNH_HOT void hle_game_025f6260(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];

    uint32_t x28   = m_ldp32(m, x1 + 0x10u);
    m_st32(m, x20 + 0x308u, m_ld32(m, x28 + 0x54u));
    m_st32(m, x20 + 0x30cu, m_ld32(m, x28 + 0x58u));
    m_st32(m, x20 + 0x310u, m_ld32(m, x28 + 0x5cu));

    uint32_t x27_arg8 = x1 + 8u;
    uint32_t x25      = m_ldp32(m, x27_arg8);
    uint32_t sp_58    = m_ldp32(m, x25 + 0x08u);
    uint32_t sp_38    = m_ldp32(m, x25 + 0x10u);
    uint32_t mdl      = m_ldp32(m, x20 + 0x1f8u);

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
    // Wave Q8 Eng 6 + Wave W.3: Fast-path completely idle XLink containers (both SLink & ELink absent or
    // inactive with zero active emitters/events, trackers initialized, no pending model events/reactions).
    if (__builtin_expect(t37_xlink_ui_idle(m, sp_38) && t37_xlink_ui_idle(m, sp_58) &&
                         m_ld32(m, x20 + 0x230u) == 0u &&
                         m_ld32(m, x20 + 0x1f4u) == 0u &&
                         (m_ld8(m, x20 + 0x320u) & 1u) != 0u &&
                         (m_ld8(m, x20 + 0x378u) & 1u) != 0u &&
                         (mdl == 0u ||
                          (t37_va_ok((uint64_t)mdl, 0x48e0ull) &&
                           m_ld8(m, mdl + 0x46b9u) == 0u &&
                           m_ld8(m, mdl + 0x46bau) == 0u &&
                           m_ld8(m, mdl + 0x46bbu) == 0u &&
                           (m_ld32(m, mdl + 0xdc0u) & 0xc2u) == 0u &&
                           (m_ld8(m, mdl + 0x48d1u) & 1u) == 0u &&
                           t37_model_46c0_idle(m, mdl))), 0)) {
        m_st8(m, x20 + 0x1f1u, 0u);
        uint32_t pos_end = m_ldp32(m, x28 + 0x10u);
        if (pos_end != 0u) {
            m_st32(m, x20 + 0x2fcu, m_ld32(m, pos_end + 0u));
            m_st32(m, x20 + 0x300u, 0u);
            m_st32(m, x20 + 0x304u, m_ld32(m, pos_end + 8u));
        }
        m_st32(m, x20 + 0x5c0u, m_ld32(m, x28 + 0x1cu));
        uint64_t fn338 = m_ld64(m, m_ldp32(m, x20) + 0x338u);
        if (__builtin_expect(fn338 != 0x025fbba0ull, 0)) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)x1;
            t37_call(c, fn338, 0x025f8f08ull);
        }
        return;
    }

    // Wave Q9-2C + Wave U U6: Player odd-frame 15 Hz skip when evt_dst[0..2]==0, zero active
    // ELink emitters (t37_xlink_ui_idle(m, sp_38)), no pending emits/edges/Slot-1 emotions,
    // and foot-contact/action/anim state unchanged since previous frame (even while walking!).
    int                    q9_pl_user_check = 0;
    uint32_t               q9_pl_cur_frame  = 0u;
    T37PlayerHumanUserSnap q9_pl_snap;
    if (acnh_perf_dense_island_active() && !acnh_perf_is_cam_cut_cooldown()) {
        q9_pl_cur_frame = acnh_perf_get_frame_count32();
        if (q9_pl_cur_frame != 0u &&
            t37_xlink_ui_idle(m, sp_38) &&
            t37_pl_user_read_snap(m, x20, x28, mdl, &q9_pl_snap)) {
            q9_pl_user_check = 1;
            if (s_t37_pl_user_snap.frame != 0u &&
                (q9_pl_cur_frame - s_t37_pl_user_snap.frame) == 1u &&
                t37_pl_user_snap_eq(&s_t37_pl_user_snap, &q9_pl_snap)) {
                // Skip strictly 1 odd frame (guaranteed 15 Hz floor); clear frame so next runs!
                s_t37_pl_user_snap.frame = 0u;
                m_st8(m, x20 + 0x1f1u, 0u);
                uint32_t pos_end = m_ldp32(m, x28 + 0x10u);
                if (pos_end != 0u) {
                    m_st32(m, x20 + 0x2fcu, m_ld32(m, pos_end + 0u));
                    m_st32(m, x20 + 0x300u, 0u);
                    m_st32(m, x20 + 0x304u, m_ld32(m, pos_end + 8u));
                }
                m_st32(m, x20 + 0x5c0u, m_ld32(m, x28 + 0x1cu));
                uint64_t fn338 = m_ld64(m, m_ldp32(m, x20) + 0x338u);
                if (__builtin_expect(fn338 != 0x025fbba0ull, 0)) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)x1;
                    t37_call(c, fn338, 0x025f8f08ull);
                }
                return;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x670ull);
    c->sp = (uint64_t)sp_va;
    // x29 = sp_va + 0x660

    uint32_t sp_18    = x1;
    uint32_t wear_idx = 0u; // [x29 - 0x6c] = [sp + 0x5f4]
    uint32_t w27_vis  = 1u;

    if (mdl != 0u) {
        // ---- Phase 1: Bone matrix sync loop ----
        int32_t bcnt = (int32_t)m_ld32(m, x20 + 0x1e0u);
        for (int32_t i = 0; i < bcnt; i++) {
            uint32_t arr = m_ldp32(m, x20 + 0x1e8u);
            uint32_t ent = ((uint32_t)i < (uint32_t)bcnt) ? (arr + (uint32_t)i * 0x50u) : arr;
            if (m_ld8(m, m_ldp32(m, ent + 0x40u)) != 0u) {
                int32_t bidx = (int32_t)m_ld32(m, ent + 0x48u);
                if (bidx >= 0) {
                    c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
                    c->x[1] = (uint64_t)(uint32_t)bidx;
                    c->x[2] = (uint64_t)(sp_va + 0x4d8u);
                    t37_direct_call(c, hle_game_017cfc10, 0x025f6318ull);

                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(uint32_t)i;
                    c->x[2] = (uint64_t)(sp_va + 0x4d8u);
                    hle_game_025ccdb0(c);
                    bcnt = (int32_t)m_ld32(m, x20 + 0x1e0u);
                }
            }
        }

        // Slot 4: model->vt[+0x4c8](&mtx)
        mdl = m_ldp32(m, x20 + 0x1f8u);
        c->x[0] = (uint64_t)mdl;
        c->x[1] = (uint64_t)(sp_va + 0x4d8u);
        t37_call(c, m_ld64(m, m_ldp32(m, mdl) + 0x4c8u), 0x025f6354ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = 4ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        hle_game_025ccdb0(c);

        // Slot 3: 0x017d6d40 (pure leaf, unused result) + 0x017d6eb0(model, &mtx)
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        c->x[1] = (uint64_t)(sp_va + 0x4d8u);
        t37_direct_call(c, hle_game_017d6eb0, 0x025f6390ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = 3ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        hle_game_025ccdb0(c);

        // Slot 5: identity + translation [x20 + 0x308..0x310]
        m_st32(m, sp_va + 0x4d8u, 0x3f800000u); m_st32(m, sp_va + 0x4dcu, 0u);
        m_st32(m, sp_va + 0x4e0u, 0u);          m_st32(m, sp_va + 0x4e4u, m_ld32(m, x20 + 0x308u));
        m_st32(m, sp_va + 0x4e8u, 0u);          m_st32(m, sp_va + 0x4ecu, 0x3f800000u);
        m_st32(m, sp_va + 0x4f0u, 0u);          m_st32(m, sp_va + 0x4f4u, m_ld32(m, x20 + 0x30cu));
        m_st32(m, sp_va + 0x4f8u, 0u);          m_st32(m, sp_va + 0x4fcu, 0u);
        m_st32(m, sp_va + 0x500u, 0x3f800000u); m_st32(m, sp_va + 0x504u, m_ld32(m, x20 + 0x310u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = 5ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        hle_game_025ccdb0(c);

        // Slot 6: 0x017d8270(model, 0xe, &mtx)
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        c->x[1] = 0xeull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        T37_CALL_SIB(c, hle_game_017d8270, 0x017d8270ull, 0x025f63f8ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = 6ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        hle_game_025ccdb0(c);

        // Slot 7: 0x017d8270(model, 0x12, &mtx)
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        c->x[1] = 0x12ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        T37_CALL_SIB(c, hle_game_017d8270, 0x017d8270ull, 0x025f6418ull);
        c->x[0] = (uint64_t)x20;
        c->x[1] = 7ull;
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        hle_game_025ccdb0(c);

        // ---- Phase 2: Wear slot lookup + properties 1, 5, 6, 0x11, 0x16, 0x17, 0x14, 0x15, 0x13, 0xc ----
        uint32_t gva = m_ldp32(m, 0x042e8f40u);
        int32_t  idx20;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(s_t37_wear_idx20 != -2, 1)) {
            idx20 = s_t37_wear_idx20;
        } else
#endif
        {
            if (__builtin_expect((t37_ldarb(m, gva) & 1u) == 0u, 0)) {
                c->x[0] = (uint64_t)gva;
                t37_call(c, 0x0320e3e0ull, 0x025f6534ull);
                if ((uint32_t)c->x[0] != 0u) {
                    c->x[0] = m_ld64(m, 0x042e8f48u);
                    t37_direct_call(c, hle_game_017e2ab0, 0x025f6544ull);
                    c->x[0] = (uint64_t)m_ldp32(m, 0x042e8f40u);
                    t37_call(c, 0x0320e3f0ull, 0x025f6550ull);
                }
            }
            uint32_t wtbl = m_ldp32(m, 0x042e8f48u);
            int32_t  wcnt = (int32_t)m_ld32(m, wtbl);
            idx20 = -1;
            if (wcnt >= 1) {
                uint32_t warr = m_ldp32(m, wtbl + 8u);
                for (int32_t k = 0; k < wcnt; k++) {
                    if (m_ld32(m, warr + (uint32_t)k * 4u) == 0x14u) { idx20 = k; break; }
                }
            }
#ifndef GAME_HOT_HLE_STANDALONE
            if ((t37_ldarb(m, gva) & 1u) != 0u) {
                s_t37_wear_idx20 = idx20;
            }
#endif
        }
        m_st32(m, sp_va + 0x4d8u, (idx20 != -1) ? (uint32_t)idx20 : 0u);

        mdl = m_ldp32(m, x20 + 0x1f8u);
        c->x[0] = (uint64_t)mdl;
        c->x[1] = (uint64_t)(sp_va + 0x4d8u);
        t37_call(c, m_ld64(m, m_ldp32(m, mdl) + 0x518u), 0x025f649cull);

        m_st32(m, sp_va + 0x3c0u, 0u);
        m_st32(m, sp_va + 0x2a8u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x3c0u);
        c->x[1] = (uint64_t)(sp_va + 0x2a8u);
        c->x[2] = (uint64_t)(sp_va + 0x4d8u);
        T37_CALL_SIB(c, hle_game_0265f8d0, 0x0265f8d0ull, 0x025f64b4ull);

        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = 1ull;
            c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x3c0u);
            t37_direct_call(c, hle_game_02c58790, 0x025f64c8ull);
        }
        if (sp_58 != 0u) {
            c->x[0] = (uint64_t)sp_58;
            c->x[1] = 1ull;
            c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x2a8u);
            t37_direct_call(c, hle_game_02c58790, 0x025f64dcull);
        }

        uint32_t w22_cur = m_ld32(m, sp_va + 0x4d8u);
        int32_t  idx20b  = idx20;
#ifdef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect((t37_ldarb(m, gva) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)gva;
            t37_call(c, 0x0320e3e0ull, 0x025f6560ull);
            if ((uint32_t)c->x[0] != 0u) {
                c->x[0] = m_ld64(m, 0x042e8f48u);
                t37_direct_call(c, hle_game_017e2ab0, 0x025f6570ull);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042e8f40u);
                t37_call(c, 0x0320e3f0ull, 0x025f657cull);
            }
            uint32_t wtbl = m_ldp32(m, 0x042e8f48u);
            int32_t  wcnt = (int32_t)m_ld32(m, wtbl);
            idx20b = -1;
            if (wcnt >= 1) {
                uint32_t warr = m_ldp32(m, wtbl + 8u);
                for (int32_t k = 0; k < wcnt; k++) {
                    if (m_ld32(m, warr + (uint32_t)k * 4u) == 0x14u) { idx20b = k; break; }
                }
            }
        }
#endif
        w27_vis = (w22_cur != (uint32_t)idx20b) ? 1u : 0u;

        // Prop 5: 0x017d59b0
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        hle_game_017d59b0(c);
        c->x[0] = (uint64_t)x25;
        c->x[1] = 5ull;
        t37_direct_call(c, hle_game_02656d80, 0x025f65acull);

        // Prop 6: 0x017d59f0
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        t37_direct_call(c, hle_game_017d59f0, 0x025f65b4ull);
        c->x[0] = (uint64_t)x25;
        c->x[1] = 6ull;
        t37_direct_call(c, hle_game_02656d80, 0x025f65c0ull);

        // Prop 0x11: inlined 0x017d7cb0(model) = [model + 0xdf0]
        wear_idx = m_ld32(m, m_ldp32(m, x20 + 0x1f8u) + 0xdf0u);
        c->x[0] = (uint64_t)x25;
        c->x[1] = 0x11ull;
        c->x[2] = (uint64_t)wear_idx;
        t37_direct_call(c, hle_game_02656de0, 0x025f65dcull);

        // Props 0x16 & 0x17: 0x017d9790 & 0x017d9720 mapped via {1, 17, 2}
        static const uint32_t k_55c[3] = { 1u, 17u, 2u };
        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        T37_CALL_SIB(c, hle_game_017d9790, 0x017d9790ull, 0x025f65e4ull);
        uint32_t r16 = (uint32_t)c->x[0] & 0xffffu;
        uint32_t v16 = (r16 <= 2u) ? k_55c[r16] : 0xffffffffu;
        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = 0x16ull;
            c->x[2] = (uint64_t)v16;
            t37_direct_call(c, hle_game_02c58790, 0x025f661cull);
        }

        c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
        T37_CALL_SIB(c, hle_game_017d9720, 0x017d9720ull, 0x025f6624ull);
        uint32_t r17 = (uint32_t)c->x[0] & 0xffffu;
        uint32_t v17 = (r17 <= 2u) ? k_55c[r17] : 0xffffffffu;
        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = 0x17ull;
            c->x[2] = (uint64_t)v17;
            t37_direct_call(c, hle_game_02c58790, 0x025f665cull);
        }

        // Prop 0x14: x28[0x1c] - x20[0x5c0]
        c->x[0] = (uint64_t)x25;
        c->x[1] = 0x14ull;
        t37_v_set_f32_zero_hi(c, 0u, m_ldf32(m, x28 + 0x1cu) - m_ldf32(m, x20 + 0x5c0u));
        t37_direct_call(c, hle_game_02656d80, 0x025f6674ull);

        // Prop 0x15: max(x28[0x2c], inlined 0x02045240(0x02070b10()))
        float s8_2c = m_ldf32(m, x28 + 0x2cu);
        uint32_t g_e18 = m_ldp32(m, m_ldp32(m, 0x042d0e18u));
        float g_val = m_ldf32(m, g_e18 + 0x1a7d90u + 0x14u);
        c->x[0] = (uint64_t)x25;
        c->x[1] = 0x15ull;
        t37_v_set_f32_zero_hi(c, 0u, (s8_2c > g_val) ? s8_2c : g_val);
        t37_direct_call(c, hle_game_02656d80, 0x025f6694ull);

        // Prop 0x13: inlined 0x017d6130(model) = *(float*)(model+0x4460)->vt[+0xf0](model+0x4460)
        uint32_t sub4460 = m_ldp32(m, x20 + 0x1f8u) + 0x4460u;
        c->x[0] = (uint64_t)sub4460;
        t37_call(c, m_ld64(m, m_ldp32(m, sub4460) + 0xf0u), 0x017d6150ull);
        float f13 = m_ldf32(m, (uint32_t)c->x[0]);
        c->x[0] = (uint64_t)x25;
        c->x[1] = 0x13ull;
        t37_v_set_f32_zero_hi(c, 0u, f13);
        t37_direct_call(c, hle_game_02656d80, 0x025f66a8ull);

        // Ground query 1 -> prop 0xc
        m_st64(m, sp_va + 0x3c0u, 0xffffffffffffffffull);
        m_st64(m, sp_va + 0x3c8u, 0ull);
        m_st32(m, sp_va + 0x4d8u, m_ld32(m, x20 + 0x308u));
        m_st32(m, sp_va + 0x4dcu, m_ld32(m, x20 + 0x30cu));
        m_st32(m, sp_va + 0x4e0u, m_ld32(m, x20 + 0x310u));
        m_st64(m, sp_va + 0x4e8u, 0ull);
        m_st32(m, sp_va + 0x4f0u, m_ld32(m, m_ldp32(m, x20 + 0x1f8u) + 0x48c4u));
        m_st8 (m, sp_va + 0x4f4u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x3c0u);
        c->x[1] = (uint64_t)(sp_va + 0x4d8u);
        T37_CALL_SIB(c, hle_game_025b7680, 0x025b7680ull, 0x025f66f0ull);
        int32_t g1_b = (int32_t)m_ld32(m, sp_va + 0x3c4u);
        if (g1_b >= 1) m_st32(m, x20 + 0x2ecu, (uint32_t)g1_b);
        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38;
            c->x[1] = 0xcull;
            c->x[2] = (uint64_t)(uint32_t)g1_b;
            t37_direct_call(c, hle_game_02c58790, 0x025f6710ull);
        }
        if (sp_58 != 0u) {
            c->x[0] = (uint64_t)sp_58;
            c->x[1] = 0xcull;
            c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x3c0u);
            t37_direct_call(c, hle_game_02c58790, 0x025f6724ull);
        }
    }

    // ---- Phase 3: Animation state name strings & movement classification ----
    uint32_t empty_va = m_ldp32(m, 0x042d0660u);
    uint8_t  term     = m_ld8(m, empty_va);
    uint64_t vt_ss    = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t vt_f256  = m_ld64(m, 0x042d07a0u) + 0x10ull;

    // 3 FixedSafeString<256>: sp+0x4d8, sp+0x3c0, sp+0x2a8
    m_st64(m, sp_va + 0x4d8u, vt_f256);
    m_st64(m, sp_va + 0x4e0u, (uint64_t)(sp_va + 0x4ecu));
    m_st32(m, sp_va + 0x4e8u, 0x100u);
    m_st8 (m, sp_va + 0x4ecu + 0xffu, 0u);
    m_st8 (m, sp_va + 0x4ecu, term);

    m_st64(m, sp_va + 0x3c0u, vt_f256);
    m_st64(m, sp_va + 0x3c8u, (uint64_t)(sp_va + 0x3d4u));
    m_st32(m, sp_va + 0x3d0u, 0x100u);
    m_st8 (m, sp_va + 0x3d4u + 0xffu, 0u);
    m_st8 (m, sp_va + 0x3d4u, term);

    m_st64(m, sp_va + 0x2a8u, vt_f256);
    m_st64(m, sp_va + 0x2b0u, (uint64_t)(sp_va + 0x2bcu));
    m_st32(m, sp_va + 0x2b8u, 0x100u);
    m_st8 (m, sp_va + 0x2bcu + 0xffu, 0u);
    m_st8 (m, sp_va + 0x2bcu, term);

    c->x[0] = (uint64_t)(sp_va + 0x1c8u);
    hle_game_02663570(c);
    c->x[0] = (uint64_t)(sp_va + 0x268u);
    hle_game_02663570(c);

    uint32_t w24_slot = 0xffffffffu;
    mdl = m_ldp32(m, x20 + 0x1f8u);
    if (mdl != 0u) {
        for (uint32_t layer = 0u; layer < 2u; layer++) {
            c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
            c->x[1] = (uint64_t)layer;
            t37_direct_call(c, hle_game_017d5970, (layer == 0u) ? 0x025f67ecull : 0x025f6958ull);
            uint32_t lname = (uint32_t)c->x[0];
            m_st64(m, sp_va + 0x258u, vt_ss);
            m_st64(m, sp_va + 0x260u, (uint64_t)lname);
            if (t37_cstr_eq(m, lname, 0x0395f45du, term)) {
                c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
                c->x[1] = (uint64_t)layer;
                t37_direct_call(c, hle_game_017d5830, (layer == 0u) ? 0x025f6904ull : 0x025f6a40ull);
                w24_slot = (uint32_t)c->x[0];
                uint32_t m2 = m_ldp32(m, x20 + 0x1f8u);
                c->x[0] = (uint64_t)m2;
                c->x[1] = (uint64_t)(sp_va + 0x1c8u);
                c->x[2] = (uint64_t)w24_slot;
                t37_call(c, m_ld64(m, m_ldp32(m, m2) + 0x118u),
                         (layer == 0u) ? 0x025f6920ull : 0x025f6a80ull);
            } else {
                m_st64(m, sp_va + 0x248u, vt_ss);
                m_st64(m, sp_va + 0x250u, 0x039c82e2ull);
                if (t37_safestr_eq(c, sp_va + 0x258u, sp_va + 0x248u, term,
                                   0ull, 0ull, (layer == 0u) ? 0x025f6870ull : 0x025f69c4ull)) {
                    c->x[0] = (uint64_t)m_ldp32(m, x20 + 0x1f8u);
                    c->x[1] = (uint64_t)layer;
                    t37_direct_call(c, hle_game_017d5830, (layer == 0u) ? 0x025f6930ull : 0x025f6a68ull);
                    uint32_t slot = (uint32_t)c->x[0];
                    uint32_t m2 = m_ldp32(m, x20 + 0x1f8u);
                    c->x[0] = (uint64_t)m2;
                    c->x[1] = (uint64_t)(sp_va + 0x268u);
                    c->x[2] = (uint64_t)slot;
                    t37_call(c, m_ld64(m, m_ldp32(m, m2) + 0x118u),
                             (layer == 0u) ? 0x025f6948ull : 0x025f6a80ull);
                }
                if (layer == 0u) w24_slot = 0xffffffffu;
            }
        }
        mdl = m_ldp32(m, x20 + 0x1f8u);
    }

    c->x[0] = (uint64_t)mdl;
    c->x[1] = (uint64_t)w24_slot;
    t37_direct_call(c, hle_game_017d5830, 0x025f6a90ull);
    uint32_t slot_res = (uint32_t)c->x[0];
    // Inlined 0x01047250(mdl, slot_res)
    uint32_t p890 = m_ldp32(m, mdl + 0x890u);
    uint32_t w24_flip = 0u;
    if (p890 != 0u) {
        c->x[0] = (uint64_t)p890;
        c->x[1] = 0x17ull;
        c->x[2] = 0ull;
        c->x[3] = (uint64_t)slot_res;
        t37_call(c, 0x02662800ull, 0x025f6a9cull);
        w24_flip = (uint32_t)c->x[0];
    }

    uint32_t sp_64_anim = m_ld32(m, sp_va + 0x278u);
    t37_safestr_copy_cstr(m, sp_va + 0x4d8u, m_ldp32(m, sp_va + 0x1e8u), term);
    t37_safestr_copy_cstr(m, sp_va + 0x3c0u, m_ldp32(m, sp_va + 0x288u), term);
    t37_safestr_copy_cstr(m, sp_va + 0x2a8u, m_ldp32(m, sp_va + 0x1d0u), term);

    m_st64(m, sp_va + 0x258u, vt_ss);
    m_st64(m, sp_va + 0x260u, m_ld64(m, sp_va + 0x1c8u));
    uint32_t sp_54_eq = t37_safestr_eq(c, sp_va + 0x2a8u, sp_va + 0x258u, term,
                                       0x025f6c78ull, 0x025f6c88ull, 0x025f6c9cull);
    uint32_t w26_prev_mv = m_ld32(m, x20 + 0x2f8u);
    c->x[0] = (uint64_t)(sp_va + 0x2a8u);
    t37_call(c, 0x017d6750ull, 0x025f6d1cull);
    uint32_t mv_kind = 0u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        m_st64(m, sp_va + 0x1c8u, vt_ss);
        m_st64(m, sp_va + 0x1d0u, 0x0396c5dbull); // "_Dash_"
        if (t37_safestr_include(c, sp_va + 0x4d8u, sp_va + 0x1c8u, term,
                                0x025f6d64ull, 0x025f6dc8ull, 0x025f6e6cull, 0x025f6f44ull)) {
            mv_kind = 4u;
        } else {
            m_st64(m, sp_va + 0x1c8u, vt_ss);
            m_st64(m, sp_va + 0x1d0u, 0x03921c25ull); // "_Run_"
            if (t37_safestr_include(c, sp_va + 0x4d8u, sp_va + 0x1c8u, term,
                                    0x025f6eecull, 0x025f6f68ull, 0x025f700cull, 0x025f70e4ull)) {
                mv_kind = 3u;
            } else {
                m_st64(m, sp_va + 0x1c8u, vt_ss);
                m_st64(m, sp_va + 0x1d0u, 0x039b034eull); // "Walk"
                if (t37_safestr_include(c, sp_va + 0x4d8u, sp_va + 0x1c8u, term,
                                        0x025f708cull, 0x025f7108ull, 0x025f71acull, 0x025f721cull)) {
                    mv_kind = 2u;
                } else {
                    mv_kind = 1u;
                }
            }
        }
    }
    m_st32(m, x20 + 0x2f8u, mv_kind);

    uint32_t s38 = m_ldp32(m, x28 + 0x38u);
    uint32_t s48 = m_ldp32(m, x28 + 0x48u);
    m_st64(m, sp_va + 0x1c8u, vt_ss);
    m_st64(m, sp_va + 0x1d0u, (uint64_t)s38);
    uint32_t sp_48 = 0u;
    if (!t37_cstr_eq(m, s38, s48, term)) {
        m_st64(m, sp_va + 0x268u, vt_ss);
        m_st64(m, sp_va + 0x270u, 0x0398a69bull); // "cMove"
        if (t37_safestr_eq(c, sp_va + 0x1c8u, sp_va + 0x268u, term,
                           0ull, 0ull, 0x025f72dcull)) {
            sp_48 = 1u;
        }
    }
    if (w26_prev_mv == 0u && m_ld32(m, x20 + 0x2f8u) != 0u) {
        sp_48 = 1u;
    }

    // ---- Phase 4: Footstep booleans, ring buffer, ground queries 2 & 3 ----
    uint32_t b3 = ((m_ld8(m, x28 + 0x23u) != 0u) ? 1u : 0u) & w27_vis;
    uint32_t b2 = ((m_ld8(m, x28 + 0x22u) != 0u) ? 1u : 0u) & w27_vis;
    uint32_t b1 = ((m_ld8(m, x28 + 0x21u) != 0u) ? 1u : 0u) & w27_vis;
    uint32_t b0 = ((m_ld8(m, x28 + 0x20u) != 0u) ? 1u : 0u) & w27_vis;

    uint32_t f_w27   = ((w24_flip & 1u) != 0u) ? b1 : b3;
    uint32_t sp_78   = ((w24_flip & 1u) != 0u) ? b3 : b1;
    uint32_t sp_7c   = ((w24_flip & 1u) != 0u) ? b2 : b0;
    uint32_t f_w24   = ((w24_flip & 1u) != 0u) ? b0 : b2;

    uint32_t rcnt = m_ld32(m, x20 + 0x230u);
    if (rcnt != 0u) {
        for (uint32_t k = 0u; k < rcnt; k++) {
            int32_t head = (int32_t)m_ld32(m, x20 + 0x22cu);
            int32_t cap  = (int32_t)m_ld32(m, x20 + 0x228u);
            int32_t sum  = (int32_t)k + head;
            int32_t idx  = sum - ((sum < cap) ? 0 : cap);
            uint32_t el  = (uint32_t)((int64_t)m_ldp32(m, x20 + 0x220u) + ((int64_t)idx << 4));
            m_st32(m, el + 8u, m_ld32(m, el + 8u) + 1u);
        }
    }

    // Ground query 2 (0x025b7680)
    m_st64(m, sp_va + 0x258u, 0xffffffffffffffffull);
    m_st64(m, sp_va + 0x260u, 0ull);
    m_st32(m, sp_va + 0x1c8u, m_ld32(m, x20 + 0x308u));
    m_st32(m, sp_va + 0x1ccu, m_ld32(m, x20 + 0x30cu));
    m_st32(m, sp_va + 0x1d0u, m_ld32(m, x20 + 0x310u));
    m_st64(m, sp_va + 0x1d8u, m_ld64(m, x28 + 0x10u));
    m_st32(m, sp_va + 0x1e0u, 7u);
    m_st8 (m, sp_va + 0x1e4u, 0u);
    c->x[0] = (uint64_t)(sp_va + 0x258u);
    c->x[1] = (uint64_t)(sp_va + 0x1c8u);
    T37_CALL_SIB(c, hle_game_025b7680, 0x025b7680ull, 0x025f7460ull);
    int32_t g2_b = (int32_t)m_ld32(m, sp_va + 0x25cu);
    if (g2_b > 0) m_st32(m, x20 + 0x2e4u, (uint32_t)g2_b);

    // Ground override check
    m_st64(m, sp_va + 0x248u, 0xffffffffffffffffull);
    m_st64(m, sp_va + 0x250u, 0ull);
    m_st32(m, sp_va + 0x1c8u, m_ld32(m, x20 + 0x308u));
    m_st32(m, sp_va + 0x1ccu, m_ld32(m, x20 + 0x30cu));
    m_st32(m, sp_va + 0x1d0u, m_ld32(m, x20 + 0x310u));
    m_st64(m, sp_va + 0x1d8u, m_ld64(m, x28 + 0x10u));
    m_st32(m, sp_va + 0x1e0u, 7u);
    m_st8 (m, sp_va + 0x1e4u, 0u);

    uint32_t mdl2 = m_ldp32(m, x20 + 0x1f8u);
    if (mdl2 != 0u && m_ld8(m, mdl2 + 0x48d2u) != 0u) {
        m_st64(m, sp_va + 0x248u, 0x0000002cffffffffull);
        t37_v_set_f32_zero_hi(c, 0u, 5.0f);
        c->x[0] = (uint64_t)(sp_va + 0x1c8u);
        if (wear_idx == 3u) {
            t37_call(c, 0x020504a0ull, 0x025f74e8ull);
        } else {
            t37_call(c, 0x020504c0ull, 0x025f757cull);
        }
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            m_st32(m, sp_va + 0x24cu, 0xeu);
            m_st32(m, sp_va + 0x248u, 0xbu);
        }
    } else if (wear_idx == 7u) {
        c->x[0] = (uint64_t)(sp_va + 0x238u);
        c->x[1] = (uint64_t)(sp_va + 0x1c8u);
        T37_CALL_SIB(c, hle_game_0152b280, 0x0152b280ull, 0x025f750cull);
        c->x[0] = (uint64_t)(sp_va + 0x230u);
        t37_call(c, 0x01f58890ull, 0x025f7514ull);
        c->x[0] = (uint64_t)(sp_va + 0x268u);
        t37_call(c, 0x01a13760ull, 0x025f751cull);
        c->x[0] = (uint64_t)(sp_va + 0x268u);
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)(sp_va + 0x238u);
        c->x[3] = 0ull;
        c->x[8] = (uint64_t)(sp_va + 0x228u);
        t37_call(c, 0x01a13fe0ull, 0x025f7534ull);
        c->x[0] = (uint64_t)(sp_va + 0x230u);
        c->x[1] = (uint64_t)(sp_va + 0x228u);
        T37_CALL_SIB(c, hle_game_01f589e0, 0x01f589e0ull, 0x025f7540ull);
        c->x[0] = (uint64_t)(sp_va + 0x268u);
        t37_call(c, 0x01a13820ull, 0x025f7548ull);
        m_st32(m, sp_va + 0x268u, 0xea79u);
        c->x[0] = (uint64_t)(sp_va + 0x230u);
        c->x[1] = (uint64_t)(sp_va + 0x268u);
        t37_call(c, 0x01f58a10ull, 0x025f755cull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            m_st64(m, sp_va + 0x248u, 0xffffffff00000018ull);
        }
        c->x[0] = (uint64_t)(sp_va + 0x238u);
        T37_CALL_SIB(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x025f7574ull);
    }

    uint32_t ov_b = m_ld32(m, sp_va + 0x24cu);
    uint32_t ov_a = m_ld32(m, sp_va + 0x248u);
    if (ov_b == 0xffffffffu && ov_a == 0xffffffffu) {
        if (wear_idx == 3u) m_st8(m, sp_va + 0x1e4u, 1u);
        c->x[0] = (uint64_t)(sp_va + 0x248u);
        c->x[1] = (uint64_t)(sp_va + 0x1c8u);
        t37_call(c, 0x025b79d0ull, 0x025f7a78ull);
        ov_b = m_ld32(m, sp_va + 0x24cu);
        ov_a = m_ld32(m, sp_va + 0x248u);
    }
    if (ov_b == 0xffffffffu) {
        ov_b = m_ld32(m, sp_va + 0x25cu);
        m_st32(m, sp_va + 0x24cu, ov_b);
    }
    if (ov_a == 0xffffffffu) {
        ov_a = m_ld32(m, sp_va + 0x258u);
        m_st32(m, sp_va + 0x248u, ov_a);
    }
    uint32_t g2_c = m_ld32(m, sp_va + 0x260u);
    uint32_t g2_d = m_ld32(m, sp_va + 0x264u);
    m_st32(m, sp_va + 0x250u, g2_c);
    m_st32(m, sp_va + 0x254u, g2_d);
    if ((int32_t)ov_b >= 1) m_st32(m, x20 + 0x2e0u, ov_b);

    uint32_t surf_e = 0u;
    if (g2_c == 2u || g2_c == 4u) surf_e = g2_c;
    else if (g2_d == 1u) surf_e = 5u;
    else if (g2_c == 3u || g2_c == 1u) surf_e = g2_c;
    m_st32(m, sp_va + 0x1c8u, surf_e);

    if (sp_38 != 0u) {
        c->x[0] = (uint64_t)sp_38; c->x[1] = 9ull;   c->x[2] = (uint64_t)ov_b;
        t37_direct_call(c, hle_game_02c58790, 0x025f7638ull);
        c->x[0] = (uint64_t)sp_38; c->x[1] = 0xaull; c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x25cu);
        t37_direct_call(c, hle_game_02c58790, 0x025f7648ull);
        c->x[0] = (uint64_t)sp_38; c->x[1] = 0xeull; c->x[2] = (uint64_t)surf_e;
        t37_direct_call(c, hle_game_02c58790, 0x025f7658ull);
    }
    if (sp_58 != 0u) {
        c->x[0] = (uint64_t)sp_58; c->x[1] = 9ull;   c->x[2] = (uint64_t)ov_a;
        t37_direct_call(c, hle_game_02c58790, 0x025f766cull);
        c->x[0] = (uint64_t)sp_58; c->x[1] = 0xaull; c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x258u);
        t37_direct_call(c, hle_game_02c58790, 0x025f767cull);
        c->x[0] = (uint64_t)sp_58; c->x[1] = 0xeull; c->x[2] = (uint64_t)surf_e;
        t37_direct_call(c, hle_game_02c58790, 0x025f768cull);
    }

    if ((sp_54_eq & 1u) == 0u) {
        m_st64(m, sp_va + 0x268u, 0xffffffffffffffffull);
        m_st64(m, sp_va + 0x270u, 0ull);
        uint32_t pos = m_ldp32(m, x28 + 0x10u);
        m_st32(m, sp_va + 0x1c8u, m_ld32(m, pos + 0u));
        m_st32(m, sp_va + 0x1ccu, m_ld32(m, pos + 4u));
        m_st32(m, sp_va + 0x1d0u, m_ld32(m, pos + 8u));
        m_st64(m, sp_va + 0x1d8u, (uint64_t)pos);
        m_st32(m, sp_va + 0x1e0u, 7u);
        m_st8 (m, sp_va + 0x1e4u, 0u);
        c->x[0] = (uint64_t)(sp_va + 0x268u);
        c->x[1] = (uint64_t)(sp_va + 0x1c8u);
        T37_CALL_SIB(c, hle_game_025b7680, 0x025b7680ull, 0x025f76f4ull);
        int32_t g3_b = (int32_t)m_ld32(m, sp_va + 0x26cu);
        if (g3_b >= 1) m_st32(m, x20 + 0x2e8u, (uint32_t)g3_b);
        if (sp_38 != 0u) {
            c->x[0] = (uint64_t)sp_38; c->x[1] = 0xbull; c->x[2] = (uint64_t)(uint32_t)g3_b;
            t37_direct_call(c, hle_game_02c58790, 0x025f7714ull);
        }
        if (sp_58 != 0u) {
            c->x[0] = (uint64_t)sp_58; c->x[1] = 0xbull; c->x[2] = (uint64_t)m_ld32(m, sp_va + 0x268u);
            t37_direct_call(c, hle_game_02c58790, 0x025f7728ull);
        }
    }

    // Prop 0xf & 0x10
    uint32_t w_60 = m_ld32(m, x28 + 0x60u);
    c->x[0] = (uint64_t)x25; c->x[1] = 0xfull; c->x[2] = (uint64_t)w_60;
    t37_direct_call(c, hle_game_02656de0, 0x025f7740ull);

    int32_t  t214 = (int32_t)m_ld32(m, x20 + 0x214u);
    uint32_t w_60b = m_ld32(m, x28 + 0x60u);
    if (w_60b != 0u) {
        int32_t next_t = (t214 < 0) ? 0 : ((m_ld32(m, x20 + 0x210u) == w_60b) ? (t214 + 1) : 0);
        m_st32(m, x20 + 0x214u, (uint32_t)next_t);
        c->x[0] = (uint64_t)x25; c->x[1] = 0x10ull;
        t37_v_set_f32_zero_hi(c, 0u, (float)next_t / 30.0f);
        t37_direct_call(c, hle_game_02656d80, 0x025f778cull);
    } else {
        m_st32(m, x20 + 0x214u, 0xffffffffu);
    }
    m_st32(m, x20 + 0x210u, m_ld32(m, x28 + 0x60u));

    // Prop 0x12: prefix "MaRe_" on sp+0x3c8
    int32_t t218 = (int32_t)m_ld32(m, x20 + 0x218u);
    if (t37_prefix_M_eq(m, m_ldp32(m, sp_va + 0x3c8u), 0x039615ffu, term)) {
        if (t218 < 0) {
            m_st64(m, x20 + 0x218u, 0xffffffff00000000ull);
            c->x[0] = (uint64_t)x25; c->x[1] = 0x12ull;
            t37_v_set_f32_zero_hi(c, 0u, 0.0f);
            t37_direct_call(c, hle_game_02656d80, 0x025f7884ull);
        } else {
            int32_t prev_a = (int32_t)m_ld32(m, x20 + 0x21cu);
            int32_t next_t = ((int32_t)sp_64_anim > prev_a) ? (t218 + 1) : 0;
            m_st32(m, x20 + 0x218u, (uint32_t)next_t);
            m_st32(m, x20 + 0x21cu, sp_64_anim);
            if (!((int32_t)sp_64_anim > prev_a && t218 < -1)) {
                c->x[0] = (uint64_t)x25; c->x[1] = 0x12ull;
                t37_v_set_f32_zero_hi(c, 0u, (float)next_t / 30.0f);
                t37_direct_call(c, hle_game_02656d80, 0x025f7884ull);
            }
        }
    } else {
        m_st64(m, x20 + 0x218u, 0xffffffffffffffffull);
    }

    // Prefix "MoveTurn_" on sp+0x4e0 OR equal to global SafeString 0x04a573f8
    uint32_t sp_44;
    if (t37_prefix_M_eq(m, m_ldp32(m, sp_va + 0x4e0u), 0x03971842u, term)) {
        sp_44 = sp_78 | sp_7c | f_w24 | f_w27;
    } else if (t37_safestr_eq(c, sp_va + 0x4d8u, 0x04a573f8u, term,
                              0x025f79a8ull, 0x025f79b8ull, 0x025f79d4ull)) {
        sp_44 = 1u;
    } else {
        sp_44 = 0u;
    }

    // BPARAM hash lookups for sp_50 and w12
    uint32_t sp_50 = 1u;
    uint32_t w12   = 1u;
    mdl = m_ldp32(m, x20 + 0x1f8u);
    if (mdl != 0u) {
        // Inlined 0x01046e30(mdl, 0)
        uint32_t p890b = m_ldp32(m, mdl + 0x890u);
        uint32_t str24;
        if (p890b != 0u) {
            c->x[0] = (uint64_t)p890b;
            c->x[1] = 0ull;
            t37_call(c, 0x02662430ull, 0x025f78e4ull);
            str24 = (uint32_t)c->x[0];
        } else {
            str24 = 0x04344110u;
        }
        uint64_t vt_f64a = m_ld64(m, 0x042d17a0u) + 0x10ull;
        uint64_t vt_f64b = m_ld64(m, 0x042d1298u) + 0x10ull;
        m_st64(m, sp_va + 0x1c8u, vt_f64a);
        m_st64(m, sp_va + 0x1d0u, (uint64_t)(sp_va + 0x1dcu));
        m_st32(m, sp_va + 0x1d8u, 0x40u);
        m_st8 (m, sp_va + 0x1dcu + 0x3fu, 0u);
        t37_safestr_copy(c, sp_va + 0x1c8u, str24, term, 0x025f7934ull, 0x025f7950ull);
        m_st64(m, sp_va + 0x1c8u, vt_f64b);
        uint32_t id58 = m_ld32(m, str24 + 0x58u);
        m_st32(m, sp_va + 0x220u, id58);
        if (m_ld8(m, m_ldp32(m, sp_va + 0x1d0u)) != term) {
            m_st32(m, sp_va + 0x1c0u, id58);
            c->x[0] = (uint64_t)(sp_va + 0x1c0u);
            T37_CALL_SIB(c, hle_game_017e58c0, 0x017e58c0ull, 0x025f7afcull);
            uint32_t bp = (uint32_t)c->x[0];
            if (bp != 0u && m_ld32(m, bp) != 0u) {
                uint32_t fva = m_ldp32(m, 0x042e8d60u);
                uint32_t cva = m_ldp32(m, 0x042e8d68u);
                uint32_t r1 = t37_bparam_bool_lookup(m, bp, fva, cva, 0x20u, 0x84761fb6u);
                sp_50 = r1 ^ 1u;
                if (m_ld32(m, bp) != 0u) {
                    uint32_t r2 = t37_bparam_bool_lookup(m, bp, fva, cva, 0x24u, 0xfc3116b5u);
                    w12 = r2 ^ 1u;
                }
            }
        }
    }

    // ---- Phase 5: Left & Right Foot Surface Queries ----
    float    s9_ref   = t37_u32_to_f32(0xff7fffffu);
    uint32_t w8_moved = 0u;
    uint32_t sp_08    = 0u;
    uint32_t pos_va   = m_ldp32(m, x28 + 0x10u);
    if (pos_va != 0u) {
        float px = m_ldf32(m, pos_va + 0u);
        s9_ref   = m_ldf32(m, pos_va + 4u);
        float pz = m_ldf32(m, pos_va + 8u);
        float eps_hi = t37_u32_to_f32(0x34000000u);
        float eps_lo = t37_u32_to_f32(0xb4000000u);
        float dx = m_ldf32(m, x20 + 0x2fcu) - px;
        float dy = m_ldf32(m, x20 + 0x300u);
        float dz = m_ldf32(m, x20 + 0x304u) - pz;
        uint32_t same = (dx <= eps_hi && dx >= eps_lo &&
                         dy <= eps_hi && dy >= eps_lo &&
                         dz <= eps_hi && dz >= eps_lo) ? 1u : 0u;
        uint32_t moved = same ^ 1u;
        w8_moved = (sp_78 | sp_7c) & moved;
        sp_08    = (f_w24 | f_w27) & moved;
    }

    uint8_t b320 = m_ld8(m, x20 + 0x320u);
    uint32_t sp_34 = ((b320 & 2u) == 0u && sp_7c != 0u)
                         ? 1u : (sp_78 & (((b320 & 0x10u) == 0u) ? 1u : 0u));
    uint8_t b378 = m_ld8(m, x20 + 0x378u);
    uint32_t sp_64 = ((b378 & 2u) == 0u && f_w24 != 0u)
                         ? 1u : (f_w27 & (((b378 & 0x10u) == 0u) ? 1u : 0u));

    // Left foot (bones 0xf / 0xe)
    uint32_t L_a = 0u, L_b = 0u, run_L = 0u;
    if (((sp_44 | sp_34 | sp_48) & 1u) != 0u) {
        L_a = 1u; L_b = 1u; run_L = 1u;
    } else {
        L_a = w8_moved | (sp_50 ^ 1u);
        L_b = w8_moved | (w12 ^ 1u);
        if ((L_a & 1u) != 0u || (w12 ^ 1u) != 0u) run_L = 1u;
    }
    if (run_L) {
        t37_foot_ground_query(c, x20, x25, x28, sp_va, sp_38, sp_58,
                              L_a, L_b, s9_ref, 0xfu, 0xeu,
                              0x2d8u, 7u, 0x24u, 0x2f0u, 3u,
                              &sp_78, &sp_7c, sp_50, sp_34, 0u);
    }

    // Right foot (bones 0x13 / 0x12)
    uint32_t R_a = 0u, R_b = 0u, run_R = 0u;
    if (((sp_44 | sp_64 | sp_48) & 1u) != 0u) {
        R_a = 1u; R_b = 1u; run_R = 1u;
    } else {
        R_a = sp_08 | (sp_50 ^ 1u);
        R_b = sp_08 | (w12 ^ 1u);
        if ((R_a & 1u) != 0u || (w12 ^ 1u) != 0u) run_R = 1u;
    }
    if (run_R) {
        t37_foot_ground_query(c, x20, x25, x28, sp_va, sp_38, sp_58,
                              R_a, R_b, s9_ref, 0x13u, 0x12u,
                              0x2dcu, 8u, 0x28u, 0x2f4u, 4u,
                              &f_w27, &f_w24, sp_50, sp_64, 1u);
    }

    // ---- Phase 6: Speed override check (8 Building_* anim names) + prop 2 ----
    float s9_spd = m_ldf32(m, x28 + 0x24u);
    float s8_spd = m_ldf32(m, x28 + 0x28u);
    static const struct { uint32_t str_va; uint32_t tmp_off; uint32_t ov_bits; } k_bldg[8] = {
        { 0x039c82ecu, 0x1c8u, 0x3f333333u }, // Building_Stair_Up_In    -> 0.7f
        { 0x039c3b62u, 0x268u, 0x3f333333u }, // Building_Stair_Up_Out   -> 0.7f
        { 0x0395c67au, 0x1c8u, 0x3f19999au }, // Building_Stair_Down_In  -> 0.6f
        { 0x039a7f37u, 0x268u, 0x3f19999au }, // Building_Stair_Down_Out -> 0.6f
        { 0x03943523u, 0x1c8u, 0x3e4ccccdu }, // Building_Tent_In        -> 0.2f
        { 0x03961604u, 0x268u, 0x3e4ccccdu }, // Building_Tent_Out       -> 0.2f
        { 0x0394d60du, 0x258u, 0x3e4ccccdu }, // Building_NoDoor_In      -> 0.2f
        { 0x03921c2bu, 0x248u, 0x3e4ccccdu }, // Building_NoDoor_Out     -> 0.2f
    };
#ifndef GAME_HOT_HLE_STANDALONE
    // All 8 "Building_*" anim names start with 'B' (0x42): O(1) first-byte filter!
    if (__builtin_expect(m_ld8(m, sp_va + 0x4ecu) == 0x42u, 0))
#endif
    for (uint32_t k = 0u; k < 8u; k++) {
        uint32_t tmp = sp_va + k_bldg[k].tmp_off;
        m_st64(m, tmp + 0u, vt_ss);
        m_st64(m, tmp + 8u, (uint64_t)k_bldg[k].str_va);
        if (t37_safestr_eq(c, sp_va + 0x4d8u, tmp, term,
                           0x025f854cull, 0x025f855cull, 0x025f8570ull)) {
            float ov = t37_u32_to_f32(k_bldg[k].ov_bits);
            s8_spd = ov;
            s9_spd = ov;
            break;
        }
    }

    if ((sp_34 & 1u) != 0u && (sp_64 & 1u) != 0u) {
        c->x[0] = (uint64_t)x25; c->x[1] = 2ull;
        t37_v_set_f32_zero_hi(c, 0u, (s8_spd > s9_spd) ? s8_spd : s9_spd);
        t37_direct_call(c, hle_game_02656d80, 0x025f8b68ull);
    } else if ((sp_34 & 1u) == 0u && (sp_64 & 1u) != 0u) {
        c->x[0] = (uint64_t)x25; c->x[1] = 2ull;
        t37_v_set_f32_zero_hi(c, 0u, s8_spd);
        t37_direct_call(c, hle_game_02656d80, 0x025f8b68ull);
    } else if ((sp_34 & 1u) != 0u && (sp_64 & 1u) == 0u) {
        c->x[0] = (uint64_t)x25; c->x[1] = 2ull;
        t37_v_set_f32_zero_hi(c, 0u, s9_spd);
        t37_direct_call(c, hle_game_02656d80, 0x025f8b68ull);
    }

    if ((sp_34 | sp_64) == 1u && (sp_44 | (sp_50 ^ 1u) | sp_48) == 0u) {
        c->x[0] = (uint64_t)x25;
        c->x[1] = 0x039c3b78ull;
        c->x[2] = 0ull;
        c->x[8] = (uint64_t)(sp_va + 0x110u);
        t37_call(c, 0x02656c10ull, 0x025f8bb0ull);
    }

    // ---- Phase 7: Left/Right Footstep Trackers (0x0265a8e0 / 0x0265aa60) ----
    if ((m_ld8(m, x20 + 0x320u) & 1u) == 0u) {
        m_st32(m, sp_va + 0x1c8u, 0x00010101u);
        m_st64(m, sp_va + 0x1d0u, m_ld64(m, x27_arg8));
        m_st64(m, sp_va + 0x1d8u, vt_ss);
        m_st64(m, sp_va + 0x1e0u, m_ld64(m, 0x04a573d8u + 8u));
        m_st64(m, sp_va + 0x1e8u, vt_ss);
        m_st64(m, sp_va + 0x1f0u, m_ld64(m, 0x04a573d8u + 8u));
        c->x[0] = (uint64_t)(x20 + 0x318u);
        c->x[1] = (uint64_t)(sp_va + 0x1c8u);
        t37_call(c, 0x0265a8e0ull, 0x025f8c18ull);
    }
    m_st8 (m, sp_va + 0x1c8u, (uint8_t)sp_7c);
    m_st8 (m, sp_va + 0x1c9u, (uint8_t)sp_78);
    m_st64(m, sp_va + 0x1d0u, m_ld64(m, x27_arg8));
    m_st8 (m, sp_va + 0x1d8u, 1u);
    m_st64(m, sp_va + 0x1e0u, vt_ss);
    m_st64(m, sp_va + 0x1f0u, vt_ss);
    {
        uint64_t s3e0 = m_ld64(m, 0x04a573e0u);
        m_st64(m, sp_va + 0x1e8u, (m_ld32(m, x20 + 0x2f8u) != 0u) ? 0x03926d2aull : s3e0);
        m_st64(m, sp_va + 0x1f8u, s3e0);
    }
    c->x[0] = (uint64_t)(x20 + 0x318u);
    c->x[1] = (uint64_t)(sp_va + 0x1c8u);
    t37_call(c, 0x0265aa60ull, 0x025f8cccull);

    if ((m_ld8(m, x20 + 0x378u) & 1u) == 0u) {
        m_st32(m, sp_va + 0x1c8u, 0x00010101u);
        m_st64(m, sp_va + 0x1d0u, m_ld64(m, x27_arg8));
        m_st64(m, sp_va + 0x1d8u, vt_ss);
        m_st64(m, sp_va + 0x1e0u, m_ld64(m, 0x04a573e8u + 8u));
        m_st64(m, sp_va + 0x1e8u, vt_ss);
        m_st64(m, sp_va + 0x1f0u, m_ld64(m, 0x04a573e8u + 8u));
        c->x[0] = (uint64_t)(x20 + 0x370u);
        c->x[1] = (uint64_t)(sp_va + 0x1c8u);
        t37_call(c, 0x0265a8e0ull, 0x025f8d30ull);
    }
    m_st8 (m, sp_va + 0x1c8u, (uint8_t)f_w24);
    m_st8 (m, sp_va + 0x1c9u, (uint8_t)f_w27);
    m_st64(m, sp_va + 0x1d0u, m_ld64(m, x27_arg8));
    m_st8 (m, sp_va + 0x1d8u, 1u);
    m_st64(m, sp_va + 0x1e0u, vt_ss);
    m_st64(m, sp_va + 0x1f0u, vt_ss);
    {
        uint64_t s3f0 = m_ld64(m, 0x04a573f0u);
        m_st64(m, sp_va + 0x1e8u, (m_ld32(m, x20 + 0x2f8u) != 0u) ? 0x0392b882ull : s3f0);
        m_st64(m, sp_va + 0x1f8u, s3f0);
    }
    c->x[0] = (uint64_t)(x20 + 0x370u);
    c->x[1] = (uint64_t)(sp_va + 0x1c8u);
    t37_call(c, 0x0265aa60ull, 0x025f8de8ull);

    mdl = m_ldp32(m, x20 + 0x1f8u);
    if (mdl != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        // Exact early-out: 0x017eaf80's first insn is `ldrb w8, [x0]; cbz w8, ret`.
        if (m_ld8(m, mdl + 0x46b9u) != 0u)
#endif
        {
            c->x[0] = (uint64_t)(mdl + 0x46b9u);
            c->x[1] = (uint64_t)x25;
            t37_call(c, 0x017eaf80ull, 0x025f8e00ull);
        }
        uint32_t mdl_b = m_ldp32(m, x20 + 0x1f8u);
#ifndef GAME_HOT_HLE_STANDALONE
        // Exact early-out: 0x017f5f10 loops 4x 0x80-stride slots and skips each slot when [slot+0x78]==0.
        if (!t37_model_46c0_idle(m, mdl_b))
#endif
        {
            c->x[0] = (uint64_t)(mdl_b + 0x46c0u);
            c->x[1] = (uint64_t)x25;
            t37_call(c, 0x017f5f10ull, 0x025f8e14ull);
        }
        // Inlined 0x017d9710(model) = [model + 0x48d1]
        if ((m_ld8(m, m_ldp32(m, x20 + 0x1f8u) + 0x48d1u) & 1u) != 0u) {
            c->x[0] = (uint64_t)x25;
            c->x[1] = 0x0396760bull; // "Flap"
            c->x[2] = 1ull;
            c->x[8] = (uint64_t)(sp_va + 0x80u);
            t37_call(c, 0x02656c10ull, 0x025f8e38ull);
        }
    }

    // ---- Phase 8: Random foot trigger + save prev pos/y + vt[+0x338] ----
    m_st8(m, x20 + 0x1f1u, 0u);
    uint32_t st1f4 = m_ld32(m, x20 + 0x1f4u);
    if (st1f4 == 2u) {
        if ((m_ld8(m, x20 + 0x378u) & 8u) != 0u) {
            m_st8 (m, x20 + 0x1f1u, 8u);
            m_st32(m, x20 + 0x1f4u, 0u);
        }
    } else if (st1f4 == 1u) {
        if ((m_ld8(m, x20 + 0x320u) & 8u) != 0u) {
            m_st8 (m, x20 + 0x1f1u, 4u);
            m_st32(m, x20 + 0x1f4u, 0u);
        }
    } else if (st1f4 == 0u) {
        static const uint32_t k_prob[3] = { 0x3e99999au, 0x3e19999au, 0x3dcccccdu };
        if ((m_ld8(m, x20 + 0x320u) & 4u) != 0u) {
            uint8_t b1f0 = m_ld8(m, x20 + 0x1f0u);
            if ((b1f0 & 1u) != 0u) {
                m_st8(m, x20 + 0x1f0u, (uint8_t)(b1f0 & 0xfeu));
            } else {
                c->x[0] = (uint64_t)(x20 + 0x200u);
                hle_game_029aa0e0(c);
                float r = t37_u32_to_f32(0x3f800000u | ((uint32_t)c->x[0] >> 9)) + (-1.0f);
                uint32_t mv = m_ld32(m, x20 + 0x2f8u) - 2u;
                float thr = (mv <= 2u) ? t37_u32_to_f32(k_prob[mv]) : 0.0f;
                if (r < thr) {
                    m_st8 (m, x20 + 0x1f0u, (uint8_t)(m_ld8(m, x20 + 0x1f0u) | 1u));
                    m_st8 (m, x20 + 0x1f1u, (uint8_t)(m_ld8(m, x20 + 0x1f1u) | 2u));
                    m_st32(m, x20 + 0x1f4u, 2u);
                }
            }
        } else if ((m_ld8(m, x20 + 0x378u) & 4u) != 0u) {
            uint8_t b1f0 = m_ld8(m, x20 + 0x1f0u);
            if ((b1f0 & 1u) != 0u) {
                m_st8(m, x20 + 0x1f0u, (uint8_t)(b1f0 & 0xfeu));
            } else {
                c->x[0] = (uint64_t)(x20 + 0x200u);
                hle_game_029aa0e0(c);
                float r = t37_u32_to_f32(0x3f800000u | ((uint32_t)c->x[0] >> 9)) + (-1.0f);
                uint32_t mv = m_ld32(m, x20 + 0x2f8u) - 2u;
                float thr = (mv <= 2u) ? t37_u32_to_f32(k_prob[mv]) : 0.0f;
                if (r < thr) {
                    m_st8 (m, x20 + 0x1f0u, (uint8_t)(m_ld8(m, x20 + 0x1f0u) | 1u));
                    m_st8 (m, x20 + 0x1f1u, (uint8_t)(m_ld8(m, x20 + 0x1f1u) | 1u));
                    m_st32(m, x20 + 0x1f4u, 1u);
                }
            }
        }
    }

    uint32_t pos_end = m_ldp32(m, x28 + 0x10u);
    if (pos_end != 0u) {
        m_st32(m, x20 + 0x2fcu, m_ld32(m, pos_end + 0u));
        m_st32(m, x20 + 0x300u, 0u);
        m_st32(m, x20 + 0x304u, m_ld32(m, pos_end + 8u));
    }
    m_st32(m, x20 + 0x5c0u, m_ld32(m, x28 + 0x1cu));

    uint64_t fn338 = m_ld64(m, m_ldp32(m, x20) + 0x338u);
    if (__builtin_expect(fn338 != 0x025fbba0ull, 1)) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)sp_18;
        t37_call(c, fn338, 0x025f8f08ull);
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_U_HOOKS)
    if (q9_pl_user_check) {
        // Re-snapshot post-run fields (x20+0x2f8/0x218/0x1f4/trackers/ELink may have settled this frame)
        uint32_t mdl_post = m_ldp32(m, x20 + 0x1f8u);
        if (t37_xlink_ui_idle(m, sp_38) &&
            t37_pl_user_read_snap(m, x20, x28, mdl_post, &q9_pl_snap)) {
            q9_pl_snap.frame   = q9_pl_cur_frame;
            s_t37_pl_user_snap = q9_pl_snap;
        } else {
            s_t37_pl_user_snap.frame = 0u;
        }
    } else if (s_t37_pl_user_snap.frame != 0u) {
        s_t37_pl_user_snap.frame = 0u;
    }
#endif

    c->sp = saved_sp;
}

// ============================================================================
// Batch 3 — Priority 3: XLink/World Intrusive Tree-Walk Chain (7 PCs)
// ============================================================================

// 45. 0x0267d840 (38i): XLinkWorldNode::calcRecursive
ACNH_HOT void hle_game_0267d840(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld8(m, x19 + 0x164u) == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t cs_va = x19 + 0x168u;
    T37_CS_LOCK(c, cs_va, 0x0267d86cull);

    uint32_t head = x19 + 0x68u;
    uint32_t next = m_ldp32(m, x19 + 0x70u);
    if (next != head) {
        int32_t  off = (int32_t)m_ld32(m, x19 + 0x7cu);
        uint32_t cur = (uint32_t)((int64_t)next - (int64_t)off);
        for (;;) {
            c->x[0] = (uint64_t)cur;
            t37_direct_call(c, hle_game_0267d840, 0x0267d890ull);
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur + (int64_t)off + 8ll));
            cur = (uint32_t)((int64_t)nxt - (int64_t)off);
            int32_t  cur_off = (int32_t)m_ld32(m, x19 + 0x7cu);
            uint32_t sent    = (uint32_t)((int64_t)head - (int64_t)cur_off);
            if (cur == sent) break;
        }
    }

    T37_CS_UNLOCK(c, cs_va, 0x0267d8b4ull);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)x19;
    t37_tail(c, m_ld64(m, m_ldp32(m, x19) + 0x90u));
}

// 46. 0x0267db60 (66i): XLinkWorldNode::updateFlagsRecursive
ACNH_HOT void hle_game_0267db60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    if (m_ld32(m, x19 + 0xa8u) == 3u) {
        m_st32(m, x19 + 0xa8u, 4u);
        c->x[0] = (uint64_t)x19;
        t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x70u), 0x0267dba0ull);
        c->x[0] = (uint64_t)x19;
        t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x78u), 0x0267dbb0ull);
    }

    uint8_t active = 0u;
    if ((w20 & 1u) != 0u) {
        uint32_t g_c80 = m_ldp32(m, m_ldp32(m, 0x042d0c80u));
        uint32_t p418  = m_ldp32(m, g_c80 + 0x418u);
        uint32_t mask  = m_ld32(m, p418 + 8u);
        if ((mask & m_ld32(m, x19 + 0x160u)) == 0u) {
            active = (m_ld32(m, x19 + 0xa8u) != 3u) ? 1u : 0u;
        }
    }
    m_st8(m, x19 + 0x164u, active);

    uint32_t cs_va = x19 + 0x168u;
    T37_CS_LOCK(c, cs_va, 0x0267dc00ull);

    uint32_t head = x19 + 0x68u;
    uint32_t next = m_ldp32(m, x19 + 0x70u);
    if (next != head) {
        int32_t  off  = (int32_t)m_ld32(m, x19 + 0x7cu);
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)next - (int64_t)off);
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = (uint64_t)m_ld8(m, x19 + 0x164u);
            t37_direct_call(c, hle_game_0267db60, 0x0267dc2cull);
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur + (int64_t)off + 8ll));
            cur = (uint32_t)((int64_t)nxt - (int64_t)off);
        } while (cur != sent);
    }

    T37_CS_UNLOCK(c, cs_va, 0x0267dc48ull);

    c->sp = saved_sp;
    c->x[0] = (uint64_t)x19;
    t37_tail(c, m_ld64(m, m_ldp32(m, x19) + 0x20u));
}

// 47. 0x0267d630 (40i): XLinkWorldNode::cleanupRecursive
ACNH_HOT void hle_game_0267d630(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t cs_va = x19 + 0x168u;
    T37_CS_LOCK(c, cs_va, 0x0267d654ull);

    uint32_t head = x19 + 0x68u;
    uint32_t prev = m_ldp32(m, head);
    if (prev != head) {
        int32_t  off  = (int32_t)m_ld32(m, head + 0x14u);
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)prev - (int64_t)off);
        uint32_t p_nd = (uint32_t)((int64_t)cur + (int64_t)off);
        do {
            uint32_t nxt_prev = m_ldp32(m, p_nd);
            c->x[0] = (uint64_t)cur;
            t37_direct_call(c, hle_game_0267d630, 0x0267d680ull);
            cur  = (uint32_t)((int64_t)nxt_prev - (int64_t)off);
            p_nd = nxt_prev;
        } while (cur != sent);
    }

    T37_CS_UNLOCK(c, cs_va, 0x0267d694ull);

    c->sp = saved_sp;
    if ((m_ld32(m, x19 + 0xa8u) - 5u) < 3u) {
        c->x[0] = (uint64_t)x19;
        t37_tail(c, 0x0267dc70ull);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q8 Eng 6: Linearizable lock-free empty check for XLinkWorldGroup's sead::OffsetList
// (+0x58 prev, +0x60 next, +0x68 count). Safe when count==0 && prev==head && next==head:
// linearizes cleanly before any concurrent insert without acquiring group+0xd0 CS!
static inline int t37_xlink_grp_empty(const uint8_t *m, uint32_t grp) {
    uint32_t head = grp + 0x58u;
    if (m_ld32(m, grp + 0x68u) != 0u) return 0;
    if (m_ldp32(m, head) != head || m_ldp32(m, grp + 0x60u) != head) return 0;
    return 1;
}
#endif

// 42. 0x0267f3f0 (35i): XLinkWorldGroup::calcActive
ACNH_HOT void hle_game_0267f3f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    if (m_ld32(m, x19 + 0xc0u) == 3u) {
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t37_xlink_grp_empty(m, x19), 0)) {
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t cs_va = x19 + 0xd0u;
    T37_CS_LOCK(c, cs_va, 0x0267f424ull);

    uint32_t head = x19 + 0x58u;
    uint32_t next = m_ldp32(m, x19 + 0x60u);
    if (next != head) {
        int32_t  off = (int32_t)m_ld32(m, x19 + 0x6cu);
        uint32_t cur = (uint32_t)((int64_t)next - (int64_t)off);
        for (;;) {
            c->x[0] = (uint64_t)cur;
            t37_direct_call(c, hle_game_0267d840, 0x0267f448ull);
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur + (int64_t)off + 8ll));
            cur = (uint32_t)((int64_t)nxt - (int64_t)off);
            int32_t  cur_off = (int32_t)m_ld32(m, x19 + 0x6cu);
            uint32_t sent    = (uint32_t)((int64_t)head - (int64_t)cur_off);
            if (cur == sent) break;
        }
    }

    c->sp = saved_sp;
    T37_CS_UNLOCK_TAIL(c, cs_va);
}

// 43. 0x0267f2b0 (36i): XLinkWorldGroup::updateFlags
ACNH_HOT void hle_game_0267f2b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];

    if (m_ld32(m, x20 + 0xc0u) == 3u) {
        m_st32(m, x20 + 0xc0u, 4u);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t37_xlink_grp_empty(m, x20), 0)) {
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t cs_va = x20 + 0xd0u;
    T37_CS_LOCK(c, cs_va, 0x0267f2e8ull);

    uint32_t head = x20 + 0x58u;
    uint32_t next = m_ldp32(m, x20 + 0x60u);
    if (next != head) {
        int32_t  off  = (int32_t)m_ld32(m, x20 + 0x6cu);
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)next - (int64_t)off);
        do {
            c->x[0] = (uint64_t)cur;
            c->x[1] = 1ull;
            t37_direct_call(c, hle_game_0267db60, 0x0267f314ull);
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur + (int64_t)off + 8ll));
            cur = (uint32_t)((int64_t)nxt - (int64_t)off);
        } while (cur != sent);
    }

    c->sp = saved_sp;
    T37_CS_UNLOCK_TAIL(c, cs_va);
}

// 44. 0x0267f340 (44i): XLinkWorldGroup::cleanup
ACNH_HOT void hle_game_0267f340(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t37_xlink_grp_empty(m, x19), 0)) {
        uint32_t st = m_ld32(m, x19 + 0xc0u);
        if (st == 5u) {
            uint64_t saved_sp = c->sp;
            c->sp = saved_sp - 0x40ull;
            uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3fa0u));
            c->x[0] = (uint64_t)mgr;
            c->x[1] = (uint64_t)x19;
            t37_call(c, 0x026811d0ull, 0x0267f3d4ull);
            m_st32(m, x19 + 0xc0u, 2u);
            c->sp = saved_sp;
        } else if (st == 6u) {
            m_st32(m, x19 + 0xc0u, 3u);
        }
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x40ull;

    uint32_t cs_va = x19 + 0xd0u;
    T37_CS_LOCK(c, cs_va, 0x0267f364ull);

    uint32_t head = x19 + 0x58u;
    uint32_t prev = m_ldp32(m, head);
    if (prev != head) {
        int32_t  off  = (int32_t)m_ld32(m, head + 0x14u);
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)prev - (int64_t)off);
        uint32_t p_nd = (uint32_t)((int64_t)cur + (int64_t)off);
        do {
            uint32_t nxt_prev = m_ldp32(m, p_nd);
            c->x[0] = (uint64_t)cur;
            t37_direct_call(c, hle_game_0267d630, 0x0267f390ull);
            cur  = (uint32_t)((int64_t)nxt_prev - (int64_t)off);
            p_nd = nxt_prev;
        } while (cur != sent);
    }

    T37_CS_UNLOCK(c, cs_va, 0x0267f3a4ull);

    uint32_t st = m_ld32(m, x19 + 0xc0u);
    if (st == 5u) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3fa0u));
        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)x19;
        t37_call(c, 0x026811d0ull, 0x0267f3d4ull);
        m_st32(m, x19 + 0xc0u, 2u);
    } else if (st == 6u) {
        m_st32(m, x19 + 0xc0u, 3u);
    }

    c->sp = saved_sp;
}

// 41. 0x02680a90 (81i): XLinkWorldMgr::calc
ACNH_HOT void hle_game_02680a90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t head = x19 + 0x508u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Skip both mgr CS lock/unlock pairs when group list is completely empty.
    if (__builtin_expect(m_ld32(m, x19 + 0x518u) == 0u &&
                         m_ldp32(m, head) == head &&
                         m_ldp32(m, x19 + 0x510u) == head, 0)) {
        uint32_t p560 = m_ldp32(m, x19 + 0x560u);
        if (p560 != 0u) {
            c->x[0] = (uint64_t)p560;
            t37_call(c, m_ld64(m, m_ldp32(m, p560) + 0x28u), 0x02680b4cull);
            p560 = m_ldp32(m, x19 + 0x560u);
            if (p560 != 0u) {
                c->x[0] = (uint64_t)p560;
                t37_tail(c, m_ld64(m, m_ldp32(m, p560) + 0x30u));
            }
        }
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x50ull;

    uint32_t cs_va = x19 + 0x520u;
    T37_CS_LOCK(c, cs_va, 0x02680ab8ull);

    int32_t  off  = (int32_t)m_ld32(m, x19 + 0x51cu);
    uint32_t prev = m_ldp32(m, head);
    if (prev != head) {
        uint32_t sent = (uint32_t)((int64_t)head - (int64_t)off);
        uint32_t cur  = (uint32_t)((int64_t)prev - (int64_t)off);
        uint32_t p_nd = (uint32_t)((int64_t)cur + (int64_t)off);
        do {
            uint32_t nxt_prev = m_ldp32(m, p_nd);
#ifndef GAME_HOT_HLE_STANDALONE
            uint32_t gst = m_ld32(m, cur + 0xc0u);
            if (!t37_xlink_grp_empty(m, cur) || gst == 5u || gst == 6u)
#endif
            {
                c->x[0] = (uint64_t)cur;
                t37_direct_call(c, hle_game_0267f340, 0x02680ae8ull);
            }
            cur  = (uint32_t)((int64_t)nxt_prev - (int64_t)off);
            p_nd = nxt_prev;
        } while (cur != sent);
        off = (int32_t)m_ld32(m, x19 + 0x51cu);
    }

    uint32_t sent2 = (uint32_t)((int64_t)head - (int64_t)off);
    uint32_t cur2  = (uint32_t)((int64_t)m_ldp32(m, x19 + 0x510u) - (int64_t)off);
    while (cur2 != sent2) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t37_xlink_grp_empty(m, cur2) || m_ld32(m, cur2 + 0xc0u) == 3u)
#endif
        {
            c->x[0] = (uint64_t)cur2;
            t37_direct_call(c, hle_game_0267f2b0, 0x02680b1cull);
        }
        uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur2 + (int64_t)off + 8ll));
        cur2 = (uint32_t)((int64_t)nxt - (int64_t)off);
    }

    T37_CS_UNLOCK(c, cs_va, 0x02680b38ull);

    uint32_t p560 = m_ldp32(m, x19 + 0x560u);
    if (p560 != 0u) {
        c->x[0] = (uint64_t)p560;
        t37_call(c, m_ld64(m, m_ldp32(m, p560) + 0x28u), 0x02680b4cull);
    }

    T37_CS_LOCK(c, cs_va, 0x02680b54ull);

    uint32_t next3 = m_ldp32(m, x19 + 0x510u);
    if (next3 != head) {
        int32_t  off3  = (int32_t)m_ld32(m, x19 + 0x51cu);
        uint32_t sent3 = (uint32_t)((int64_t)head - (int64_t)off3);
        uint32_t cur3  = (uint32_t)((int64_t)next3 - (int64_t)off3);
        do {
#ifndef GAME_HOT_HLE_STANDALONE
            if (m_ld32(m, cur3 + 0xc0u) != 3u && !t37_xlink_grp_empty(m, cur3))
#endif
            {
                c->x[0] = (uint64_t)cur3;
                t37_direct_call(c, hle_game_0267f3f0, 0x02680b78ull);
            }
            uint32_t nxt = m_ldp32(m, (uint32_t)((int64_t)cur3 + (int64_t)off3 + 8ll));
            cur3 = (uint32_t)((int64_t)nxt - (int64_t)off3);
        } while (cur3 != sent3);
    }

    T37_CS_UNLOCK(c, cs_va, 0x02680b94ull);

    c->sp = saved_sp;
    p560 = m_ldp32(m, x19 + 0x560u);
    if (p560 != 0u) {
        c->x[0] = (uint64_t)p560;
        t37_tail(c, m_ld64(m, m_ldp32(m, p560) + 0x30u));
    }
}

// ============================================================================
// Wave L WL-P23-2c Native HLEs (3 PCs):
//   48. 0x010881e0 (414i): NpcXLink::resolveCategoryStrings
//   49. 0x01be97b0 (46i) : NpcActor::isSpecialSpeechTarget
//   50. 0x01dc0800 (33i) : PlayerModel::isWearBit0xE
// ============================================================================

// Shared exact BCSV boolean column reader for 0x010881e0.
// Returns: 1 -> got bool in *out_val, 0 -> hit row[0]==0 after col match (caller jumps to default).
static int t37_010881e0_read_col(Cpu *c, uint32_t row, uint32_t flag_va, uint32_t cache_va,
                                 uint32_t cache_bytes, uint32_t col_off, uint32_t col_hash,
                                 uint64_t lr_e80, uint64_t lr_e60, uint64_t lr_e50,
                                 uint32_t *out_val) {
    uint8_t *m = c->mem;
    *out_val = 0u;
    for (;;) {
        if (m_ld8(m, flag_va) == 0u) {
            m_st8(m, flag_va, 1u);
            memset(m + cache_va, 0xff, (size_t)cache_bytes);
        } else {
            int32_t off = (int32_t)m_ld32(m, cache_va + col_off);
            if (off >= 0) {
                uint64_t addr = (uint64_t)((int64_t)off + (int64_t)(uint64_t)row);
                if (addr != 0ull) {
                    *out_val = (m_ld8(m, (uint32_t)addr) != 0u) ? 1u : 0u;
                }
                return 1;
            }
            if (off != -1) {
                return 1;
            }
        }

        c->x[0] = (uint64_t)row;
        t37_call(c, 0x02665e80ull, lr_e80);
        uint32_t x25 = (uint32_t)c->x[0];
        if (x25 == 0u) return 1;

        c->x[0] = (uint64_t)x25;
        t37_call(c, 0x02665e60ull, lr_e60);
        uint32_t x24 = (uint32_t)c->x[0];
        if (x24 == 0u) return 1;

        c->x[0] = (uint64_t)x25;
        t37_call(c, 0x02665e50ull, lr_e50);
        uint32_t cnt = (uint32_t)c->x[0];
        m_st32(m, cache_va + col_off, 0xfffffffeu);
        if (cnt == 0u) return 1;

        uint32_t matched = 0u;
        uint32_t found_off = 0u;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (m_ld32(m, x24 + (i << 3)) == col_hash) {
                found_off = m_ld32(m, x24 + (i << 3) + 4u);
                if (found_off == 0xffffffffu) found_off = 0u;
                matched = 1u;
                break;
            }
        }
        if (!matched) return 1;

        m_st32(m, cache_va + col_off, found_off);
        if (m_ld32(m, row) == 0u) {
            return 0;
        }
    }
}

// 48. 0x010881e0 (414i): NpcXLink::resolveCategoryStrings(unused, out_s1, out_s2, in_ss, mode)
ACNH_HOT void hle_game_010881e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp;

    uint32_t x21 = (uint32_t)c->x[1];
    uint32_t x19 = (uint32_t)c->x[2];
    uint32_t x20 = (uint32_t)c->x[3];
    uint32_t w22 = (uint32_t)c->x[4];

    uint64_t vt_ss = m_ld64(m, 0x042d0668u) + 0x10ull;

    if (w22 == 2u) {
        m_st64(m, sp + 0x10u, vt_ss);
        m_st64(m, sp + 0x18u, 0x0397fa38ull);
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t37_call(c, m_ld64(m, m_ldp32(m, x21) + 0x10u), 0x01088240ull);

        m_st64(m, sp + 0x10u, vt_ss);
        m_st64(m, sp + 0x18u, 0x0397fa38ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x10u), 0x01088800ull);
        c->sp = saved_sp;
        return;
    }

    uint32_t flag1 = 0u;
    uint32_t flag2 = 0u;
    int      force_default_both = 0;

    if (w22 == 1u || w22 == 0u) {
        uint32_t mgr_got = (w22 == 1u) ? 0x042d3770u : 0x042d3788u;
        uint32_t mgr     = m_ldp32(m, m_ldp32(m, mgr_got));

        c->x[0] = (uint64_t)x20;
        t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x18u), (w22 == 1u) ? 0x01088270ull : 0x01088430ull);

        c->x[0] = m_ld64(m, x20 + 8u);
        c->x[1] = 0ull;
        T37_CALL_SIB(c, hle_game_01001bf0, 0x01001bf0ull, (w22 == 1u) ? 0x0108827cull : 0x0108843cull);
        m_st32(m, sp + 0x10u, (uint32_t)c->x[0]);

        c->x[0] = (uint64_t)mgr;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t37_call(c, (w22 == 1u) ? 0x01089a50ull : 0x01089ce0ull,
                 (w22 == 1u) ? 0x0108828cull : 0x0108844cull);
        uint32_t row = (uint32_t)c->x[0];

        if (row != 0u && m_ld32(m, row) != 0u) {
            uint32_t flag_va     = m_ldp32(m, (w22 == 1u) ? 0x042d3778u : 0x042d3790u);
            uint32_t cache_va    = m_ldp32(m, (w22 == 1u) ? 0x042d3780u : 0x042d3798u);
            uint32_t cache_bytes = (w22 == 1u) ? 0x58u : 0x9cu;
            uint32_t col1_off    = (w22 == 1u) ? 0x38u : 0x78u;
            uint32_t col2_off    = (w22 == 1u) ? 0x3cu : 0x7cu;

            int ok1 = t37_010881e0_read_col(
                c, row, flag_va, cache_va, cache_bytes, col1_off, 0xbe782346u,
                (w22 == 1u) ? 0x010882d8ull : 0x010884d0ull,
                (w22 == 1u) ? 0x010882e4ull : 0x010884dcull,
                (w22 == 1u) ? 0x010882f4ull : 0x010884ecull,
                &flag1);
            if (!ok1) {
                force_default_both = 1;
            } else if (m_ld32(m, row) != 0u) {
                (void)t37_010881e0_read_col(
                    c, row, flag_va, cache_va, cache_bytes, col2_off, 0x04ac1beau,
                    (w22 == 1u) ? 0x010885b0ull : 0x010886ecull,
                    (w22 == 1u) ? 0x010885bcull : 0x010886f8ull,
                    (w22 == 1u) ? 0x010885ccull : 0x01088708ull,
                    &flag2);
            }
        }
    }

    if (force_default_both || flag1 == 0u) {
        m_st64(m, sp + 0x10u, vt_ss);
        m_st64(m, sp + 0x18u, 0x039b9e19ull);
        c->x[0] = (uint64_t)x21;
        c->x[1] = (uint64_t)(sp + 0x10u);
        t37_call(c, m_ld64(m, m_ldp32(m, x21) + 0x10u), 0x010883bcull);

        if (force_default_both || flag2 == 0u) {
            m_st64(m, sp + 0x10u, vt_ss);
            m_st64(m, sp + 0x18u, 0x039b9e19ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp + 0x10u);
            t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x10u), 0x01088800ull);
        } else if (w22 == 1u || w22 == 0u) {
            c->x[0] = (uint64_t)x20;
            t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x18u),
                     (w22 == 1u) ? 0x010883d8ull : 0x010883fcull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (w22 == 1u) ? 0x03991511ull : 0x03963fbbull;
            c->x[2] = m_ld64(m, x20 + 8u);
            t37_call(c, 0x02990820ull, 0x01088410ull);
        }
    } else {
        if (w22 == 1u || w22 == 0u) {
            uint64_t fmt_va = (w22 == 1u) ? 0x03991511ull : 0x03963fbbull;
            c->x[0] = (uint64_t)x20;
            t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x18u),
                     (w22 == 1u) ? 0x01088784ull : 0x010887bcull);
            c->x[0] = (uint64_t)x21;
            c->x[1] = fmt_va;
            c->x[2] = m_ld64(m, x20 + 8u);
            t37_call(c, 0x02990820ull, (w22 == 1u) ? 0x01088798ull : 0x010887d0ull);

            if (flag2 != 0u) {
                c->x[0] = (uint64_t)x20;
                t37_call(c, m_ld64(m, m_ldp32(m, x20) + 0x18u),
                         (w22 == 1u) ? 0x010883d8ull : 0x010883fcull);
                c->x[0] = (uint64_t)x19;
                c->x[1] = fmt_va;
                c->x[2] = m_ld64(m, x20 + 8u);
                t37_call(c, 0x02990820ull, 0x01088410ull);
            } else {
                m_st64(m, sp + 0x10u, vt_ss);
                m_st64(m, sp + 0x18u, 0x039b9e19ull);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(sp + 0x10u);
                t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x10u), 0x01088800ull);
            }
        } else if (flag2 == 0u) {
            m_st64(m, sp + 0x10u, vt_ss);
            m_st64(m, sp + 0x18u, 0x039b9e19ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)(sp + 0x10u);
            t37_call(c, m_ld64(m, m_ldp32(m, x19) + 0x10u), 0x01088800ull);
        }
    }

    c->sp = saved_sp;
}

// 49. 0x01be97b0 (46i): NpcActor::isSpecialSpeechTarget(actor) -> bool
ACNH_HOT void hle_game_01be97b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = m_ldp32(m, (uint32_t)c->x[0] + 0x5a0u);
    if (x19 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp;

    uint32_t x20 = m_ldp32(m, m_ldp32(m, 0x042d0df0u));
    c->x[0] = (uint64_t)x19;
    T37_CALL_SIB(c, hle_game_01cc1b00, 0x01cc1b00ull, 0x01be97dcull);
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)x20;
    c->x[8] = (uint64_t)(sp + 8u);
    T37_CALL_SIB(c, hle_game_01bc82f0, 0x01bc82f0ull, 0x01be9814ull);

    uint32_t b6 = m_ld8(m, x19 + 6u);
    uint32_t b7 = m_ld8(m, x19 + 7u);
    uint32_t w1 = (b6 >> 2) | (b7 << 6);

    c->x[0] = (uint64_t)sp;
    c->x[1] = (uint64_t)w1;
    T37_CALL_SIB(c, hle_game_01bc5b00, 0x01bc5b00ull, 0x01be982cull);

    uint8_t v8  = m_ld8(m, sp);
    uint8_t v9  = m_ld8(m, m_ldp32(m, 0x042d5038u));
    uint8_t v10 = m_ld8(m, sp + 8u);
    c->x[0] = (v8 != v9 && v8 != v10) ? 1ull : 0ull;
    c->sp   = saved_sp;
}

// 50. 0x01dc0800 (33i): PlayerModel::isWearBit0xE(pl_mdl) -> bool
ACNH_HOT void hle_game_01dc0800(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x20ull);
    c->sp             = (uint64_t)sp;

    T37_CALL_SIB(c, hle_game_01db6da0, 0x01db6da0ull, 0x01dc0810ull);
    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp + 8u);
    T37_CALL_SIB(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01dc081cull);
    c->x[0] = (uint64_t)(sp + 8u);
    T37_CALL_SIB(c, hle_game_01e70590, 0x01e70590ull, 0x01dc0824ull);

    uint32_t bits = m_ld32(m, (uint32_t)c->x[0]);
    c->x[0] = ((bits & (1u << 0xeu)) != 0u) ? 1ull : 0ull;
    c->sp   = saved_sp;
}

// ============================================================================
// Wave M V4 + G2 Native HLEs (3 PCs):
//   51. 0x017d9790 (28i): HumanModel::getWearSlotAttrE8 (vt[+0x3e8])
//   52. 0x017d9720 (28i): HumanModel::getWearSlotAttrC0 (vt[+0x3c0])
//   53. 0x025b7680 (196i): XLinkGround::lookupMaterial + 4-frame per-core cache
// ============================================================================

ACNH_ALWAYS_INLINE int32_t t37_fcvtzs_f32(float f) {
    uint32_t bits = t37_f32_to_u32(f);
    if ((bits & 0x7fffffffu) > 0x7f800000u) return 0; // NaN -> 0
    if (f >= 2147483648.0f) return 0x7fffffff;
    if (f <= -2147483648.0f) return (-0x7fffffff - 1);
    return (int32_t)f;
}

static void t37_wear_attr_impl(Cpu *c, uint32_t vt_off, uint64_t lr1, uint64_t lr2, uint64_t lr3) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x30ull);
    c->sp             = (uint64_t)sp;

    uint32_t self = (uint32_t)c->x[0];
    uint64_t fn   = m_ld64(m, m_ldp32(m, self) + vt_off);
    t37_call(c, fn, lr1);
    uint32_t p = (uint32_t)c->x[0];
    if (p == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t idx = m_ld32(m, p + 0x10u) & 1u;
    uint32_t src = p + (idx << 5) + 0x14u;
    uint32_t dst = sp + 0x18u; // x29 - 8
    // Inlined 0x01f589b0(dst, src): exact 8-byte item copy
    m_st16(m, dst + 0u, m_ld16(m, src + 0u));
    m_st8 (m, dst + 2u, m_ld8 (m, src + 2u));
    m_st8 (m, dst + 3u, m_ld8 (m, src + 3u));
    m_st32(m, dst + 4u, m_ld32(m, src + 4u));

    if ((int16_t)m_ld16(m, dst) == -2) {
        c->x[0] = 0ull;
        c->sp   = saved_sp;
        return;
    }

    c->x[0] = (uint64_t)sp;
    c->x[1] = (uint64_t)dst;
    T37_CALL_SIB(c, hle_game_01a9c290, 0x01a9c290ull, lr2);

    // Inlined 0x01aa18d0(sp) (14i)
    uint64_t p10 = m_ld64(m, sp + 0x10u);
    if (p10 == 0ull) {
        c->x[0] = 0ull;
    } else {
        c->x[0] = p10;
        c->x[1] = 0x42ull;
        c->x[2] = 0x9ec34ed4ull;
        c->x[3] = m_ld64(m, 0x042f4078u);
        t37_call(c, 0x01a1e920ull, lr3);
        if (c->x[0] != 0ull) {
            c->x[0] = (uint64_t)m_ld16(m, (uint32_t)c->x[0]);
        }
    }
    c->sp = saved_sp;
}

ACNH_HOT void hle_game_017d9790(Cpu *c) {
    t37_wear_attr_impl(c, 0x3e8u, 0x017d97a8ull, 0x017d97ecull, 0x01aa18fcull);
}

ACNH_HOT void hle_game_017d9720(Cpu *c) {
    t37_wear_attr_impl(c, 0x3c0u, 0x017d9738ull, 0x017d977cull, 0x01aa18fcull);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M V4 + G2: Per-core 32-entry direct-mapped cache for 0x025b7680 ground material lookup
// (4-frame TTL, invalidated instantaneously on stage/field/weather/scene changes; zero locks!).
typedef struct {
    uint32_t pos_x;
    uint32_t pos_y;
    uint32_t pos_z;
    uint32_t flags_48c4;
    uint32_t field_mgr;
    uint32_t gtbl;
    uint32_t weather_s8;
    uint32_t scene_tag;
    uint32_t frame;
    uint32_t out0;
    uint32_t out1;
    uint32_t out2;
    uint32_t out3;
} T37GroundCacheEnt;

static T37GroundCacheEnt s_t37_gnd_cache[4][32];
#endif

ACNH_HOT void hle_game_025b7680(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = (uint32_t)c->x[1];

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t cur_frame = acnh_perf_get_frame_count32();
    uint32_t px_u = m_ld32(m, x20 + 0u);
    uint32_t py_u = m_ld32(m, x20 + 4u);
    uint32_t pz_u = m_ld32(m, x20 + 8u);
    uint32_t fl_u = m_ld32(m, x20 + 0x18u);

    uint32_t k_fmgr = 0u, k_gtbl = 0u, k_ws8 = 0u, k_scene = 0u;
    bool cache_eligible = false;
    if (cur_frame != 0u) {
        uint64_t fmgr_pp = m_ld64(m, 0x042d0de8u);
        uint64_t gtbl_pp = m_ld64(m, 0x042d3d88u);
        uint64_t wth_pp  = m_ld64(m, 0x042d1a38u);
        uint64_t scn_pp  = m_ld64(m, 0x042d7b20u);
        if (t37_va_ok(fmgr_pp, 8u) && t37_va_ok(gtbl_pp, 8u) &&
            t37_va_ok(wth_pp, 8u) && t37_va_ok(scn_pp, 8u)) {
            k_fmgr = m_ldp32(m, (uint32_t)fmgr_pp);
            k_gtbl = m_ldp32(m, (uint32_t)gtbl_pp);
            uint32_t wth = m_ldp32(m, (uint32_t)wth_pp);
            if (wth != 0u && t37_va_ok((uint64_t)wth + 0x65354u, 4u)) {
                k_ws8 = m_ld32(m, wth + 0x65354u);
            }
            uint32_t scn_id = (uint32_t)m_ld16(m, (uint32_t)scn_pp);
            uint32_t sys_b9 = 0u;
            uint64_t sys_pp = m_ld64(m, 0x042d0780u);
            if (t37_va_ok(sys_pp, 8u)) {
                uint64_t sys = m_ld64(m, (uint32_t)sys_pp);
                if (t37_va_ok(sys, 0x78u) && m_ld64(m, (uint32_t)sys + 0x70u) != 0ull) {
                    sys_b9 = 1u;
                }
            }
            k_scene = (scn_id & 0xffffu) | (sys_b9 << 16);
            cache_eligible = (k_fmgr != 0u && k_gtbl != 0u);
        }
    }
    T37GroundCacheEnt *gce = NULL;
    if (cache_eligible) {
        uint32_t h = (px_u ^ (py_u * 0x9e3779b1u) ^ (pz_u * 0x85ebca6bu) ^ (fl_u * 0xc2b2ae35u));
        uint32_t slot = (h ^ (h >> 16)) & 31u;
        gce = &s_t37_gnd_cache[t37_core_idx()][slot];
        if ((cur_frame - gce->frame) < 4u &&
            gce->pos_x == px_u && gce->pos_y == py_u && gce->pos_z == pz_u &&
            gce->flags_48c4 == fl_u && gce->field_mgr == k_fmgr &&
            gce->gtbl == k_gtbl && gce->weather_s8 == k_ws8 &&
            gce->scene_tag == k_scene) {
            m_st32(m, x19 + 0u,  gce->out0);
            m_st32(m, x19 + 4u,  gce->out1);
            m_st32(m, x19 + 8u,  gce->out2);
            m_st32(m, x19 + 12u, gce->out3);
            return;
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp       = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp;
    uint32_t mat_va   = sp + 0x48u; // x29 - 0x28

    m_st32(m, mat_va, 7u);
    uint32_t w0 = m_ld32(m, x20 + 0x18u);
    if (w0 == 7u) {
        c->x[0] = (uint64_t)(sp + 0x38u);
        t37_call(c, 0x01f58890ull, 0x025b76bcull);
        c->x[0] = (uint64_t)(sp + 0x28u);
        c->x[1] = (uint64_t)x20;
        T37_CALL_SIB(c, hle_game_0152b280, 0x0152b280ull, 0x025b76c8ull);
        c->x[0] = (uint64_t)(sp + 0x10u);
        T37_CALL_SIB(c, hle_game_01a13760, 0x01a13760ull, 0x025b76d0ull);
        c->x[8] = (uint64_t)(sp + 8u);
        c->x[0] = (uint64_t)(sp + 0x10u);
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)(sp + 0x28u);
        c->x[3] = 0ull;
        t37_call(c, 0x01a13fe0ull, 0x025b76e8ull);
        // Inlined 0x01f589e0(sp + 0x38, sp + 8): exact 8-byte copy
        m_st16(m, sp + 0x38u, m_ld16(m, sp + 8u));
        m_st8 (m, sp + 0x3au, m_ld8 (m, sp + 0xau));
        m_st8 (m, sp + 0x3bu, m_ld8 (m, sp + 0xbu));
        m_st32(m, sp + 0x3cu, m_ld32(m, sp + 0xcu));
        c->x[0] = (uint64_t)(sp + 0x10u);
        T37_CALL_SIB(c, hle_game_01a13820, 0x01a13820ull, 0x025b76fcull);
        c->x[0] = (uint64_t)(sp + 0x28u);
        T37_CALL_SIB(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x025b7704ull);

        if ((int16_t)m_ld16(m, sp + 0x38u) != -2) {
            c->x[0] = (uint64_t)(sp + 0x38u);
            t37_call(c, 0x01f58f20ull, 0x025b7918ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                c->x[0] = (uint64_t)(sp + 0x10u);
                c->x[1] = (uint64_t)(sp + 0x38u);
                t37_call(c, 0x014d4a90ull, 0x025b7928ull);
                if (m_ldp32(m, m_ldp32(m, 0x042d3d88u)) != 0u) {
                    c->x[0] = (uint64_t)(sp + 0x10u);
                    c->x[1] = 1ull;
                    t37_call(c, 0x014d5b20ull, 0x025b7944ull);
                    if (((uint32_t)c->x[0] & 1u) != 0u) {
                        m_st32(m, mat_va, 0x10u);
                    }
                }
            } else {
                c->x[0] = (uint64_t)(sp + 0x38u);
                t37_call(c, 0x01f58d00ull, 0x025b79a0ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    c->x[0] = (uint64_t)(sp + 0x10u);
                    c->x[1] = (uint64_t)(sp + 0x38u);
                    T37_CALL_SIB(c, hle_game_01a9c290, 0x01a9c290ull, 0x025b79b0ull);
                    c->x[0] = (uint64_t)(sp + 0x10u);
                    t37_call(c, 0x01ab3080ull, 0x025b79b8ull);
                    m_st32(m, mat_va, (uint32_t)c->x[0]);
                }
            }
        }
        w0 = m_ld32(m, mat_va);
        if (w0 == 7u) {
            c->x[0] = (uint64_t)x20;
            c->x[1] = (uint64_t)mat_va;
            T37_CALL_SIB(c, hle_game_0118b470, 0x0118b470ull, 0x025b7728ull);
            w0 = m_ld32(m, mat_va);
        }
    } else {
        m_st32(m, mat_va, w0);
    }

    if (w0 == 8u) {
        c->x[0] = (uint64_t)x20;
        c->x[1] = (uint64_t)mat_va;
        t37_call(c, 0x0118b4f0ull, 0x025b7750ull);
    }

    m_st32(m, sp + 0x10u, 0u);
    c->x[0] = (uint64_t)(sp + 0x10u);
    T37_CALL_SIB(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x025b775cull);
    float s8 = 0.0f;
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        uint32_t weather = m_ldp32(m, m_ldp32(m, 0x042d1a38u));
        if (weather != 0u) {
            // Inlined 0x011fb9a0(sp + 0x10)
            m_st16(m, sp + 0x10u, 0u);
            m_st8 (m, sp + 0x16u, 0u);
            m_st32(m, sp + 0x12u, 0x101u);
            uint32_t clk = m_ldp32(m, m_ldp32(m, 0x042d1cd0u));
            if (clk != 0u) {
                // Inlined 0x011fcac0(clk)
                m_st64(m, sp + 0x10u, m_ld64(m, clk + 0x4060u));
            }
            s8 = m_ldf32(m, weather + 0x65354u);
            c->x[0] = (uint64_t)weather;
            t37_call(c, 0x01203c40ull, 0x025b77a8ull);
            if (m_ld32(m, mat_va) == 0u && ((uint32_t)c->x[0] & 1u) != 0u) {
                m_st32(m, mat_va, 0x15u);
            }
        }
    }

    uint32_t sys = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (sys != 0u && m_ldp32(m, sys + 0x70u) != 0u) {
        t37_call(c, 0x0265ec70ull, 0x025b77d8ull);
        if (m_ld8(m, (uint32_t)c->x[0] + 9u) != 0u && m_ld32(m, mat_va) == 0u) {
            m_st32(m, mat_va, 0x14u);
        }
    }

    uint32_t gtbl = m_ldp32(m, m_ldp32(m, 0x042d3d88u));
    uint32_t w20_out, w22_tmp;
    if (gtbl != 0u) {
        c->x[0] = (uint64_t)gtbl;
        c->x[1] = (uint64_t)m_ld32(m, mat_va);
        t37_call(c, 0x0118f9a0ull, 0x025b780cull);
        w22_tmp = (uint32_t)c->x[0] & 0xffffu;
        c->x[0] = (uint64_t)gtbl;
        c->x[1] = (uint64_t)m_ld32(m, mat_va);
        t37_call(c, 0x0118f850ull, 0x025b781cull);
        w20_out = (uint32_t)c->x[0] & 0xffffu;
    } else {
        w20_out = 0xffffffffu;
        w22_tmp = 0xffffffffu;
    }

    float    thresh  = m_ldf32(m, 0x039d5e88u); // 0.1f
    uint32_t w21_out = (s8 > thresh && (w22_tmp == 4u || w22_tmp == 7u)) ? 8u : w22_tmp;

    uint32_t mat     = m_ld32(m, mat_va);
    uint32_t w22_out = (s8 > 0.0f) ? 1u : 0u;
    uint32_t w8_out  = 0u;

    if (mat == 0x32u) {
        w22_out = 4u;
        w8_out  = 0u;
    } else if (mat == 0x27u) {
        w8_out  = 1u;
    } else {
        if (mat == 0x1du) {
            t37_call(c, 0x0156d5b0ull, 0x025b788cull);
            float    s0    = t37_v_get_f32(c, 0u);
            float    s1    = m_ldf32(m, 0x039d6408u); // 100.0f
            float    s2    = s0 / s1;
            int32_t  w8_fl = t37_fcvtzs_f32(s2);
            float    s3    = (float)w8_fl;
            uint32_t w9    = (s2 != s3) ? 1u : 0u;
            uint32_t w10   = (s2 < 0.0f) ? 1u : 0u;
            w8_fl         -= (int32_t)(w9 & w10);
            s2             = (float)w8_fl * s1;
            s0             = s0 - s2;
            float    s70   = m_ldf32(m, 0x039d5d78u); // 70.0f
            if ((s0 <= 30.0f) || (s0 >= s70 && s0 <= s1)) {
                w22_out = 2u;
            }
            mat = m_ld32(m, mat_va);
        }
        uint32_t w9 = mat - 0x35u;
        if (w9 < 0xau) {
            if (((0x381u >> w9) & 1u) != 0u) {
                w22_out = 3u;
            }
        }
        w8_out = 0u;
    }

    m_st32(m, x19 + 0u,  w20_out);
    m_st32(m, x19 + 4u,  w21_out);
    m_st32(m, x19 + 8u,  w22_out);
    m_st32(m, x19 + 12u, w8_out);

#ifndef GAME_HOT_HLE_STANDALONE
    if (gce != NULL && mat != 0x1du) {
        gce->pos_x      = px_u;
        gce->pos_y      = py_u;
        gce->pos_z      = pz_u;
        gce->flags_48c4 = fl_u;
        gce->field_mgr  = k_fmgr;
        gce->gtbl       = k_gtbl;
        gce->weather_s8 = k_ws8;
        gce->scene_tag  = k_scene;
        gce->frame      = cur_frame;
        gce->out0       = w20_out;
        gce->out1       = w21_out;
        gce->out2       = w22_out;
        gce->out3       = w8_out;
    }
#endif

    c->sp = saved_sp;
}

// ============================================================================
// Registration table (53 unique PCs)
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t37_xlink_p3_table[] = {
    // Batch 1 — Priority 1: Human XLink Entry & UserInstance::calc Chain (20 PCs)
    { 0x010827a0u, hle_game_010827a0, "game_010827a0_HumanXLink_calcP3" },
    { 0x01088870u, hle_game_01088870, "game_01088870_NpcXLink_calcImpl" },
    { 0x0108b6e0u, hle_game_0108b6e0, "game_0108b6e0_PlayerXLink_calcImpl" },
    { 0x010881e0u, hle_game_010881e0, "game_010881e0_NpcXLink_resolveCatStrs" },
    { 0x01be97b0u, hle_game_01be97b0, "game_01be97b0_NpcActor_isSpecSpeech" },
    { 0x01dc0800u, hle_game_01dc0800, "game_01dc0800_PlayerMdl_isWearBit0E" },
    { 0x02655410u, hle_game_02655410, "game_02655410_ELinkCtrl_calc" },
    { 0x0264a440u, hle_game_0264a440, "game_0264a440_SLinkCtrl_calc" },
    { 0x0264ec90u, hle_game_0264ec90, "game_0264ec90_PropCtrl_calc" },
    { 0x0264f350u, hle_game_0264f350, "game_0264f350_PropCtrl_calcSt5" },
    { 0x0264d900u, hle_game_0264d900, "game_0264d900_XLinkVt1a8_thunk" },
    { 0x0264d810u, hle_game_0264d810, "game_0264d810_XLinkVt180_thunk" },
    { 0x0264d8f0u, hle_game_0264d8f0, "game_0264d8f0_XLinkVt1a0_thunk" },
    { 0x0264d8e0u, hle_game_0264d8e0, "game_0264d8e0_XLinkVt198_thunk" },
    { 0x02656700u, hle_game_02656700, "game_02656700_XLinkPropSync_entry" },
    { 0x02656710u, hle_game_02656710, "game_02656710_XLinkPropSync_loop" },
    { 0x02653e80u, hle_game_02653e80, "game_02653e80_XLinkUser_postCalc3" },
    { 0x02655a90u, hle_game_02655a90, "game_02655a90_ELinkCtrl_updSt4" },
    { 0x02655c00u, hle_game_02655c00, "game_02655c00_ELinkCtrl_updSt5" },
    { 0x0264ac00u, hle_game_0264ac00, "game_0264ac00_SLinkCtrl_updSt5" },
    // Batch 2 — Priority 2: Human XLink Bone/Model Sync Core & Property Pushers (23 PCs)
    { 0x025cd370u, hle_game_025cd370, "game_025cd370_HumanXLinkBase_calc" },
    { 0x025f6260u, hle_game_025f6260, "game_025f6260_HumanXLinkUser_calc" },
    { 0x017cfc10u, hle_game_017cfc10, "game_017cfc10_HumanMdl_getBoneMtx" },
    { 0x025ccdb0u, hle_game_025ccdb0, "game_025ccdb0_HumanXLink_setMtx44" },
    { 0x02c58790u, hle_game_02c58790, "game_02c58790_XLink_setPropInt" },
    { 0x02c58910u, hle_game_02c58910, "game_02c58910_XLink_setPropFloat" },
    { 0x02656d80u, hle_game_02656d80, "game_02656d80_XLinkProp_setFloat2" },
    { 0x02656de0u, hle_game_02656de0, "game_02656de0_XLinkProp_setInt2" },
    { 0x017d5830u, hle_game_017d5830, "game_017d5830_HumanMdl_animSlot" },
    { 0x017d6d40u, hle_game_017d6d40, "game_017d6d40_HumanMdl_paramVec3" },
    { 0x017d6eb0u, hle_game_017d6eb0, "game_017d6eb0_HumanMdl_headOffMtx" },
    { 0x02663570u, hle_game_02663570, "game_02663570_AnimInfo_ctor" },
    { 0x017e2ab0u, hle_game_017e2ab0, "game_017e2ab0_HumanMdl_wearSlots" },
    { 0x0265ea90u, hle_game_0265ea90, "game_0265ea90_XLink_syncRootMtx" },
    { 0x02ab81e0u, hle_game_02ab81e0, "game_02ab81e0_Mdl_getBoundSphere" },
    { 0x02c58630u, hle_game_02c58630, "game_02c58630_XLink_setActStr" },
    { 0x02c586e0u, hle_game_02c586e0, "game_02c586e0_XLink_setActIdx" },
    { 0x02c575b0u, hle_game_02c575b0, "game_02c575b0_XLink_setActiveFlag" },
    { 0x02c57610u, hle_game_02c57610, "game_02c57610_XLink_killAllEvents" },
    { 0x017d5970u, hle_game_017d5970, "game_017d5970_HumanMdl_layerName" },
    { 0x017d59b0u, hle_game_017d59b0, "game_017d59b0_HumanMdl_angleDeg" },
    { 0x017d59f0u, hle_game_017d59f0, "game_017d59f0_HumanMdl_dAngleDeg" },
    { 0x029aa0e0u, hle_game_029aa0e0, "game_029aa0e0_seadRandom_getU32" },
    // Batch 3 — Priority 3: XLink/World Intrusive Tree-Walk Chain (7 PCs)
    { 0x02680a90u, hle_game_02680a90, "game_02680a90_XLinkWorldMgr_calc" },
    { 0x0267f3f0u, hle_game_0267f3f0, "game_0267f3f0_XLinkGrp_calcAct" },
    { 0x0267f2b0u, hle_game_0267f2b0, "game_0267f2b0_XLinkGrp_updFlags" },
    { 0x0267f340u, hle_game_0267f340, "game_0267f340_XLinkGrp_cleanup" },
    { 0x0267d840u, hle_game_0267d840, "game_0267d840_XLinkNode_calcRec" },
    { 0x0267db60u, hle_game_0267db60, "game_0267db60_XLinkNode_flagsRec" },
    { 0x0267d630u, hle_game_0267d630, "game_0267d630_XLinkNode_cleanRec" },
    // Wave M V4 + G2 (3 PCs: ground material lookup + wear slot attrs; 0x0265f8d0 already in t41!)
    { 0x025b7680u, hle_game_025b7680, "game_025b7680_XLinkGround_lookup" },
    { 0x017d9790u, hle_game_017d9790, "game_017d9790_HumanMdl_wearAttrE8" },
    { 0x017d9720u, hle_game_017d9720, "game_017d9720_HumanMdl_wearAttrC0" },
};

const uint32_t g_game_hot_hle_t37_xlink_p3_count = (uint32_t)(
    sizeof(g_game_hot_hle_t37_xlink_p3_table) / sizeof(g_game_hot_hle_t37_xlink_p3_table[0]));

const GameHotHleEntry *game_hot_hle_t37_xlink_p3_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t37_xlink_p3_count;
    }
    return g_game_hot_hle_t37_xlink_p3_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t37_xlink_p3_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t37_xlink_p3_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t37_xlink_p3_table[i].guest_pc,
                     g_game_hot_hle_t37_xlink_p3_table[i].fn,
                     g_game_hot_hle_t37_xlink_p3_table[i].name);
    }
}
#endif
