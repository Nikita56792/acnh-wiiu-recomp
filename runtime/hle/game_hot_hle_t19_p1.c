// Native C HLE implementations of Tier-19 (Wave 24) ACNH v1.0.0 Core 1 Phase-1 &
// Terrain/Param/Leaf Hotspots:
//
// Cluster A — Terrain / Ground / Water Height & Material Query Chain:
//   1. 0x01157270: FieldGroundManager::getHeightAndAttr (1.10-2.0% self + 3.4-8.1% wait, main_p0)
//      - Direct hle_sead_cs_lock/unlock, direct hle_game_01172740, inlined 0x0118ba40/0x0118b570/0x0118b5e0
//   2. 0x011577a0: FieldGroundManager::getBaseHeightAndAttr (0.5% PC, hot_0 cross-RPL)
//      - Direct hle_game_01172740 + inlined 0x0118ba40/0x0118b570
//   3. 0x017bccf0: calcGroundAndWaterHeight (0.99-1.4% self, main_p2 COLD)
//      - Inlines 0x0171cfa0, 0x011577a0, 0x01157270, 0x01e6fb50->0x01e70ea0->0x01dd28f0,
//        ParamFloat::getValue (0x01037a50), 0x01186960->0x0118ef20->0x0118f070 fast path,
//        0x0152b280 (skips 0x0152b3e0 no-op), 0x01186cb0->0x011636f0->0x01182cc0,
//        0x01fe8ab0, and 0x0171d560!
//   4. 0x029a2a80 & 0x029a2a90: sead::CriticalSection::lock / unlock alias (main_p6 COLD)
//      - Direct forwarders to hle_sead_cs_lock / hle_sead_cs_unlock
//
// Cluster B — Global Param Holder & RTTI checkDerivedRuntimeTypeInfo Chain:
//   5. 0x01dd28f0: ParamHolder::checkDerivedRuntimeTypeInfo (1.07-2.1% PC, main_p3 COLD, 100% vtable)
//      - Inlines 0x010582a0; eliminates 5x ldarb atomic barriers + cross-RPL call on initialized path
//   6. 0x01e70ea0: GetGlobalParamHolder(id) & 0x01e6fb50: GetDefaultGlobalParamHolder() (main_p3 COLD)
//      - Inlines 0x0105df70 + 0x01dd28f0; eliminates 2x ldarb + 2x cross-RPL hops
//
// Cluster C — Ultra-Hot Cross-RPL Leaf Functions:
//   7. 0x0152b280: UnitPos::UnitPos(const Vec3f&) (0.97-1.8% PC, 494 callers)
//   8. 0x0152b3e0: UnitPos::~UnitPos() (0.84-1.1% PC, 3,899 callers, 1-insn ret no-op)
//   9. 0x0101cb70: Angle32::calcDirXZ (0.63-1.1% PC, main_p0 COLD, 148 callers)
//  10. 0x01bc82d0: 5-insn state getter leaf (0.53-0.9% PC, 250 callers)
//  11. 0x01da3fc0: 5-insn clamped enum copy leaf (0.42-0.9% PC, 2,602 callers)
//
// Cluster D — Top [p1prof] Serial Phase-1 Components (NO_DIRECT_CALL):
//  12. 0x01069670: StateMachineComponent::calcPhase1 (5.44 ms/f #1 [p1prof], main_p0)
//      - Fast-paths unbound (0x010219e0) & bound sead::Delegate (0x0100a7c0/0x01032490),
//        direct-calls hle_game_02f06900
//  13. 0x01586800: Fish/ActorPhase1::calcPhase1 (0.64 ms/f #6 [p1prof], main_p1)
//      - Inlines 0x01586910, 0x0171cfa0, 0x011577a0, 0x0171da80, 0x0171d560, 0x02f068d0 fast-path,
//        and direct tail-calls hle_game_01069670
//  14. 0x01bec1f0: Npc/PlayerBase::calcPhase1 (3.34 ms/f #2 [p1prof], main_p3)
//      - Eliminates cold main_p3 + 2x ldarb, inlines 0x01bc7ee0, 0x01033dd0,
//        vtable[+0x170] (0x01be9760) fast-path, and 0x01c79240 fast-path -> hle_game_02f06900
//  15. 0x01da93c0: PlayerBase::calcPhase1 (1.03 ms/f #3 [p1prof], main_p3)
//      - Skips 0x01e5a550 trampoline directly to 0x017bde90, inlines 0x01047130
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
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
#include "game_hot_hle.h"
#include "game_hot_hle_t10.h"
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
#include "wiiu_platform.h"
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern void hle_game_010582a0(Cpu *c);
extern void hle_game_017bde90(Cpu *c);
extern void hle_game_01ca4290(Cpu *c);
extern void hle_game_01be9480(Cpu *c);
extern void hle_game_01c1e2e0(Cpu *c);
extern void hle_game_01c79240(Cpu *c);
extern void hle_game_01e8be40(Cpu *c);
extern void hle_game_01da9420(Cpu *c);
extern void hle_game_01a14d00(Cpu *c) __attribute__((weak));
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#ifdef T19_FIELD_RW_TEST
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
extern void wiiu_thread_yield(void);
#endif
#endif

// Wave J J2-B.4a: Weak fallbacks for distant/off-screen Fish 10 Hz water-elevation throttle
// (strong definitions in acnh_perf_hooks.c; zero undefined weak relocations on Wii U!).
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS) || defined(WAVE_M_TEST_OPT)
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) { return 0u; }
__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) bool acnh_perf_should_throttle_distant_fish(
    const uint8_t *mem, uint32_t actor_va, float px, float pz) {
    (void)mem;
    (void)actor_va;
    (void)px;
    (void)pz;
    return false;
}
__attribute__((weak)) bool acnh_perf_should_throttle_distant_fish_p1(
    const uint8_t *mem, uint32_t actor_va, float px, float pz) {
    (void)mem;
    (void)actor_va;
    (void)px;
    (void)pz;
    return false;
}
static inline bool t19_va_ok(uint64_t va, uint64_t len) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}
#endif

// ============================================================================
// Common endian-safe memory, float, vector, and dispatch helpers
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
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return u32_to_f32(le_ld32(c->v[reg].b));
}

// Writes 32-bit scalar float bits to V128 lane 0 (canonical LE) and zeroes bits 32..127.
ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_set_f32_zero_hi(Cpu *c, uint32_t reg, float v) {
    v_set_u32_zero_hi(c, reg, f32_to_u32(v));
}

// Exact AArch64 FCVTZS (32-bit signed int, round toward zero, saturate, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t arm_fcvtzs_f32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

// Exact AArch64 floor idiom: fcvtzs -> scvtf -> subtract 1 if (x != (float)i && x < 0.0f)
ACNH_ALWAYS_INLINE int32_t arm_floor_f32_i32(float x) {
    int32_t  i   = arm_fcvtzs_f32(x);
    float    fi  = (float)i;
    uint32_t adj = ((x != fi) && (x < 0.0f)) ? 1u : 0u;
    return (int32_t)((uint32_t)i - adj);
}

static __attribute__((noinline)) void t19_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t19_direct_call(Cpu *c, void (*fn)(Cpu *), uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t19_call_01172740(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01172740, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_02f06900(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_02f06900, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_017bde90(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_017bde90, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01ca4290(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01ca4290, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01be9480(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01be9480, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01c1e2e0(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01c1e2e0, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01c79240_slow(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01c79240, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01e8be40(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01e8be40, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01da9420(Cpu *c, uint64_t ret_lr) {
    t19_direct_call(c, hle_game_01da9420, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01a14d00(Cpu *c, uint64_t ret_lr) {
    if (__builtin_expect(hle_game_01a14d00 != NULL, 1)) {
        t19_direct_call(c, hle_game_01a14d00, ret_lr);
    } else {
        t19_call(c, 0x01a14d00ull, ret_lr);
    }
}
ACNH_ALWAYS_INLINE void t19_call_cs_lock(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_sead_cs_lock(c);
}
ACNH_ALWAYS_INLINE void t19_call_cs_unlock(Cpu *c, uint64_t ret_lr) {
    (void)ret_lr;
    hle_sead_cs_unlock(c);
}
#else
ACNH_ALWAYS_INLINE void t19_call_01172740(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01172740ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_02f06900(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x02f06900ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_017bde90(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x017bde90ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01ca4290(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01ca4290ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01be9480(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01be9480ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01c1e2e0(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01c1e2e0ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01c79240_slow(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01c79240ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01e8be40(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01e8be40ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01da9420(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01da9420ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_01a14d00(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x01a14d00ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_cs_lock(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x029a2a80ull, ret_lr);
}
ACNH_ALWAYS_INLINE void t19_call_cs_unlock(Cpu *c, uint64_t ret_lr) {
    t19_call(c, 0x029a2a90ull, ret_lr);
}
#endif

// ============================================================================
// Cluster C — Ultra-Hot Cross-RPL Leaf Functions
// ============================================================================

// 1. 0x0152b3e0: UnitPos::~UnitPos() — 1-instruction `ret` no-op (3,899 callers)
ACNH_HOT void hle_game_0152b3e0(Cpu *c) {
    (void)c;
}

// Inlined helper for 0x0152b280: world Vec3f (x, *, z) -> 5-unit grid (gx, gz)
ACNH_ALWAYS_INLINE void t19_pos_to_grid(const uint8_t *m, uint32_t pos_va,
                                        int32_t *out_gx, int32_t *out_gz) {
    float fx = m_ldf32(m, pos_va + 0u);
    float fz = m_ldf32(m, pos_va + 8u);
    int32_t gx = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(fx) / 5.0f) -
                           ((fx < 0.0f) ? 1u : 0u));
    int32_t gz = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(fz) / 5.0f) -
                           ((fz < 0.0f) ? 1u : 0u));
    *out_gx = gx;
    *out_gz = gz;
}

// 2. 0x0152b280: UnitPos::UnitPos(const Vec3f&) (25 insns, 0.97-1.8% PC, 494 callers)
ACNH_HOT void hle_game_0152b280(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t dst_va = (uint32_t)c->x[0];
    uint32_t pos_va = (uint32_t)c->x[1];

    uint64_t vtbl = m_ld64(m, 0x042e4368u) + 0x10ull;
    m_st64(m, dst_va + 8u, 0ull);
    m_st64(m, dst_va + 0u, vtbl);
    if (__builtin_expect(dst_va != 0u, 1)) {
        int32_t gx, gz;
        t19_pos_to_grid(m, pos_va, &gx, &gz);
        m_st32(m, dst_va + 8u,  (uint32_t)gx);
        m_st32(m, dst_va + 12u, (uint32_t)gz);
    }
}

// 3. 0x01bc82d0: 5-insn state getter leaf (0.53-0.9% PC, 250 callers)
ACNH_HOT void hle_game_01bc82d0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p = m_ldp32(m, (uint32_t)c->x[0]);
    uint32_t b = (uint32_t)m_ld8(m, p + 0x476u);
    c->x[0] = (uint64_t)(b != 0u ? b : 1u);
}

// 4. 0x01da3fc0: 5-insn clamped enum copy leaf (0.42-0.9% PC, 2,602 callers)
ACNH_HOT void hle_game_01da3fc0(Cpu *c) {
    uint8_t *m = c->mem;
    uint8_t b = m_ld8(m, (uint32_t)c->x[1]);
    m_st8(m, (uint32_t)c->x[0], (b < 8u) ? b : 0xffu);
}

// 5. 0x0101cb70: Angle32::calcDirXZ(const u32* angle, Vec3f* out, float scale)
//    (25 insns, 0.63-1.1% PC, main_p0 COLD, 148 callers)
ACNH_HOT void hle_game_0101cb70(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t out_va = (uint32_t)c->x[1];
    if (__builtin_expect(out_va == 0u, 0)) {
        return;
    }
    uint32_t ang   = m_ld32(m, (uint32_t)c->x[0]);
    float    scale = v_get_f32(c, 0u);
    float    frac  = (float)(ang & 0x00ffffffu) * m_ldf32(m, 0x039d5c7cu);
    uint32_t tbl   = m_ldp32(m, 0x042d1428u);
    uint32_t ent   = tbl + ((ang >> 20) & 0xff0u);

    float s3 = m_ldf32(m, ent + 0u);
    float s4 = m_ldf32(m, ent + 4u);
    float s2 = m_ldf32(m, ent + 8u);
    float s5 = m_ldf32(m, ent + 12u);

    float sin_v = s3 + (s4 * frac);
    float cos_v = s2 + (frac * s5);

    m_stf32(m, out_va + 0u, sin_v * scale);
    m_st32(m,  out_va + 4u, 0u);
    m_stf32(m, out_va + 8u, cos_v * scale);
}

// ============================================================================
// Cluster B — Global Param Holder & RTTI checkDerivedRuntimeTypeInfo Chain
// ============================================================================

// Slow-path static-init guard initializer matching C++ ABI __cxa_guard_acquire/release:
//   if (__cxa_guard_acquire(guard_va)) { *(u64*)obj_va = *(u64*)vtbl_got + 0x10; __cxa_guard_release(guard_va); }
static __attribute__((noinline)) void t19_init_rtti_guard(
    Cpu *c, uint32_t guard_got, uint32_t obj_got, uint32_t vtbl_got,
    uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    uint64_t guard_va = m_ld64(m, guard_got);
    c->x[0] = guard_va;
    t19_call(c, 0x0320e3e0ull, lr_acq);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t vtbl = m_ld64(m, vtbl_got) + 0x10ull;
        uint32_t obj_va = m_ldp32(m, obj_got);
        m_st64(m, obj_va, vtbl);
        c->x[0] = m_ld64(m, guard_got);
        t19_call(c, 0x0320e3f0ull, lr_rel);
    }
}

ACNH_ALWAYS_INLINE uint32_t t19_rtti_check_01dd28f0(Cpu *c, uint64_t type_info) {
    const uint8_t *m = c->mem;

    // Guard 1: 0x042fbec0 / type 0x042fbec8 / vtbl 0x042d23f8
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042fbec0u)) & 1u) == 0u, 0)) {
        t19_init_rtti_guard(c, 0x042fbec0u, 0x042fbec8u, 0x042d23f8u,
                            0x01dd295cull, 0x01dd2988ull);
    }
    if (__builtin_expect(type_info == m_ld64(m, 0x042fbec8u), 1)) {
        return 1u;
    }

    // Guard 2: 0x042d2418 / type 0x042d2420 / vtbl 0x042d2428
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d2418u)) & 1u) == 0u, 0)) {
        t19_init_rtti_guard(c, 0x042d2418u, 0x042d2420u, 0x042d2428u,
                            0x01dd29b0ull, 0x01dd29dcull);
    }
    if (type_info == m_ld64(m, 0x042d2420u)) {
        return 1u;
    }

    // Inlined tail-call 0x010582a0(type_info):
    // Guard 3: 0x042d2438 / type 0x042d2440 / vtbl 0x042d1860
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d2438u)) & 1u) == 0u, 0)) {
        t19_init_rtti_guard(c, 0x042d2438u, 0x042d2440u, 0x042d1860u,
                            0x0105832cull, 0x0105835cull);
    }
    if (type_info == m_ld64(m, 0x042d2440u)) {
        return 1u;
    }

    // Guard 4: 0x042d1868 / type 0x042d1870 / vtbl 0x042d1888
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d1868u)) & 1u) == 0u, 0)) {
        t19_init_rtti_guard(c, 0x042d1868u, 0x042d1870u, 0x042d1888u,
                            0x01058394ull, 0x010583c4ull);
    }
    if (type_info == m_ld64(m, 0x042d1870u)) {
        return 1u;
    }

    // Guard 5: 0x042d1878 / type 0x042d1880 / vtbl 0x042d0520
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d1878u)) & 1u) == 0u, 0)) {
        t19_init_rtti_guard(c, 0x042d1878u, 0x042d1880u, 0x042d0520u,
                            0x010583fcull, 0x0105842cull);
    }
    return (type_info == m_ld64(m, 0x042d1880u)) ? 1u : 0u;
}

// 6. 0x01dd28f0: ParamHolder::checkDerivedRuntimeTypeInfo(this, typeInfo)
//    (68 insns + inlined 0x010582a0, 1.07-2.1% PC, main_p3 COLD, 100% vtable calls)
ACNH_HOT void hle_game_01dd28f0(Cpu *c) {
    c->x[0] = (uint64_t)t19_rtti_check_01dd28f0(c, c->x[1]);
}

// Slow path for uninitialized default ParamHolder singleton in 0x01e70ea0
static __attribute__((noinline)) uint64_t t19_init_default_param_holder(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp_va = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    c->x[0] = m_ld64(m, 0x042fd7e8u);
    t19_call(c, 0x0320e3e0ull, 0x01e70f34ull);
    uint64_t obj = m_ld64(m, 0x042fd7f0u);
    if ((uint32_t)c->x[0] != 0u) {
        uint64_t s_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp_va + 0u, s_vtbl);
        m_st64(m, sp_va + 8u, 0x03991589ull);
        c->x[0] = obj;
        c->x[1] = (uint64_t)sp_va;
        t19_call(c, 0x01dc98f0ull, 0x01e70f64ull);

        c->x[0] = m_ld64(m, 0x042fd7f8u);
        c->x[1] = obj;
        c->x[2] = 0x0401c000ull;
        t19_call(c, 0x010001c0ull, 0x01e70f7cull);

        c->x[0] = m_ld64(m, 0x042fd7e8u);
        t19_call(c, 0x0320e3f0ull, 0x01e70f88ull);
    }
    c->sp = saved_sp;
    return obj;
}

// Core helper for 0x01e70ea0: GetGlobalParamHolder(uint32_t id)
ACNH_ALWAYS_INLINE uint64_t t19_helper_01e70ea0(Cpu *c, uint32_t id) {
    const uint8_t *m = c->mem;

    // Inlined 0x0105df70(tbl = *(0x042d16a8), id):
    //   return (id > 0x9d) ? NULL : tbl + ((int64_t)(int32_t)id << 4)
    if (__builtin_expect(id <= 0x9du, 1)) {
        uint32_t tbl = m_ldp32(m, m_ldp32(m, 0x042d16a8u));
        uint64_t obj = m_ld64(m, tbl + (id << 4));
        if (__builtin_expect(obj != 0ull, 1)) {
            if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042fbec0u)) & 1u) == 0u, 0)) {
                t19_init_rtti_guard(c, 0x042fbec0u, 0x042fbec8u, 0x042d23f8u,
                                    0x01e70f98ull, 0x01e70fc0ull);
            }
            uint32_t vtbl = m_ldp32(m, (uint32_t)obj);
            uint64_t fn   = m_ld64(m, vtbl + 0x10u);
            if (__builtin_expect(fn == 0x01dd28f0ull, 1)) {
                // 0x01dd28f0's very first comparison is typeInfo == *(u64*)0x042fbec8,
                // and guard 0x042fbec0 was just ensured initialized above -> always returns 1!
                return obj;
            }
            c->x[0] = obj;
            c->x[1] = m_ld64(m, 0x042fbec8u);
            t19_call(c, fn, 0x01e70ef8ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                return obj;
            }
        }
    }

    // Fallback default singleton
    if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042fd7e8u)) & 1u) == 0u, 0)) {
        return t19_init_default_param_holder(c);
    }
    return m_ld64(m, 0x042fd7f0u);
}

// 7. 0x01e70ea0: GetGlobalParamHolder(id) (73 insns, 0.2-0.7% self, main_p3 COLD)
ACNH_HOT void hle_game_01e70ea0(Cpu *c) {
    c->x[0] = t19_helper_01e70ea0(c, (uint32_t)c->x[0]);
}

// 8. 0x01e6fb50: GetDefaultGlobalParamHolder() (4 insns, 131 callers, main_p3 COLD)
ACNH_HOT void hle_game_01e6fb50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t id = m_ld32(m, m_ldp32(m, 0x042d8b28u));
    c->x[0] = t19_helper_01e70ea0(c, id);
}

// Fast-path ParamFloat::getValue (vtable[+0xf0]):
//   0x01037a50 is `add x0, x0, #0x24; ret` -> returns *(float*)(param + 0x24).
ACNH_ALWAYS_INLINE float t19_param_get_f32(Cpu *c, uint32_t param_va, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t vtbl = m_ldp32(m, param_va);
    uint64_t fn   = m_ld64(m, vtbl + 0xf0u);
    if (__builtin_expect(fn == 0x01037a50ull, 1)) {
        return m_ldf32(m, param_va + 0x24u);
    }
    c->x[0] = (uint64_t)param_va;
    t19_call(c, fn, ret_lr);
    return m_ldf32(m, (uint32_t)c->x[0]);
}

// ============================================================================
// Cluster A — Terrain / Ground / Water Height & Material Query Chain
// ============================================================================

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
// ============================================================================
// Wave 27C: Lock-Free Distributed Per-Thread RW-Lock for FieldGround/FieldCol
//
// Exhaustive disassembly audit of ACNH v1.0.0 main (.text 0x01000000..0x03211a60):
//   - FieldGroundManager & FieldCollisionMgr share the EXACT same object at
//     mgr = *(FieldMap**)0x042d0de8 + 0x28 (sead::CriticalSection at mgr + 0x08 = fm + 0x30,
//     OffsetList sentinel at mgr + 0x48 = fm + 0x70).
//   - ZERO callers in 0x01150000..0x0119a000 touch mgr + 0x08 via 0x029a25a0/25b0 or PLT mutexes.
//   - ALL 5 writers in the entire binary go exclusively through 0x029a2a80 / 0x029a2a90:
//       1. 0x01156970 (FieldGroundMgr dtor / clear)         [LR 0x011569a8]
//       2. 0x01156e30 (scene init / pushBack)               [LR 0x01156e88]
//       3. 0x01157060 (registerGroundCollider / pushBack)   [LR 0x011570a8]
//       4. 0x01157120 (scene unload / erase)                [LR 0x01157158]
//       5. 0x011571e0 (unregisterGroundCollider / erase)    [LR 0x01157218]
//   - ALL 12 readers (HLE 0x01157270 + HLE 0x0115e120 + 10 non-HLE sites in
//     0x011573e0, 0x01157640, 0x0115c5c8..0x0115cc78, 0x011637d0) are 100% read-only.
//
// Protocol (Dekker store-load with per-thread 64B cache-line-isolated slots):
//   - Reader fast path: ZERO mutex locks, ZERO cross-core L1D bouncing!
//     Each thread writes ONLY its own slot->depth (stays M in local L1D) via out-of-line
//     t19_xchg32() (rA==0 lwarx/stwcx. + sync -> Cemu-2.6 LOCK CMPXCHG/CASAL + Espresso
//     Store-Load barrier) and reads writer_active (stays S in all 3 cores' L1Ds).
//   - Writer path: acquires real guest CS (handles writer-writer exclusion & recursion),
//     bumps terrain gen, sets writer_active = 1 via t19_xchg32(), drains all other threads'
//     slots[].depth == 0, isync.
//   - Nested readers (e.g. 0x01157270 inside 0x0115e120), reader-inside-writer, and
//     writer-backoff slow path are all 100% race-free and deadlock-free.
// ============================================================================

#define T19_FIELD_RW_SLOTS 16u

typedef struct __attribute__((aligned(64))) T19FieldRwSlot {
    volatile uintptr_t owner;
    volatile uint32_t  depth;
    uint32_t           _pad[14];
} T19FieldRwSlot;

typedef struct __attribute__((aligned(64))) T19FieldRwState {
    volatile uint32_t  writer_active;
    volatile uintptr_t writer_owner;
    volatile uint32_t  writer_depth;
    volatile uint32_t  writer_cs_va;
    volatile uint32_t  last_cs_va;
    uint32_t           _pad[11];
    T19FieldRwSlot     slots[T19_FIELD_RW_SLOTS];
} T19FieldRwState;

static T19FieldRwState s_field_rw;

#ifdef T19_FIELD_RW_TEST
void t19_field_rw_reset_for_test(void) {
    memset(&s_field_rw, 0, sizeof s_field_rw);
}
#endif

// Cemu-2.6-safe & Espresso-safe Dekker SEQ_CST 32-bit exchange:
//   - On Cemu 2.6, standalone `sync` (hwsync) is JIT'd to a NOP, allowing Store-Load
//     reordering; rA==0 lwarx/stwcx. lowers to host LOCK CMPXCHG / CASAL (full SC barrier).
//   - On real Espresso PPC32, lwsync orders prior stores before the RMW and sync orders
//     the RMW before subsequent Dekker loads.
//   - Out-of-line (noinline) so call sites emit zero inline barriers.
static __attribute__((noinline)) uint32_t t19_xchg32(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   stwcx. %3, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   sync"
        : "=&r"(old), "+m"(*ptr)
        : "b"(ptr), "r"(val)
        : "cr0", "memory"
    );
    return old;
#else
    uint32_t old = __atomic_exchange_n(ptr, val, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t19_acq_barrier(void) {
#ifdef __WIIU__
    __asm__ __volatile__("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

ACNH_ALWAYS_INLINE void t19_rel_barrier(void) {
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

// One-time thread-slot claim CAS (rA == 0 lwarx/stwcx. on Espresso PPC32 -> 0 BAD_LWARX!).
static inline int t19_cas_owner_zero(volatile uintptr_t *ptr, uintptr_t desired) {
#ifdef __WIIU__
    uint32_t old;
    uint32_t exp = 0u;
    uint32_t des = (uint32_t)desired;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "2:"
        : "=&r"(old), "+m"(*ptr)
        : "r"(ptr), "r"(exp), "r"(des)
        : "cc", "memory"
    );
    return (old == 0u);
#else
    uintptr_t exp = 0u;
    return __atomic_compare_exchange_n(ptr, &exp, desired, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_RELAXED) ? 1 : 0;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t19_get_field_cs_va(const uint8_t *m) {
    uint32_t slot = m_ldp32(m, 0x042d0de8u);
    if (__builtin_expect(slot == 0u, 0)) return 0u;
    uint32_t fm = m_ldp32(m, slot);
    if (__builtin_expect(fm == 0u, 0)) return 0u;
    return fm + 0x30u;
}

ACNH_ALWAYS_INLINE int t19_field_rw_find_slot(uintptr_t me) {
    uint32_t h = (uint32_t)(((me >> 6) ^ (me >> 10)) & (T19_FIELD_RW_SLOTS - 1u));
    if (__builtin_expect(s_field_rw.slots[h].owner == me, 1)) {
        return (int)h;
    }
    for (uint32_t i = 1u; i < T19_FIELD_RW_SLOTS; i++) {
        uint32_t idx = (h + i) & (T19_FIELD_RW_SLOTS - 1u);
        if (s_field_rw.slots[idx].owner == me) {
            return (int)idx;
        }
    }
    return -1;
}

static __attribute__((noinline)) int t19_field_rw_alloc_slot(uintptr_t me) {
    uint32_t h = (uint32_t)(((me >> 6) ^ (me >> 10)) & (T19_FIELD_RW_SLOTS - 1u));
    for (uint32_t i = 0u; i < T19_FIELD_RW_SLOTS; i++) {
        uint32_t idx = (h + i) & (T19_FIELD_RW_SLOTS - 1u);
        uintptr_t cur = s_field_rw.slots[idx].owner;
        if (cur == me) {
            return (int)idx;
        }
        if (cur == 0u && t19_cas_owner_zero(&s_field_rw.slots[idx].owner, me)) {
            return (int)idx;
        }
    }
    return -1;
}

// Fast shared-reader enter (used by HLE 0x01157270, HLE 0x0115e120, and non-HLE readers via 0x029a2a80).
// Returns: >0 = fast slot_idx+1, 0 = nested inside active writer on same thread, -1 = slow real CS held.
ACNH_HOT int t19_field_rw_read_lock(Cpu *c, uint32_t cs_va) {
    uint32_t fcs = t19_get_field_cs_va(c->mem);
    if (__builtin_expect(fcs == 0u || cs_va != fcs, 0)) {
        c->x[0] = (uint64_t)cs_va;
        hle_sead_cs_lock(c);
        return -1;
    }
    if (__builtin_expect(s_field_rw.last_cs_va != fcs, 0)) {
        s_field_rw.last_cs_va = fcs;
    }

    uintptr_t me = (uintptr_t)c;
    if (__builtin_expect(s_field_rw.writer_owner == me, 0)) {
        return 0;
    }

    int idx = t19_field_rw_find_slot(me);
    if (__builtin_expect(idx < 0, 0)) {
        idx = t19_field_rw_alloc_slot(me);
        if (__builtin_expect(idx < 0, 0)) {
            c->x[0] = (uint64_t)cs_va;
            hle_sead_cs_lock(c);
            return -1;
        }
    }

    T19FieldRwSlot *slot = &s_field_rw.slots[(uint32_t)idx];
    uint32_t d = slot->depth;
    if (__builtin_expect(d > 0u, 0)) {
        slot->depth = d + 1u;
        return idx + 1;
    }

    (void)t19_xchg32(&slot->depth, 1u);
    if (__builtin_expect(s_field_rw.writer_active == 0u, 1)) {
        t19_acq_barrier();
        return idx + 1;
    }

    // Writer active/draining: back off reader depth so writer completes, then wait on real CS.
    t19_rel_barrier();
    slot->depth = 0u;
    c->x[0] = (uint64_t)cs_va;
    hle_sead_cs_lock(c);
    return -1;
}

// Fast shared-reader exit (3 instructions on fast path!).
ACNH_HOT void t19_field_rw_read_unlock(Cpu *c, uint32_t cs_va, int mode) {
    if (__builtin_expect(mode > 0, 1)) {
        T19FieldRwSlot *slot = &s_field_rw.slots[(uint32_t)(mode - 1)];
        t19_rel_barrier();
        slot->depth = slot->depth - 1u;
        return;
    }
    if (mode < 0) {
        c->x[0] = (uint64_t)cs_va;
        hle_sead_cs_unlock(c);
    }
}

// Wave M M2.2/M2.3: Terrain generation counter (invalidates per-core terrain cache on write lock)
static volatile uint32_t s_t19_terrain_gen = 1u;

ACNH_ALWAYS_INLINE void t19_bump_terrain_gen(void) {
    uint32_t g = s_t19_terrain_gen + 1u;
    if (__builtin_expect(g == 0u, 0)) g = 1u;
    s_t19_terrain_gen = g;
}

static __attribute__((noinline)) void t19_field_rw_write_lock(Cpu *c, uint32_t cs_va) {
    c->x[0] = (uint64_t)cs_va;
    hle_sead_cs_lock(c);
    if (s_field_rw.writer_depth == 0u) {
        uintptr_t me = (uintptr_t)c;
        s_field_rw.writer_owner  = me;
        s_field_rw.writer_cs_va  = cs_va;
        t19_bump_terrain_gen();
        (void)t19_xchg32(&s_field_rw.writer_active, 1u);
        for (;;) {
            uint32_t busy = 0u;
            for (uint32_t i = 0u; i < T19_FIELD_RW_SLOTS; i++) {
                if (s_field_rw.slots[i].depth != 0u && s_field_rw.slots[i].owner != me) {
                    busy = 1u;
                    break;
                }
            }
            if (__builtin_expect(busy == 0u, 1)) {
                break;
            }
            wiiu_thread_yield();
        }
        t19_acq_barrier();
    }
    s_field_rw.writer_depth++;
}

static __attribute__((noinline)) void t19_field_rw_write_unlock(Cpu *c, uint32_t cs_va) {
    if (s_field_rw.writer_depth > 0u) {
        s_field_rw.writer_depth--;
        if (s_field_rw.writer_depth == 0u) {
            t19_bump_terrain_gen();
            t19_rel_barrier();
            s_field_rw.writer_owner  = 0u;
            s_field_rw.writer_cs_va  = 0u;
            s_field_rw.writer_active = 0u;
        }
    }
    c->x[0] = (uint64_t)cs_va;
    hle_sead_cs_unlock(c);
}

ACNH_ALWAYS_INLINE int t19_is_field_reader_lock_lr(uint32_t lr) {
    if (__builtin_expect(lr < 0x011572c4u || lr > 0x01163d30u, 1)) return 0;
    switch (lr) {
        case 0x011572c4u: // 0x01157270
        case 0x01157450u: // 0x011573e0 (hot: called by 0x011549b0 on all 3 cores!)
        case 0x01157694u: // 0x01157640
        case 0x0115c5ccu: // 0x0115c5c8
        case 0x0115c784u: // 0x0115c780
        case 0x0115c8f4u: // 0x0115c8f0
        case 0x0115cc7cu: // 0x0115cc78
        case 0x0115e14cu: // 0x0115e120
        case 0x01163954u: // 0x011637d0
        case 0x01163aa8u: // 0x011637d0
        case 0x01163bf0u: // 0x011637d0
        case 0x01163d30u: // 0x011637d0
            return 1;
        default:
            return 0;
    }
}

ACNH_ALWAYS_INLINE int t19_is_field_reader_unlock_lr(uint32_t lr) {
    if (__builtin_expect(lr < 0x01157380u || lr > 0x01163f40u, 1)) return 0;
    switch (lr) {
        case 0x01157380u: // 0x01157270
        case 0x01157614u: // 0x011573e0
        case 0x01157750u: // 0x01157640
        case 0x0115c640u: // 0x0115c5c8
        case 0x0115c7f8u: // 0x0115c780
        case 0x0115c968u: // 0x0115c8f0
        case 0x0115cce8u: // 0x0115cc78
        case 0x0115e1c4u: // 0x0115e120
        case 0x01163c60u: // 0x011637d0
        case 0x01163cc0u: // 0x011637d0
        case 0x01163d90u: // 0x011637d0
        case 0x01163f40u: // 0x011637d0
            return 1;
        default:
            return 0;
    }
}
#endif // !GAME_HOT_HLE_STANDALONE || T19_FIELD_RW_TEST

// 9-10. 0x029a2a80 & 0x029a2a90: sead::CriticalSection::lock / unlock alias
ACNH_HOT void hle_game_029a2a80(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
    uint32_t cs_va = (uint32_t)c->x[0];
    uint32_t fcs   = t19_get_field_cs_va(c->mem);
    if (__builtin_expect(cs_va != 0u && (cs_va == fcs || (fcs == 0u && cs_va == s_field_rw.last_cs_va)), 1)) {
        if (fcs != 0u && s_field_rw.last_cs_va != fcs) {
            s_field_rw.last_cs_va = fcs;
        }
        if (__builtin_expect(t19_is_field_reader_lock_lr((uint32_t)c->x[30]), 1)) {
            (void)t19_field_rw_read_lock(c, cs_va);
            return;
        }
        t19_field_rw_write_lock(c, cs_va);
        return;
    }
    hle_sead_cs_lock(c);
#else
    t19_call_cs_lock(c, 0x029a2a88ull);
#endif
}

ACNH_HOT void hle_game_029a2a90(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
    uint32_t cs_va = (uint32_t)c->x[0];
    uint32_t fcs   = t19_get_field_cs_va(c->mem);
    if (__builtin_expect(cs_va != 0u &&
                         (cs_va == fcs || cs_va == s_field_rw.writer_cs_va ||
                          (fcs == 0u && cs_va == s_field_rw.last_cs_va)), 1)) {
        if (__builtin_expect(t19_is_field_reader_unlock_lr((uint32_t)c->x[30]), 1)) {
            uintptr_t me = (uintptr_t)c;
            if (__builtin_expect(s_field_rw.writer_owner == me, 0)) {
                return;
            }
            int idx = t19_field_rw_find_slot(me);
            if (__builtin_expect(idx >= 0 && s_field_rw.slots[(uint32_t)idx].depth > 0u, 1)) {
                t19_rel_barrier();
                s_field_rw.slots[(uint32_t)idx].depth = s_field_rw.slots[(uint32_t)idx].depth - 1u;
                return;
            }
            hle_sead_cs_unlock(c);
            return;
        }
        if (s_field_rw.writer_owner == (uintptr_t)c && cs_va == s_field_rw.writer_cs_va) {
            t19_field_rw_write_unlock(c, cs_va);
            return;
        }
    }
    hle_sead_cs_unlock(c);
#else
    t19_call_cs_unlock(c, 0x029a2a98ull);
#endif
}

// Inlined 0x0118ba40 (13 insns, pure leaf)
ACNH_ALWAYS_INLINE uint32_t t19_helper_0118ba40(const uint8_t *m) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (mgr == 0u) return 0u;
    if (m_ld64(m, mgr + 0xa0u) == 0ull) return 0u;
    return (m_ld8(m, mgr + 0xf10u) != 0u) ? 1u : 0u;
}

// Inlined 0x01001bf0 (Murmur3_32 on null-terminated C string, seed w1)
static inline uint32_t t19_murmur3_cstr(const uint8_t *m, uint32_t str_va, uint32_t h) {
    const uint8_t *s = m + str_va;
    uint32_t len = 0u;
    for (;;) {
        uint32_t b0 = s[0];
        if (b0 == 0u) break;
        uint32_t b1 = s[1];
        if (b1 == 0u) {
            uint32_t k = b0 * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 1u;
            break;
        }
        uint32_t b2 = s[2];
        if (b2 == 0u) {
            uint32_t k = (b0 | (b1 << 8)) * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 2u;
            break;
        }
        uint32_t b3 = s[3];
        if (b3 == 0u) {
            uint32_t k = (b0 | (b1 << 8) | (b2 << 16)) * 0xcc9e2d51u;
            k = (k << 15) | (k >> 17);
            k *= 0x1b873593u;
            h ^= k;
            len += 3u;
            break;
        }
        uint32_t k = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        k *= 0xcc9e2d51u;
        k  = (k << 15) | (k >> 17);
        k *= 0x1b873593u;
        h ^= k;
        h  = (h << 13) | (h >> 19);
        h  = h * 5u + 0xe6546b64u;
        len += 4u;
        s   += 4;
    }
    h ^= len;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

// Inlined 0x01fef6b0 (24 insns): Stage/Indoor check via 0x02f027b0 + 0x02f02870 + Murmur3("Stage")
// Fast-paths the real SceneFactory::getSceneEntry (0x0100a8a0, 5 insns) & rodata "Stage" (0x03929550)
// with ZERO rt_dispatch, ZERO vcall, and ZERO hashing!
ACNH_ALWAYS_INLINE uint32_t t19_helper_01fef6b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g_c88 = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    uint64_t scene = (g_c88 != 0u) ? m_ld64(m, g_c88 + 0x330u) : 0ull;
    if (__builtin_expect(scene == 0ull, 0)) return 0u;

    uint32_t tbl_obj = m_ldp32(m, m_ldp32(m, 0x042d08d8u));
    uint32_t idx     = m_ld32(m, g_c88 + 0x338u);
    uint32_t vtbl    = m_ldp32(m, tbl_obj);
    uint64_t vfn     = m_ld64(m, vtbl + 0x18u);
    uint32_t str_va;
    if (__builtin_expect(vfn == 0x0100a8a0ull, 1)) {
        uint32_t entry_va = (uint32_t)(0x0401c950ull + (int64_t)(int32_t)idx * 0x18ll);
        str_va = m_ldp32(m, entry_va);
        if (__builtin_expect(str_va == 0x03929550u, 1)) {
            // Immutable rodata "Stage" -> Murmur3_32 == 0x758f7eaf; 0x0100a8a0 is pure.
            return m_ld32(m, (uint32_t)scene + 0x244u);
        }
        if (t19_murmur3_cstr(m, str_va, 0u) != 0x758f7eafu) return 0u;
        return m_ld32(m, (uint32_t)scene + 0x244u);
    }

    c->x[0] = (uint64_t)tbl_obj;
    c->x[1] = (uint64_t)idx;
    t19_call(c, vfn, 0x02f028a0ull);
    str_va = m_ldp32(m, (uint32_t)c->x[0]);
    if (t19_murmur3_cstr(m, str_va, 0u) != 0x758f7eafu) return 0u;

    // Re-read 0x02f027b0 after arbitrary vcall for 100% parity
    g_c88 = m_ldp32(m, m_ldp32(m, 0x042d0c88u));
    scene = (g_c88 != 0u) ? m_ld64(m, g_c88 + 0x330u) : 0ull;
    if (scene == 0ull) return 0u;
    return m_ld32(m, (uint32_t)scene + 0x244u);
}

// 18. 0x01fef6b0: Stage indoor-type getter (W2.2)
ACNH_HOT void hle_game_01fef6b0(Cpu *c) {
    c->x[0] = (uint64_t)t19_helper_01fef6b0(c);
}

// Inlined 0x01880740 (13 insns)
ACNH_ALWAYS_INLINE uint32_t t19_helper_01880740(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d71a0u));
    if (g == 0u) return 0u;
    return (t19_helper_01fef6b0(c) != 0u) ? 1u : 0u;
}

// 19. 0x01880740: isIndoorRoomActive (W2.2)
ACNH_HOT void hle_game_01880740(Cpu *c) {
    c->x[0] = (uint64_t)t19_helper_01880740(c);
}

// Core helper for 0x01157ab0 (86 insns, W2.2): indoor floor overlay ground-attribute lookup
static uint32_t t19_helper_01157ab0(Cpu *c, uint32_t pos_va) {
    uint8_t *m = c->mem;
    if (__builtin_expect(t19_helper_01880740(c) == 0u, 1)) return 7u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x90ull);
    c->sp = (uint64_t)sp_va;

    t19_call(c, 0x01880ff0ull, 0x01157adcull);
    uint32_t p0 = (uint32_t)c->x[0];
    int32_t  w8 = (int32_t)(int16_t)m_ld16(m, p0);
    if ((uint32_t)(w8 + 2) == 0u) {
        c->sp = saved_sp;
        return 7u;
    }

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    c->x[1] = (uint64_t)p0;
    t19_call(c, 0x01a9c290ull, 0x01157af4ull);

    c->x[0] = (uint64_t)(sp_va + 0x28u);
    t19_call(c, 0x01ab2fc0ull, 0x01157afcull);
    uint32_t w20 = (uint32_t)c->x[0];

    t19_call(c, 0x01881760ull, 0x01157b04ull);
    uint32_t r = (uint32_t)c->x[0];
    uint32_t w22;
    if (r == 2u) {
        w22 = 0u;
    } else if (r == 3u) {
        w22 = 1u;
    } else if (r == 4u) {
        t19_call(c, 0x01881e50ull, 0x01157b20ull);
        w22 = ((c->x[0] & 1ull) != 0ull) ? 3u : 2u;
    } else {
        c->sp = saved_sp;
        return 7u;
    }

    uint32_t g_d90 = m_ldp32(m, 0x042d3d90u);
    c->x[0] = m_ld64(m, g_d90);
    c->x[1] = (uint64_t)w20;
    t19_call(c, 0x01856270ull, 0x01157b50ull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp = saved_sp;
        return 7u;
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d07b8u));
    c->x[1] = (uint64_t)w20;
    c->x[2] = (uint64_t)w22;
    t19_call(c, 0x0116e6d0ull, 0x01157b6cull);
    uint64_t x21 = c->x[0];
    if (x21 == 0ull) {
        c->x[0] = m_ld64(m, g_d90);
        c->x[1] = (uint64_t)w20;
        t19_call(c, 0x01855fa0ull, 0x01157bfcull);
        uint32_t ret = (uint32_t)c->x[0];
        c->sp = saved_sp;
        return ret;
    }

    c->x[0] = (uint64_t)(sp_va + 0x18u);
    t19_call(c, 0x01880680ull, 0x01157b7cull);
    float ox = m_ldf32(m, sp_va + 0x18u);
    float oy = m_ldf32(m, sp_va + 0x1cu);
    float oz = m_ldf32(m, sp_va + 0x20u);
    float dx = m_ldf32(m, pos_va + 0x0u) - ox;
    float dy = m_ldf32(m, pos_va + 0x4u) - oy;
    float dz = m_ldf32(m, pos_va + 0x8u) - oz;
    m_stf32(m, sp_va + 0x08u, dx);
    m_stf32(m, sp_va + 0x0cu, dy);
    m_stf32(m, sp_va + 0x10u, dz);

    if (w22 <= 1u) {
        t19_call(c, 0x01881e50ull, 0x01157bacull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m,  sp_va + 0x10u, f32_to_u32(dx) ^ 0x80000000u);
            m_stf32(m, sp_va + 0x08u, dz);
        }
    }

    c->x[0] = x21;
    c->x[1] = (uint64_t)(sp_va + 0x08u);
    t19_call(c, 0x0118adf0ull, 0x01157bc8ull);
    uint32_t ret = (uint32_t)c->x[0];
    c->sp = saved_sp;
    return ret;
}

// 20. 0x01157ab0: FieldGroundManager::getIndoorFloorAttr (W2.2)
ACNH_HOT void hle_game_01157ab0(Cpu *c) {
    c->x[0] = (uint64_t)t19_helper_01157ab0(c, (uint32_t)c->x[1]);
}

// Core helper for 0x011578a0 (131 insns, W2.2): indoor rug/furniture ground-attribute lookup
static uint32_t t19_helper_011578a0(Cpu *c, uint32_t pos_va) {
    uint8_t *m = c->mem;
    if (__builtin_expect(t19_helper_01880740(c) == 0u, 1)) return 7u;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xd0ull);
    c->sp = (uint64_t)sp_va;

    // x29 = sp + 0xc0:
    //   x29-0x18 = sp+0xa8, x29-0x30 = sp+0x90, x29-0x40 = sp+0x80, x29-0x58 = sp+0x68
    c->x[0] = (uint64_t)(sp_va + 0xa8u);
    t19_call(c, 0x01f58890ull, 0x011578c8ull);

    // Inline 0x0152b280(sp+0x90, pos_va) and 0x0152b260(sp+0x80)
    uint64_t vt_upos = m_ld64(m, 0x042e4368u) + 0x10ull;
    int32_t  gx, gz;
    t19_pos_to_grid(m, pos_va, &gx, &gz);
    m_st64(m, sp_va + 0x90u, vt_upos);
    m_st32(m, sp_va + 0x98u, (uint32_t)gx);
    m_st32(m, sp_va + 0x9cu, (uint32_t)gz);
    m_st64(m, sp_va + 0x80u, vt_upos);
    m_st64(m, sp_va + 0x88u, 0ull);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t19_call(c, 0x01a13760ull, 0x011578e4ull);

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    c->x[1] = 6ull;
    c->x[2] = (uint64_t)(sp_va + 0x90u);
    c->x[3] = (uint64_t)(sp_va + 0x80u);
    t19_call_01a14d00(c, 0x011578f8ull);

    c->x[1] = c->x[0];
    c->x[0] = (uint64_t)(sp_va + 0xa8u);
    t19_call(c, 0x01f589e0ull, 0x01157904ull);

    uint32_t res = 7u;
    int32_t  w8  = (int32_t)(int16_t)m_ld16(m, sp_va + 0xa8u);
    if ((uint32_t)(w8 + 2) != 0u) {
        c->x[0] = (uint64_t)(sp_va + 0xa8u);
        t19_call(c, 0x01f58d00ull, 0x01157918ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)(sp_va + 0x50u);
            c->x[1] = (uint64_t)(sp_va + 0xa8u);
            t19_call(c, 0x01a9c290ull, 0x01157928ull);

            c->x[0] = (uint64_t)(sp_va + 0x50u);
            c->x[1] = 3ull;
            t19_call(c, 0x01a9cb60ull, 0x01157934ull);
            uint32_t is_rug = (uint32_t)(c->x[0] & 1ull);
            if (is_rug == 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x50u);
                c->x[1] = 4ull;
                t19_call(c, 0x01a9cb60ull, 0x01157944ull);
                is_rug = (uint32_t)(c->x[0] & 1ull);
            }
            if (is_rug != 0u) {
                c->x[0] = (uint64_t)(sp_va + 0x50u);
                t19_call(c, 0x01aab360ull, 0x01157950ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    c->x[0] = (uint64_t)(sp_va + 0x50u);
                    t19_call(c, 0x01ab3080ull, 0x01157a54ull);
                    res = (uint32_t)c->x[0];
                } else {
                    c->x[0] = (uint64_t)(sp_va + 0xa8u);
                    t19_call(c, 0x01f58a90ull, 0x0115795cull);
                    uint32_t w0 = (uint32_t)c->x[0];

                    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d07b8u));
                    c->x[1] = (uint64_t)w0;
                    t19_call(c, 0x0116e610ull, 0x01157970ull);
                    uint64_t x20 = c->x[0];
                    if (x20 == 0ull) {
                        c->x[0] = (uint64_t)(sp_va + 0x50u);
                        t19_call(c, 0x01ab3080ull, 0x01157a54ull);
                        res = (uint32_t)c->x[0];
                    } else {
                        c->x[0] = (uint64_t)(sp_va + 0x50u);
                        t19_call(c, 0x01aa99f0ull, 0x01157980ull);
                        uint32_t w21 = (uint32_t)c->x[0];

                        // Inline 0x0152ba70(sp+0x28)
                        uint64_t vt_rect = m_ld64(m, 0x042e4378u) + 0x10ull;
                        m_st64(m, sp_va + 0x28u, vt_rect);
                        m_st64(m, sp_va + 0x30u, vt_upos);
                        m_st64(m, sp_va + 0x38u, 0ull);
                        m_st64(m, sp_va + 0x40u, vt_upos);
                        m_st64(m, sp_va + 0x48u, 0ull);

                        c->x[0] = (uint64_t)(sp_va + 0x50u);
                        c->x[1] = (uint64_t)(sp_va + 0x28u);
                        t19_call(c, 0x01aafb60ull, 0x01157998ull);

                        // Inline 0x0152bb30(sp+0x28, a1, a2, a3, a4)
                        int32_t w9_a = (int32_t)m_ld32(m, sp_va + 0x38u);
                        int32_t w8_a = (int32_t)m_ld32(m, sp_va + 0x3cu);
                        int32_t w11  = (int32_t)m_ld32(m, sp_va + 0x88u); // x29 - 0x38
                        int32_t w10  = (int32_t)m_ld32(m, sp_va + 0x8cu);
                        int32_t a1   = (int32_t)((uint32_t)w11 + (uint32_t)w9_a);
                        int32_t a2   = (int32_t)((uint32_t)w10 + (uint32_t)w8_a);
                        int32_t w9_b = (int32_t)m_ld32(m, sp_va + 0x48u);
                        int32_t w8_b = (int32_t)m_ld32(m, sp_va + 0x4cu);
                        int32_t a3   = (int32_t)((uint32_t)w9_b + (uint32_t)w11);
                        int32_t a4   = (int32_t)((uint32_t)w8_b + (uint32_t)w10);
                        int32_t minx = (a1 < a3) ? a1 : a3;
                        int32_t maxx = (a1 < a3) ? a3 : a1;
                        int32_t minz = (a2 < a4) ? a2 : a4;
                        int32_t maxz = (a2 < a4) ? a4 : a2;
                        m_st32(m, sp_va + 0x38u, (uint32_t)minx);
                        m_st32(m, sp_va + 0x3cu, (uint32_t)minz);
                        m_st32(m, sp_va + 0x48u, (uint32_t)maxx);
                        m_st32(m, sp_va + 0x4cu, (uint32_t)maxz);

                        c->x[0] = (uint64_t)(sp_va + 0x28u);
                        c->x[1] = (uint64_t)(sp_va + 0x18u);
                        t19_call(c, 0x0152c5f0ull, 0x011579c8ull);

                        float ox = m_ldf32(m, sp_va + 0x18u);
                        float oy = m_ldf32(m, sp_va + 0x1cu);
                        float oz = m_ldf32(m, sp_va + 0x20u);
                        float dx = m_ldf32(m, pos_va + 0x0u) - ox;
                        float dy = m_ldf32(m, pos_va + 0x4u) - oy;
                        float dz = m_ldf32(m, pos_va + 0x8u) - oz;
                        m_stf32(m, sp_va + 0x08u, dx);
                        m_stf32(m, sp_va + 0x0cu, dy);
                        m_stf32(m, sp_va + 0x10u, dz);

                        if (w21 == 3u) {
                            m_stf32(m, sp_va + 0x08u, dz);
                            m_st32(m,  sp_va + 0x10u, f32_to_u32(dx) ^ 0x80000000u);
                        } else if (w21 == 2u) {
                            m_st32(m,  sp_va + 0x08u, f32_to_u32(dx) ^ 0x80000000u);
                            m_st32(m,  sp_va + 0x10u, f32_to_u32(dz) ^ 0x80000000u);
                        } else if (w21 == 1u) {
                            m_st32(m,  sp_va + 0x08u, f32_to_u32(dz) ^ 0x80000000u);
                            m_stf32(m, sp_va + 0x10u, dx);
                        }

                        c->x[0] = x20;
                        c->x[1] = (uint64_t)(sp_va + 0x08u);
                        t19_call(c, 0x0118adf0ull, 0x01157a84ull);
                        if ((uint32_t)c->x[0] == 0x1eu) {
                            c->x[0] = (uint64_t)(sp_va + 0x50u);
                            t19_call(c, 0x01ab3080ull, 0x01157a94ull);
                            res = (uint32_t)c->x[0];
                        } else {
                            res = 7u;
                        }
                        // 0x0152c0e0(sp+0x28) only resets stack vtable & calls no-op 0x0152b3e0
                    }
                }
            }
        }
    }

    c->x[0] = (uint64_t)(sp_va + 0x68u);
    t19_call(c, 0x01a13820ull, 0x01157a24ull);
    // 0x0152b3e0 (x2) are 1-insn `ret` no-ops
    c->sp = saved_sp;
    return res;
}

// 21. 0x011578a0: FieldGroundManager::getIndoorRugAttr (W2.2)
ACNH_HOT void hle_game_011578a0(Cpu *c) {
    c->x[0] = (uint64_t)t19_helper_011578a0(c, (uint32_t)c->x[1]);
}

// Inlined 0x0156d800 + 0x01565070 + 0x0154f3b0 + 0x015680b0 + 0x0156b100 (pure leaf)
ACNH_ALWAYS_INLINE uint32_t t19_helper_0156d800_is_special_tile(
    const uint8_t *m, int32_t gx, int32_t gz) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d1ba8u));
    uint32_t lay = m_ldp32(m, mgr + 0x1c0u);
    if (lay == 0u) return 0u;
    uint32_t tbl = m_ldp32(m, lay + 0xb0u);
    if (tbl == 0u) return 0u;

    int32_t hx = arm_floor_f32_i32((float)gx * 0.5f);
    int32_t hz = arm_floor_f32_i32((float)gz * 0.5f);

    uint32_t ux = (uint32_t)(hx - (int32_t)m_ld32(m, tbl + 0x28u));
    uint32_t uz = (uint32_t)(hz - (int32_t)m_ld32(m, tbl + 0x2cu));
    uint32_t w  = m_ld32(m, tbl + 0x18u);
    uint32_t h  = m_ld32(m, tbl + 0x1cu);
    uint32_t cell;
    if (w > ux && h > uz) {
        int32_t  idx = (int32_t)(w * uz + ux);
        uint32_t cap = m_ld32(m, tbl + 0x30u);
        uint32_t arr = m_ldp32(m, tbl + 0x38u);
        cell = (cap > (uint32_t)idx) ? (arr + (uint32_t)((int64_t)idx * 0x68LL)) : arr;
    } else {
        cell = 0x04460d30u;
    }
    return (m_ld8(m, cell + 0x1eu) != 0xffu) ? 1u : 0u;
}

// Inlined 0x0118b570 (28 insns): ground-attribute overlay lookup
ACNH_ALWAYS_INLINE uint32_t t19_helper_0118b570(Cpu *c, uint32_t pos_va) {
    if (__builtin_expect(t19_helper_01880740(c) == 0u, 1)) return 7u;
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull && m_ld8(m, mgr + 0xf60u) == 0u) {
        return t19_helper_01157ab0(c, pos_va);
    }
    return 7u;
}

// Inlined 0x0118b5e0 (40 insns): ground-attribute lookup
ACNH_ALWAYS_INLINE uint32_t t19_helper_0118b5e0(Cpu *c, uint32_t pos_va) {
    const uint8_t *m = c->mem;
    int32_t gx, gz;
    t19_pos_to_grid(m, pos_va, &gx, &gz);
    uint32_t w20 = (t19_helper_0156d800_is_special_tile(m, gx, gz) != 0u) ? 0x34u : 7u;

    if (__builtin_expect(t19_helper_01880740(c) != 0u, 0)) {
        uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
        uint32_t w8  = 7u;
        if (mgr != 0u && m_ld64(m, mgr + 0xa0u) != 0ull && m_ld8(m, mgr + 0xf60u) == 0u) {
            w8 = t19_helper_011578a0(c, pos_va);
        }
        if (w8 != 7u) w20 = w8;
    }
    return w20;
}

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
// ============================================================================
// Wave M M2.2/M2.3: 16-entry per-core/frame direct-mapped terrain query cache
// + single-base_col 0x011577a0 / 0x01157270 fusion (strictly 0-ULP bit-exact!)
// ============================================================================
#if defined(GAME_HOT_HLE_STANDALONE) && !defined(T19_FIELD_RW_TEST)
static volatile uint32_t s_t19_terrain_gen = 1u;
#endif

typedef struct {
    uint32_t gen;         // 0 = invalid; matches s_t19_terrain_gen
    uint32_t frame;       // matches acnh_perf_get_frame_count32()
    uint32_t mgr_va;
    uint32_t base_col_va;
    uint32_t x_bits;
    uint32_t z_bits;
    uint32_t base_h_bits;
    uint32_t base_attr;
    uint32_t full_h_bits;
    uint32_t full_attr;
    uint8_t  init_attr;   // 0 or 7 from 0x0118ba40
    uint8_t  flags;       // bit 0 = has_base, bit 1 = has_full
    uint16_t scene_id;    // Wave Q10-6: scene epoch guard for cross-frame stationary hits
} T19TerrainCacheEntry;

static T19TerrainCacheEntry s_t19_terrain_cache[4][16];

ACNH_ALWAYS_INLINE uint32_t t19_core_idx(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) && defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t19_terrain_slot(uint32_t mgr_va, uint32_t x_bits, uint32_t z_bits) {
    uint32_t h = (x_bits * 0x9e3779b1u) ^ (z_bits * 0x85ebca77u) ^ (mgr_va >> 6);
    return (h ^ (h >> 16)) & 15u;
}

ACNH_ALWAYS_INLINE int t19_writer_is_active(void) {
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
    return (s_field_rw.writer_active != 0u) ? 1 : 0;
#else
    return 0;
#endif
}

// Returns 1 iff FieldGroundManager's intrusive collider list contains ONLY base_col
// with vtable[+0x30] == 0x01172740 (which only reads pos.x and pos.z, never pos.y).
ACNH_ALWAYS_INLINE int t19_list_is_only_base_col(
    const uint8_t *m, uint32_t mgr_va, uint32_t base_col) {
    uint32_t sentinel = mgr_va + 0x48u;
    uint32_t head     = m_ldp32(m, mgr_va + 0x50u);
    if (__builtin_expect(head == sentinel, 0)) return 0;
    int32_t  off     = (int32_t)m_ld32(m, mgr_va + 0x5cu);
    uint32_t cur_obj = (uint32_t)((int32_t)head - off);
    if (__builtin_expect(cur_obj != base_col, 0)) return 0;
    uint32_t nxt = m_ldp32(m, head + 8u);
    if (__builtin_expect(nxt != sentinel, 0)) return 0;
    uint32_t vtbl = m_ldp32(m, cur_obj);
    return (m_ld64(m, vtbl + 0x30u) == 0x01172740ull) ? 1 : 0;
}

// Exact check matching 0x01172740 (t8.c:919-960): returns 1 iff overlay material != 7 at (px,pz).
// When 0, 0x01172740(base_col, pos, tmp_attr, x3=1) and x3=0 return bit-identical (h, attr)!
ACNH_ALWAYS_INLINE int t19_base_col_has_overlay_at(
    const uint8_t *m, uint32_t base_col, float px, float pz) {
    uint32_t ov_p = m_ldp32(m, base_col + 0x58u);
    if (ov_p == 0u) return 0;
    uint32_t gw = m_ld32(m, base_col + 0x30u);
    uint32_t gh = m_ld32(m, base_col + 0x34u);
    int32_t  gx = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(px) / 5.0f) -
                            ((px < 0.0f) ? 1u : 0u));
    int32_t  gz = (int32_t)((uint32_t)arm_fcvtzs_f32((float)arm_fcvtzs_f32(pz) / 5.0f) -
                            ((pz < 0.0f) ? 1u : 0u));
    if (gx < 0 || gz < 0 || gw <= (uint32_t)gx || gh <= (uint32_t)gz) return 0;
    uint32_t idx = (uint32_t)gx + gw * (uint32_t)gz;
    if (m_ld32(m, base_col + 0x50u) <= idx) return 0;
    float dx = px - ((float)gx * 5.0f);
    float dz = pz - ((float)gz * 5.0f);
    float cell_sz = m_ldf32(m, base_col + 0x20u);
    float s1 = (dx + dz) - cell_sz;
    float s2 = dz - dx;
    uint32_t quad = ((!(s2 < 0.0f)) ? 1u : 0u) | ((!(s1 < 0.0f)) ? 2u : 0u);
    static const uint8_t q_mat_off[4] = { 0x30u, 0x31u, 0x33u, 0x32u };
    uint32_t ov_cell = (uint32_t)((int64_t)ov_p + (int64_t)(int32_t)idx * 0x34LL);
    return (m_ld8(m, ov_cell + q_mat_off[quad]) != 7u) ? 1 : 0;
}
#endif

// Core helper for 0x011577a0: FieldGroundManager::getBaseHeightAndAttr(mgr, pos, out_attr)
static float t19_helper_011577a0(Cpu *c, uint32_t mgr_va, uint32_t pos_va, uint32_t out_attr_va) {
    uint8_t *m = c->mem;
    uint32_t base_col = m_ldp32(m, mgr_va + 0x78u);
    if (__builtin_expect(base_col == 0u, 0)) {
        float h = m_ldf32(m, 0x039d5cd4u); // -500.0f
        if (out_attr_va != 0u) {
            uint32_t def_attr = (t19_helper_0118ba40(m) != 0u) ? 0u : 7u;
            m_st32(m, out_attr_va, def_attr);
        }
        return h;
    }

    uint32_t init_attr = (t19_helper_0118ba40(m) != 0u) ? 0u : 7u;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    int      outdoors = (t19_helper_01880740(c) == 0u) ? 1 : 0;
    uint32_t x_bits   = m_ld32(m, pos_va + 0u);
    uint32_t z_bits   = m_ld32(m, pos_va + 8u);
    uint32_t gen      = 0u;
    uint32_t frame    = 0u;
    uint16_t scene_id = 0xffffu;
    T19TerrainCacheEntry *ce = NULL;
    if (__builtin_expect(outdoors != 0 && !t19_writer_is_active(), 1)) {
        gen   = s_t19_terrain_gen;
        frame = acnh_perf_get_frame_count32();
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t sc_slot = m_ldp32(m, 0x042d7b20u);
        scene_id = (sc_slot != 0u) ? m_ld16(m, sc_slot) : 0xffffu;
        const int frame_ok = 1;
#else
        const int frame_ok = 0;
#endif
        ce    = &s_t19_terrain_cache[t19_core_idx()][t19_terrain_slot(mgr_va, x_bits, z_bits)];
        if (ce->gen == gen &&
            (frame_ok ? ((uint32_t)(frame - ce->frame) <= 15u && ce->scene_id == scene_id)
                      : (ce->frame == frame)) &&
            ce->mgr_va == mgr_va && ce->base_col_va == base_col &&
            ce->x_bits == x_bits && ce->z_bits == z_bits &&
            ce->init_attr == (uint8_t)init_attr &&
            (ce->flags & 1u) != 0u) {
            uint32_t bh_bits = ce->base_h_bits;
            uint32_t ba      = ce->base_attr;
            __asm__ volatile("" ::: "memory");
            if (__builtin_expect(s_t19_terrain_gen == gen && !t19_writer_is_active(), 1)) {
                if (out_attr_va != 0u) {
                    m_st32(m, out_attr_va, ba);
                }
                return u32_to_f32(bh_bits);
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp = (uint64_t)sp_va;

    uint32_t tmp_attr_va = sp_va + 8u;
    m_st32(m, tmp_attr_va, init_attr);

    c->x[0] = (uint64_t)base_col;
    c->x[1] = (uint64_t)pos_va;
    c->x[2] = (uint64_t)tmp_attr_va;
    c->x[3] = 1ull;
    t19_call_01172740(c, 0x011577f4ull);
    float    h        = v_get_f32(c, 0u);
    uint32_t raw_attr = m_ld32(m, tmp_attr_va);

    if (out_attr_va != 0u) {
        m_st32(m, out_attr_va, raw_attr);
        uint32_t ov = t19_helper_0118b570(c, pos_va);
        if (ov != 7u) {
            m_st32(m, out_attr_va, ov);
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    if (__builtin_expect(ce != NULL && s_t19_terrain_gen == gen && !t19_writer_is_active(), 1)) {
        // Check if we can also fuse 0x01157270 (full) from this single 0x01172740 call!
        float px = u32_to_f32(x_bits);
        float pz = u32_to_f32(z_bits);
        int can_fuse = (t19_list_is_only_base_col(m, mgr_va, base_col) != 0 &&
                        t19_base_col_has_overlay_at(m, base_col, px, pz) == 0);
        uint8_t new_flags = 1u;
        uint32_t full_h_bits = ce->full_h_bits;
        uint32_t full_attr   = ce->full_attr;
        if (ce->gen == gen && ce->frame == frame &&
            ce->mgr_va == mgr_va && ce->base_col_va == base_col &&
            ce->x_bits == x_bits && ce->z_bits == z_bits &&
            ce->init_attr == (uint8_t)init_attr) {
            new_flags |= (uint8_t)(ce->flags & 2u);
        }
        if (can_fuse && (new_flags & 2u) == 0u) {
            float    fh = m_ldf32(m, 0x039d5cd4u); // -500.0f
            uint32_t fa = init_attr;
            if (fh < h) {
                fh = h;
                fa = raw_attr;
            }
            int32_t gx, gz;
            t19_pos_to_grid(m, pos_va, &gx, &gz);
            if (t19_helper_0156d800_is_special_tile(m, gx, gz) != 0u) {
                fa = 0x34u;
            }
            full_h_bits = f32_to_u32(fh);
            full_attr   = fa;
            new_flags  |= 2u;
        }
        ce->gen = 0u;
        __asm__ volatile("" ::: "memory");
        ce->frame       = frame;
        ce->mgr_va      = mgr_va;
        ce->base_col_va = base_col;
        ce->x_bits      = x_bits;
        ce->z_bits      = z_bits;
        ce->init_attr   = (uint8_t)init_attr;
        ce->scene_id    = scene_id;
        ce->base_h_bits = f32_to_u32(h);
        ce->base_attr   = raw_attr;
        ce->full_h_bits = full_h_bits;
        ce->full_attr   = full_attr;
        ce->flags       = new_flags;
        __asm__ volatile("" ::: "memory");
        ce->gen         = gen;
    }
#endif

    c->sp = saved_sp;
    return h;
}

// 11. 0x011577a0: FieldGroundManager::getBaseHeightAndAttr (47 insns, 0.5% PC)
ACNH_HOT void hle_game_011577a0(Cpu *c) {
    float h = t19_helper_011577a0(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
    v_set_f32_zero_hi(c, 0u, h);
}

// Core helper for 0x01157270: FieldGroundManager::getHeightAndAttr(mgr, pos, out_attr)
static float t19_helper_01157270(Cpu *c, uint32_t mgr_va, uint32_t pos_va, uint32_t out_attr_va) {
    uint8_t *m = c->mem;

    uint32_t init_attr = (t19_helper_0118ba40(m) != 0u) ? 0u : 7u;

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    int      outdoors  = (t19_helper_01880740(c) == 0u) ? 1 : 0;
    uint32_t base_col  = m_ldp32(m, mgr_va + 0x78u);
    uint32_t x_bits    = m_ld32(m, pos_va + 0u);
    uint32_t z_bits    = m_ld32(m, pos_va + 8u);
    uint32_t gen       = 0u;
    uint32_t frame     = 0u;
    uint16_t scene_id  = 0xffffu;
    int      only_base = 0;
    T19TerrainCacheEntry *ce = NULL;
    if (__builtin_expect(outdoors != 0 && base_col != 0u && !t19_writer_is_active(), 1)) {
        gen       = s_t19_terrain_gen;
        frame     = acnh_perf_get_frame_count32();
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t sc_slot = m_ldp32(m, 0x042d7b20u);
        scene_id = (sc_slot != 0u) ? m_ld16(m, sc_slot) : 0xffffu;
        const int frame_ok = 1;
#else
        const int frame_ok = 0;
#endif
        only_base = t19_list_is_only_base_col(m, mgr_va, base_col);
        if (__builtin_expect(only_base != 0, 1)) {
            ce = &s_t19_terrain_cache[t19_core_idx()][t19_terrain_slot(mgr_va, x_bits, z_bits)];
            if (ce->gen == gen &&
                (frame_ok ? ((uint32_t)(frame - ce->frame) <= 15u && ce->scene_id == scene_id)
                          : (ce->frame == frame)) &&
                ce->mgr_va == mgr_va && ce->base_col_va == base_col &&
                ce->x_bits == x_bits && ce->z_bits == z_bits &&
                ce->init_attr == (uint8_t)init_attr &&
                (ce->flags & 2u) != 0u) {
                uint32_t fh_bits = ce->full_h_bits;
                uint32_t fa      = ce->full_attr;
                __asm__ volatile("" ::: "memory");
                if (__builtin_expect(s_t19_terrain_gen == gen && !t19_writer_is_active(), 1)) {
                    if (out_attr_va != 0u) {
                        m_st32(m, out_attr_va, fa);
                    }
                    return u32_to_f32(fh_bits);
                }
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp_va;

    uint32_t tmp_attr_va = sp_va + 8u;
    m_st32(m, tmp_attr_va, init_attr);
    if (out_attr_va != 0u) {
        m_st32(m, out_attr_va, init_attr);
    }

    // Lock CriticalSection at mgr + 8 (Wave 27C: lock-free per-thread shared reader!)
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
    int rw_mode = t19_field_rw_read_lock(c, mgr_va + 8u);
#else
    c->x[0] = (uint64_t)(mgr_va + 8u);
    t19_call_cs_lock(c, 0x011572c4ull);
#endif

    float    best_h     = m_ldf32(m, 0x039d5cd4u); // -500.0f
    uint32_t saved_attr = init_attr;
    float    single_raw_h = 0.0f;
    uint32_t single_raw_a = init_attr;
    uint32_t sentinel = mgr_va + 0x48u;
    uint32_t head     = m_ldp32(m, mgr_va + 0x50u);
    if (__builtin_expect(head != sentinel, 1)) {
        int32_t  off     = (int32_t)m_ld32(m, mgr_va + 0x5cu);
        uint32_t end_obj = (uint32_t)((int32_t)sentinel - off);
        uint32_t cur_obj = (uint32_t)((int32_t)head - off);

        if (out_attr_va != 0u) {
            do {
                uint32_t vtbl = m_ldp32(m, cur_obj);
                uint64_t fn   = m_ld64(m, vtbl + 0x30u);
                c->x[0] = (uint64_t)cur_obj;
                c->x[1] = (uint64_t)pos_va;
                c->x[2] = (uint64_t)tmp_attr_va;
                c->x[3] = 0ull;
                if (__builtin_expect(fn == 0x01172740ull, 1)) {
                    t19_call_01172740(c, 0x0115730cull);
                } else {
                    t19_call(c, fn, 0x0115730cull);
                }
                float    h = v_get_f32(c, 0u);
                uint32_t a = m_ld32(m, tmp_attr_va);
                single_raw_h = h;
                single_raw_a = a;
                if (best_h < h) {
                    best_h     = h;
                    saved_attr = a;
                    m_st32(m, out_attr_va, a);
                }
                uint32_t nxt = m_ldp32(m, (uint32_t)((int32_t)cur_obj + off) + 8u);
                cur_obj = (uint32_t)((int32_t)nxt - off);
            } while (cur_obj != end_obj);
        } else {
            do {
                uint32_t vtbl = m_ldp32(m, cur_obj);
                uint64_t fn   = m_ld64(m, vtbl + 0x30u);
                c->x[0] = (uint64_t)cur_obj;
                c->x[1] = (uint64_t)pos_va;
                c->x[2] = (uint64_t)tmp_attr_va;
                c->x[3] = 0ull;
                if (__builtin_expect(fn == 0x01172740ull, 1)) {
                    t19_call_01172740(c, 0x01157354ull);
                } else {
                    t19_call(c, fn, 0x01157354ull);
                }
                float    h = v_get_f32(c, 0u);
                uint32_t a = m_ld32(m, tmp_attr_va);
                single_raw_h = h;
                single_raw_a = a;
                if (best_h < h) {
                    best_h     = h;
                    saved_attr = a;
                }
                uint32_t nxt = m_ldp32(m, (uint32_t)((int32_t)cur_obj + off) + 8u);
                cur_obj = (uint32_t)((int32_t)nxt - off);
            } while (cur_obj != end_obj);
        }
    }

    // Unlock CriticalSection at mgr + 8
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(T19_FIELD_RW_TEST)
    t19_field_rw_read_unlock(c, mgr_va + 8u, rw_mode);
#else
    c->x[0] = (uint64_t)(mgr_va + 8u);
    t19_call_cs_unlock(c, 0x01157380ull);
#endif

    if (out_attr_va != 0u) {
        uint32_t a1 = t19_helper_0118b570(c, pos_va);
        if (a1 != 7u) {
            saved_attr = a1;
            m_st32(m, out_attr_va, a1);
        }
        uint32_t a2 = t19_helper_0118b5e0(c, pos_va);
        if (a2 != 7u) {
            saved_attr = a2;
            m_st32(m, out_attr_va, a2);
        }
    }

#if !defined(GAME_HOT_HLE_STANDALONE) || defined(WAVE_M_TEST_OPT)
    if (__builtin_expect(ce != NULL && only_base != 0 &&
                         s_t19_terrain_gen == gen && !t19_writer_is_active(), 1)) {
        // Always compute exact full_attr for the cache even when out_attr_va == 0
        uint32_t full_a = saved_attr;
        if (out_attr_va == 0u) {
            int32_t gx, gz;
            t19_pos_to_grid(m, pos_va, &gx, &gz);
            if (t19_helper_0156d800_is_special_tile(m, gx, gz) != 0u) {
                full_a = 0x34u;
            }
        }
        uint8_t  new_flags   = 2u;
        uint32_t base_h_bits = ce->base_h_bits;
        uint32_t base_attr   = ce->base_attr;
        if (ce->gen == gen && ce->frame == frame &&
            ce->mgr_va == mgr_va && ce->base_col_va == base_col &&
            ce->x_bits == x_bits && ce->z_bits == z_bits &&
            ce->init_attr == (uint8_t)init_attr) {
            new_flags |= (uint8_t)(ce->flags & 1u);
        }
        if ((new_flags & 1u) == 0u &&
            t19_base_col_has_overlay_at(m, base_col, u32_to_f32(x_bits), u32_to_f32(z_bits)) == 0) {
            base_h_bits = f32_to_u32(single_raw_h);
            base_attr   = single_raw_a;
            new_flags  |= 1u;
        }
        ce->gen = 0u;
        __asm__ volatile("" ::: "memory");
        ce->frame       = frame;
        ce->mgr_va      = mgr_va;
        ce->base_col_va = base_col;
        ce->x_bits      = x_bits;
        ce->z_bits      = z_bits;
        ce->init_attr   = (uint8_t)init_attr;
        ce->scene_id    = scene_id;
        ce->base_h_bits = base_h_bits;
        ce->base_attr   = base_attr;
        ce->full_h_bits = f32_to_u32(best_h);
        ce->full_attr   = full_a;
        ce->flags       = new_flags;
        __asm__ volatile("" ::: "memory");
        ce->gen         = gen;
    }
#else
    (void)saved_attr;
    (void)single_raw_h;
    (void)single_raw_a;
#endif

    c->sp = saved_sp;
    return best_h;
}

// 12. 0x01157270: FieldGroundManager::getHeightAndAttr (92 insns, 1.10-2.0% self + 3.4-8.1% wait)
ACNH_HOT void hle_game_01157270(Cpu *c) {
    float h = t19_helper_01157270(c, (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
    v_set_f32_zero_hi(c, 0u, h);
}

// Inlined 0x0171cfa0 (20 insns, pure leaf): get water/sea controller
ACNH_ALWAYS_INLINE uint32_t t19_helper_0171cfa0(const uint8_t *m) {
    uint32_t fld = m_ldp32(m, m_ldp32(m, 0x042d0780u));
    if (fld == 0u) return 0u;
    uint32_t sub = m_ldp32(m, fld + 0x50u);
    if (sub == 0u) return 0u;
    // sp[0xc] = 0 -> index 0 (< 2) -> (sub + 0x38) + 0 * 0x348 -> *(sub + 0x38 + 0xe0)
    return m_ldp32(m, sub + 0x118u);
}

// Inlined 0x0171d560 (14 insns): water surface Y
ACNH_ALWAYS_INLINE float t19_helper_0171d560(Cpu *c, uint32_t water_ctrl) {
    const uint8_t *m = c->mem;
    uint32_t p = m_ldp32(m, water_ctrl + 0x280u);
    if (p == 0u) return 0.0f;
    uint32_t q = m_ldp32(m, p + 8u);
    if (q == 0u) return 0.0f;
    return t19_param_get_f32(c, q + 0x428u, 0x0171d58cull);
}

// Inlined 0x01186960 -> 0x0118ef20 -> 0x0118f070 fast path (10-insn hot path, fallback on cold)
ACNH_ALWAYS_INLINE uint32_t t19_helper_01186960(Cpu *c, uint32_t attr, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d3d88u));
    uint32_t tbl = mgr + 8u;
    int32_t  cnt = (int32_t)m_ld32(m, tbl + 0x1c0u);
    if (__builtin_expect(cnt >= 1, 1)) {
        if ((uint32_t)cnt <= attr) {
            return 0u;
        }
        uint32_t cap = m_ld32(m, tbl + 0x1b0u);
        uint32_t arr = m_ldp32(m, tbl + 0x1b8u);
        int64_t  idx = (cap > attr) ? (int64_t)(int32_t)attr : 0LL;
        uint32_t row = m_ldp32(m, arr + (uint32_t)(idx << 3));
        if (row == 0u || m_ld32(m, row) == 0u) {
            return 0u;
        }
        uint32_t flg_va   = m_ldp32(m, 0x042d7210u);
        uint32_t cache_va = m_ldp32(m, 0x042d7220u);
        if (__builtin_expect(m_ld8(m, flg_va) != 0u, 1)) {
            int32_t off = (int32_t)m_ld32(m, cache_va + 0x10u);
            if (__builtin_expect(off >= 0, 1)) {
                uint32_t p = (uint32_t)((int64_t)row + (int64_t)off);
                return (p != 0u && m_ld8(m, p) != 0u) ? 1u : 0u;
            }
            if (off != -1) {
                return 0u;
            }
        }
    }
    // Cold fallback: uninitialized table/column cache
    c->x[0] = (uint64_t)mgr;
    c->x[1] = (uint64_t)attr;
    t19_call(c, 0x0118ef20ull, ret_lr);
    return (uint32_t)c->x[0];
}

// Inlined 0x01186cb0 -> 0x011636f0 -> 0x01182cc0 (pure leaf: check tile bit 3 in PBC flags)
ACNH_ALWAYS_INLINE uint32_t t19_helper_01186cb0_grid(const uint8_t *m, int32_t gx, int32_t gz) {
    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    if (mgr == 0u || m_ld64(m, mgr + 0xa0u) == 0ull) return 0u;
    uint32_t pbc = m_ldp32(m, mgr + 0x28u + 0x78u); // mgr + 0xa0
    if (gx < 0 || gz < 0) return 0u;
    uint32_t w = m_ld32(m, pbc + 0x30u);
    if (w <= (uint32_t)gx) return 0u;
    uint32_t h = m_ld32(m, pbc + 0x34u);
    if (h <= (uint32_t)gz) return 0u;
    uint32_t idx = w * (uint32_t)gz + (uint32_t)gx;
    if (m_ld32(m, pbc + 0x60u) <= idx) return 0u;
    uint32_t arr = m_ldp32(m, pbc + 0x68u);
    uint32_t p   = (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 2));
    if (p == 0u) return 0u;
    return ((m_ld32(m, p) & (1u << 3)) != 0u) ? 1u : 0u;
}

// Inlined 0x01fe8ab0(val) (pure 18-insn leaf): scene flag test
ACNH_ALWAYS_INLINE uint32_t t19_helper_01fe8ab0(const uint8_t *m, uint32_t flag_idx) {
    int32_t scene = (int32_t)(int16_t)m_ld16(m, m_ldp32(m, 0x042d7b20u));
    if (scene == -1) return 0u;
    if (flag_idx > 0x18u) return 0u;
    uint32_t tbl = m_ldp32(m, 0x042ffd10u);
    uint32_t ent = (((uint32_t)scene & 0xffffu) < 0xb4u)
                 ? (uint32_t)((int64_t)tbl + ((int64_t)scene << 2))
                 : tbl;
    int32_t  word_off = ((int32_t)flag_idx >> 5);
    uint32_t bits     = m_ld32(m, (uint32_t)((int64_t)ent + ((int64_t)word_off << 2)));
    return ((bits & (1u << (flag_idx & 31u))) != 0u) ? 1u : 0u;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q10-6: Lock-free per-core 16-entry cross-frame stationary ground/water height cache for
// 0x017bccf0 (calcGroundAndWaterHeight — called from PlayerBase::calcPhase1 -> 0x017bde90 and
// 220+ actor/camera grounding queries). Caches exact bitwise (x,y,z,flag,offset_y,scene,gen,wctrl)
// up to 15 consecutive stationary frames on dry land (max_age=0 same-frame-only for water/swimming!),
// with instant invalidation on ANY 1-ULP position change, terrain write (s_t19_terrain_gen), scene
// transition, water-controller change, or extra collider insertion. ZERO __thread, ZERO atomics!
typedef struct {
    uint32_t gen;
    uint32_t frame;
    uint32_t gmgr_va;
    uint32_t base_col_va;
    uint32_t x_bits;
    uint32_t y_bits;
    uint32_t z_bits;
    uint32_t off_y_bits;
    uint32_t param_id;
    uint32_t wctrl_va;
    uint32_t wctrl_p;
    uint32_t res_h_bits;
    uint32_t out_attr;
    uint16_t scene_id;
    uint8_t  flag_bits; // bit0=(flag&1), bit1=(init_attr!=0), bit2=(fe8ab0!=0), bit3=early_return
    uint8_t  max_age;   // 15 for stationary dry-land, 0 (same-frame only) for water/swimming
} T19GroundWaterCacheEntry;

static T19GroundWaterCacheEntry s_t19_gw_cache[4][16];

ACNH_ALWAYS_INLINE uint32_t t19_gw_slot(uint32_t gmgr, uint32_t xb, uint32_t yb, uint32_t zb, uint32_t fbit) {
    uint32_t h = (xb * 0x9e3779b1u) ^ (zb * 0x85ebca77u) ^ (yb * 0xc2b2ae35u) ^ (gmgr >> 6) ^ fbit;
    return (h ^ (h >> 16)) & 15u;
}
#endif

// 13. 0x017bccf0: calcGroundAndWaterHeight(pos, out_attr, flag, offset_y)
//     (114 insns, 0.99-1.4% self, main_p2 COLD, 223 callers)
ACNH_HOT void hle_game_017bccf0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t pos_va      = (uint32_t)c->x[0];
    uint32_t out_attr_va = (uint32_t)c->x[1];
    uint32_t flag        = (uint32_t)c->x[2];
    float    offset_y    = v_get_f32(c, 0u);

#ifndef GAME_HOT_HLE_STANDALONE
    T19GroundWaterCacheEntry *gw_ce    = NULL;
    uint32_t gw_gen      = 0u;
    uint32_t gw_frame    = 0u;
    uint32_t gw_gmgr     = 0u;
    uint32_t gw_base_col = 0u;
    uint32_t gw_xb       = 0u;
    uint32_t gw_yb       = 0u;
    uint32_t gw_zb       = 0u;
    uint32_t gw_oyb      = f32_to_u32(offset_y);
    uint32_t gw_pid      = 0u;
    uint32_t gw_wctrl    = 0u;
    uint32_t gw_wctrl_p  = 0u;
    uint16_t gw_scene    = 0xffffu;
    uint8_t  gw_fbits    = 0u;
    if (__builtin_expect(t19_helper_01880740(c) == 0u && !t19_writer_is_active(), 1)) {
        uint32_t gslot = m_ldp32(m, 0x042d0de8u);
        gw_gmgr = (gslot != 0u) ? m_ldp32(m, gslot) : 0u;
        gw_base_col = (gw_gmgr != 0u) ? m_ldp32(m, gw_gmgr + 0xa0u) : 0u;
        if (__builtin_expect(gw_base_col != 0u &&
                             t19_list_is_only_base_col(m, gw_gmgr + 0x28u, gw_base_col) != 0, 1)) {
            gw_gen   = s_t19_terrain_gen;
            gw_frame = acnh_perf_get_frame_count32();
            gw_xb    = m_ld32(m, pos_va + 0u);
            gw_yb    = m_ld32(m, pos_va + 4u);
            gw_zb    = m_ld32(m, pos_va + 8u);
            uint32_t sc_slot = m_ldp32(m, 0x042d7b20u);
            gw_scene = (sc_slot != 0u) ? m_ld16(m, sc_slot) : 0xffffu;
            uint32_t id_slot = m_ldp32(m, 0x042d8b28u);
            gw_pid   = (id_slot != 0u) ? m_ld32(m, id_slot) : 0u;
            uint32_t fe8 = t19_helper_01fe8ab0(m, 1u) & 1u;
            gw_wctrl   = (fe8 != 0u) ? t19_helper_0171cfa0(m) : 0u;
            gw_wctrl_p = (gw_wctrl != 0u) ? m_ldp32(m, gw_wctrl + 0x280u) : 0u;
            uint32_t init_a = (t19_helper_0118ba40(m) != 0u) ? 0u : 7u;
            gw_fbits = (uint8_t)((flag & 1u) | ((init_a != 0u) ? 2u : 0u) | (fe8 ? 4u : 0u));
            gw_ce = &s_t19_gw_cache[t19_core_idx()][t19_gw_slot(gw_gmgr, gw_xb, gw_yb, gw_zb, flag & 1u)];
            if (gw_ce->gen == gw_gen &&
                (uint32_t)(gw_frame - gw_ce->frame) <= (uint32_t)gw_ce->max_age &&
                gw_ce->gmgr_va == gw_gmgr &&
                gw_ce->base_col_va == gw_base_col &&
                gw_ce->x_bits == gw_xb &&
                gw_ce->y_bits == gw_yb &&
                gw_ce->z_bits == gw_zb &&
                gw_ce->off_y_bits == gw_oyb &&
                gw_ce->param_id == gw_pid &&
                gw_ce->wctrl_va == gw_wctrl &&
                gw_ce->wctrl_p == gw_wctrl_p &&
                gw_ce->scene_id == gw_scene &&
                (gw_ce->flag_bits & 7u) == gw_fbits) {
                uint32_t rh_bits = gw_ce->res_h_bits;
                uint32_t oa      = gw_ce->out_attr;
                uint32_t er      = (uint32_t)((gw_ce->flag_bits >> 3) & 1u);
                __asm__ volatile("" ::: "memory");
                if (__builtin_expect(s_t19_terrain_gen == gw_gen && !t19_writer_is_active(), 1)) {
                    if (er == 0u && out_attr_va != 0u) {
                        m_st32(m, out_attr_va, oa);
                    }
                    v_set_f32_zero_hi(c, 0u, u32_to_f32(rh_bits));
                    return;
                }
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x70ull);
    c->sp = (uint64_t)sp_va;

    uint32_t attr_base_va = sp_va + 0x18u;
    uint32_t attr_full_va = sp_va + 0x10u;
    m_st32(m, attr_base_va, 0u);
    m_st32(m, attr_full_va, 0u);

    uint32_t gmgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    float s9  = t19_helper_011577a0(c, gmgr + 0x28u, pos_va, attr_base_va);
    gmgr      = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    float s10 = t19_helper_01157270(c, gmgr + 0x28u, pos_va, attr_full_va);

    // ParamHolder->param_0x330 (water depth threshold?)
    uint32_t id = m_ld32(m, m_ldp32(m, 0x042d8b28u));
    uint32_t ph = (uint32_t)t19_helper_01e70ea0(c, id);
    float s11   = t19_param_get_f32(c, ph + 0x330u, 0x017bcd78ull);

    uint32_t attr_full = m_ld32(m, attr_full_va);
    int early_return = 0;
    int hit_water    = 0;

    if (attr_full == 8u) {
        hit_water = 1;
        if ((t19_helper_01186960(c, m_ld32(m, attr_base_va), 0x017bcd90ull) & 1u) != 0u &&
            (t19_helper_01186960(c, m_ld32(m, attr_full_va), 0x017bcd9cull) & 1u) == 0u) {
            s9 = (s10 > s11) ? s11 : s10;
            m_st32(m, attr_base_va, m_ld32(m, attr_full_va));
        }
    } else if ((flag & 1u) != 0u &&
               (t19_helper_01186960(c, m_ld32(m, attr_base_va), 0x017bcdc4ull) & 1u) != 0u &&
               m_ld32(m, attr_base_va) == m_ld32(m, attr_full_va)) {
        s9 = s10 + 12.0f;
        early_return = 1;
        hit_water    = 1;
    } else {
        int32_t gx, gz;
        t19_pos_to_grid(m, pos_va, &gx, &gz);
        if (t19_helper_01186cb0_grid(m, gx, gz) == 0u) {
            uint32_t is_wb = t19_helper_01186960(c, m_ld32(m, attr_base_va), 0x017bce04ull) & 1u;
            if (is_wb != 0u) {
                hit_water = 1;
                if ((t19_helper_01186960(c, m_ld32(m, attr_full_va), 0x017bce10ull) & 1u) == 0u) {
                    s10 = (s10 > s11) ? s11 : s10;
                }
            }
        }
        m_st32(m, attr_base_va, m_ld32(m, attr_full_va));
        s9 = s10;
    }

    uint32_t final_attr = m_ld32(m, attr_base_va);
    if (!early_return) {
        if (out_attr_va != 0u) {
            m_st32(m, out_attr_va, final_attr);
        }
        if ((t19_helper_01fe8ab0(m, 1u) & 1u) != 0u) {
            uint32_t wctrl = t19_helper_0171cfa0(m);
            float floor_y;
            if (wctrl != 0u) {
                float wy   = t19_helper_0171d560(c, wctrl);
                uint32_t id2 = m_ld32(m, m_ldp32(m, 0x042d8b28u));
                uint32_t ph2 = (uint32_t)t19_helper_01e70ea0(c, id2);
                float off_y  = t19_param_get_f32(c, ph2 + 0x13e0u, 0x017bce7cull);
                floor_y      = wy + off_y;
            } else {
                floor_y = -20.0f;
            }
            if (s9 <= floor_y + 0.05f) {
                hit_water = 1;
            }
            float clamped = (s9 < floor_y) ? floor_y : s9;
            s9 = clamped + offset_y;
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(gw_ce != NULL && s_t19_terrain_gen == gw_gen && !t19_writer_is_active(), 1)) {
        gw_ce->gen = 0u;
        __asm__ volatile("" ::: "memory");
        gw_ce->frame       = gw_frame;
        gw_ce->gmgr_va     = gw_gmgr;
        gw_ce->base_col_va = gw_base_col;
        gw_ce->x_bits      = gw_xb;
        gw_ce->y_bits      = gw_yb;
        gw_ce->z_bits      = gw_zb;
        gw_ce->off_y_bits  = gw_oyb;
        gw_ce->param_id    = gw_pid;
        gw_ce->wctrl_va    = gw_wctrl;
        gw_ce->wctrl_p     = gw_wctrl_p;
        gw_ce->res_h_bits  = f32_to_u32(s9);
        gw_ce->out_attr    = final_attr;
        gw_ce->scene_id    = gw_scene;
        gw_ce->flag_bits   = (uint8_t)(gw_fbits | (early_return ? 8u : 0u));
        gw_ce->max_age     = hit_water ? 0u : 15u;
        __asm__ volatile("" ::: "memory");
        gw_ce->gen         = gw_gen;
    }
#else
    (void)hit_water;
#endif

    c->sp = saved_sp;
    v_set_f32_zero_hi(c, 0u, s9);
}

// ============================================================================
// Cluster D — Top [p1prof] Serial Phase-1 Components (NO_DIRECT_CALL)
// ============================================================================

// Devirtualize sead::Delegate::isBound + sead::Delegate::invoke bit-exactly
ACNH_ALWAYS_INLINE void t19_run_delegate(Cpu *c, uint32_t dlg_va,
                                         uint64_t lr_isbound, uint64_t lr_invoke) {
    const uint8_t *m = c->mem;
    uint32_t vtbl = m_ldp32(m, dlg_va);
    uint64_t fn_is_bound = m_ld64(m, vtbl + 0x10u);
    uint32_t bound;
    if (__builtin_expect(fn_is_bound == 0x010219e0ull, 1)) {
        // Unbound Delegate::isBound -> return 0
        return;
    } else if (fn_is_bound == 0x0100a7c0ull) {
        // Bound sead::Delegate::isBound -> return 1
        bound = 1u;
    } else {
        c->x[0] = (uint64_t)dlg_va;
        t19_call(c, fn_is_bound, lr_isbound);
        bound = (uint32_t)c->x[0] & 1u;
    }
    if (bound == 0u) return;

    vtbl = m_ldp32(m, dlg_va);
    uint64_t fn_invoke = m_ld64(m, vtbl);
    if (__builtin_expect(fn_invoke == 0x01032490ull, 1)) {
        // Devirtualize 0x01032490 (sead::Delegate::invoke) bit-exactly
        uint64_t obj = m_ld64(m, dlg_va + 8u);
        if (obj != 0ull) {
            uint64_t mptr    = m_ld64(m, dlg_va + 0x10u);
            uint64_t madj    = m_ld64(m, dlg_va + 0x18u);
            uint64_t is_virt = madj & 1ull;
            if ((is_virt | mptr) != 0ull) {
                uint64_t this_ptr = obj + (uint64_t)((int64_t)madj >> 1);
                uint64_t target   = is_virt
                    ? m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)this_ptr) + mptr))
                    : mptr;
                if (target != 0x010019c0ull && target != 0x010219d0ull) {
                    c->x[0] = this_ptr;
                    t19_call(c, target, lr_invoke);
                }
            }
        }
    } else if (fn_invoke != 0x010219d0ull && fn_invoke != 0x010019c0ull) {
        c->x[0] = (uint64_t)dlg_va;
        t19_call(c, fn_invoke, lr_invoke);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q10-6 CRITICAL SAFETY REVERT: Insect AI SM decimation on 0x01069670 is PERMANENTLY DISABLED!
// ALL Insect SMs (0x01892410 / 0x018927d0 / 0x018936d0 / 0x01899cc0 / 0x01899e70) MUST execute
// strictly 30 Hz in-order serial on Core 1 to preserve InsectNetSync invariants (Bug C fix).
static inline int t19_insect_sm_should_decimate(const uint8_t *m, uint32_t self) {
    (void)m;
    (void)self;
    return 0;
}
#endif

// 14. 0x01069670: StateMachineComponent::calcPhase1 (31 insns, 5.44 ms/f #1 [p1prof])
ACNH_HOT void hle_game_01069670(Cpu *c) {
    uint32_t self = (uint32_t)c->x[0];
    t19_run_delegate(c, self + 0x2c0u, 0x01069694ull, 0x010696a8ull);

    c->x[0] = (uint64_t)(self + 0x278u);
    t19_call_02f06900(c, 0x010696b0ull);

    t19_run_delegate(c, self + 0x2e0u, 0x010696c4ull, 0x010696e0ull);
}

// Inlined 0x0171da80 (46 insns): water surface offset at world pos
static float t19_helper_0171da80(Cpu *c, uint32_t pos_va) {
    uint8_t *m = c->mem;
    uint32_t wctrl = t19_helper_0171cfa0(m);
    if (wctrl == 0u) return 0.0f;

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    uint32_t attr_va = sp_va + 8u;
    m_st32(m, attr_va, 0u);
    uint32_t gmgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));
    float s8 = t19_helper_011577a0(c, gmgr + 0x28u, pos_va, attr_va);
    uint32_t attr = m_ld32(m, attr_va);

    float out = 0.0f;
    if (attr == 0xcu) {
        c->x[0] = (uint64_t)wctrl;
        c->x[1] = (uint64_t)pos_va;
        t19_call(c, 0x01726150ull, 0x0171db4cull);
        out = v_get_f32(c, 0u) - s8;
    } else if (attr == 5u) {
        uint32_t q = m_ldp32(m, m_ldp32(m, wctrl + 0x280u) + 8u);
        out = t19_param_get_f32(c, q + 0x428u, 0x0171db60ull) - s8;
    } else if (attr == 1u) {
        uint32_t q = m_ldp32(m, m_ldp32(m, wctrl + 0x280u) + 8u);
        out = t19_param_get_f32(c, q + 0x3f8u, 0x0171db2cull);
    }

    c->sp = saved_sp;
    return out;
}

// Inlined 0x01586910 (47 insns): update fish swim/water elevation
static void t19_helper_01586910(Cpu *c, uint32_t self) {
    uint8_t *m = c->mem;
    uint32_t wctrl = t19_helper_0171cfa0(m);
    if (wctrl == 0u) return;

    uint32_t gmgr = m_ldp32(m, m_ldp32(m, 0x042d0de8u));

    // Call 0x015866e0(self) to get fish param table
    c->x[0] = (uint64_t)self;
    t19_call(c, 0x015866e0ull, 0x01586948ull);
    uint32_t fparam = (uint32_t)c->x[0];

    int32_t  idx   = (int32_t)m_ld32(m, self + 0x304u);
    uint32_t arr   = m_ldp32(m, fparam + 0x6e0u);
    uint32_t entry = m_ldp32(m, (uint32_t)((int64_t)arr + ((int64_t)idx << 3)));
    float depth    = t19_param_get_f32(c, entry, 0x01586960ull);
    float s9       = 0.0f - depth;

    uint32_t mode = m_ld32(m, self + 0x460u);
    if (mode == 1u) {
        s9 = s9 + t19_helper_0171d560(c, wctrl);
    } else if (mode == 0u) {
        uint32_t pos_va = self + 0x38cu;
        float s8 = t19_helper_011577a0(c, gmgr + 0x28u, pos_va, 0u);
        float w  = t19_helper_0171da80(c, pos_va);
        s9 = s9 + (s8 + w);
    }

    m_stf32(m, self + 0x3c8u, s9);
    m_stf32(m, self + 0x390u, s9);
}

// 15. 0x01586800: Fish/ActorPhase1::calcPhase1 (68 insns + inlined 0x01586910 + 0x01069670)
//     (0.64 ms/f #6 [p1prof], main_p1 COLD, NO_DIRECT_CALL)
ACNH_HOT void hle_game_01586800(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    // Check bit 7 of [self + 0x300] (constant bit index 7 -> byte 0, mask 0x80)
    uint8_t b = m_ld8(m, self + 0x300u);
    bool had_pending_trans = ((b & 0x80u) != 0u);
    if (had_pending_trans) {
        uint32_t sm_va    = self + 0x278u;
        uint32_t next_st  = m_ld32(m, self + 0x458u);
        // Inlined 0x02f068d0(sm_va, next_st):
        if (m_ld32(m, sm_va + 8u) != next_st) {
            c->x[0] = (uint64_t)sm_va;
            c->x[1] = (uint64_t)next_st;
            t19_call(c, 0x02f067b0ull, 0x02f068f0ull);
        }
        b = m_ld8(m, self + 0x300u);
    }
    m_st8(m, self + 0x300u, (uint8_t)(b & ~0x80u));

    uint32_t st280 = m_ld32(m, self + 0x280u);
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
    // Wave N Cut 5: Safe 10 Hz (1-in-3) off-camera >30u single-player idle Fish P1 gate.
    // Verified guards: no pending SM transition, cur_st <= 1, ([fish+0x274] & 0x60) == 0
    // (bite & 60f despawn timers inactive), spawn fade-in complete ([fish+0x2ac] == 1.0f),
    // bobber inactive, single-player, !ev, !cam_cut, off_cam && dist_at > 30u.
    // Passes actor_va = FishFieldActor (same key as hle_game_015aa2b0 for 100% lockstep!).
    if (!had_pending_trans &&
        st280 <= 1u &&
        acnh_perf_cpu_gov_level() >= 2u &&
        acnh_perf_dense_island_active()) {
        uint64_t fish64 = m_ld64(m, self + 0x48u);
        if (t19_va_ok(fish64, 0x2c0u)) {
            uint32_t fish = (uint32_t)fish64;
            if ((m_ld32(m, fish + 0x274u) & 0x60u) == 0u &&
                m_ld32(m, fish + 0x2acu) == 0x3f800000u) {
                uint64_t p2b8 = m_ld64(m, fish + 0x2b8u);
                bool bobber_idle = (p2b8 == 0ull) ||
                                   (t19_va_ok(p2b8, 0x298u) &&
                                    m_ld8(m, (uint32_t)p2b8 + 0x293u) == 0u);
                uint64_t p68_64 = m_ld64(m, fish + 0x68u);
                if (bobber_idle && t19_va_ok(p68_64, 0x2c0u)) {
                    uint32_t p68 = (uint32_t)p68_64;
                    float fx = m_ldf32(m, p68 + 0x278u);
                    float fz = m_ldf32(m, p68 + 0x280u);
                    if (acnh_perf_should_throttle_distant_fish_p1(m, fish, fx, fz)) {
                        m_st32(m, self + 0x398u, m_ld32(m, p68 + 0x2b0u));
                        m_st32(m, self + 0x39cu, m_ld32(m, p68 + 0x2b4u));
                        m_st32(m, self + 0x3a0u, m_ld32(m, p68 + 0x2b8u));
                        return;
                    }
                }
            }
        }
    }
#endif
    if (st280 != 5u) {
        bool skip_water = false;
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_J_HOOKS)
        // Wave J J2-B.4a: Distant/off-screen Fish water-elevation 10 Hz cadence (1-in-3 staggered).
        // Active ONLY when gov >= 2, dense island active, fish state <= 1 (never hooked/biting/scared),
        // and fish is off-screen OR dist_at > 30u. Nearby on-screen fish (<= 30u) stay 100% 30 Hz.
        if (st280 <= 1u &&
            acnh_perf_cpu_gov_level() >= 2u &&
            acnh_perf_dense_island_active()) {
            float px = m_ldf32(m, self + 0x38cu);
            float pz = m_ldf32(m, self + 0x394u);
            if (acnh_perf_should_throttle_distant_fish(m, self, px, pz)) {
                skip_water = true;
            }
        }
#endif
        if (!skip_water) {
            t19_helper_01586910(c, self);
        }
    }

    uint32_t p48 = m_ldp32(m, self + 0x48u);
    uint32_t p68 = m_ldp32(m, p48 + 0x68u);
    m_st32(m, self + 0x398u, m_ld32(m, p68 + 0x2b0u));
    m_st32(m, self + 0x39cu, m_ld32(m, p68 + 0x2b4u));
    m_st32(m, self + 0x3a0u, m_ld32(m, p68 + 0x2b8u));

    // Direct tail-call to 0x01069670(self)
    c->x[0] = (uint64_t)self;
    hle_game_01069670(c);
}

// Helper for 0x01bec1f0's repeated vtable[+0x170] virtual call (often 0x01be9760)
ACNH_ALWAYS_INLINE uint32_t t19_call_bec1f0_v170(Cpu *c, uint32_t self, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint32_t vtbl = m_ldp32(m, self);
    uint64_t fn   = m_ld64(m, vtbl + 0x170u);
    if (__builtin_expect(fn == 0x01be9760ull, 1)) {
        // Inlined 0x01be9760:
        //   if (0x01bc7ee0(*(0x042d0df0)) == 0 || *(self + 0x5a0) == 0) return 1;
        //   return 0x01cc1b00(*(self + 0x5a0));
        uint32_t g = m_ldp32(m, m_ldp32(m, 0x042d0df0u));
        if (m_ld32(m, g + 0x50u) == 0u) return 1u;
        uint32_t sub = m_ldp32(m, self + 0x5a0u);
        if (sub == 0u) return 1u;
        c->x[0] = (uint64_t)sub;
        t19_call(c, 0x01cc1b00ull, ret_lr);
        return (uint32_t)c->x[0] & 1u;
    }
    c->x[0] = (uint64_t)self;
    t19_call(c, fn, ret_lr);
    return (uint32_t)c->x[0] & 1u;
}

// Helper for 0x01c79240 called inside 0x01bec1f0: fast-paths [obj + 0x50] == 0 -> direct hle_game_02f06900
ACNH_ALWAYS_INLINE void t19_call_01c79240(Cpu *c, uint32_t obj_va, uint64_t ret_lr) {
    uint8_t *m = c->mem;
    if (__builtin_expect(m_ld32(m, obj_va + 0x50u) == 0u, 1)) {
        c->x[0] = (uint64_t)obj_va;
        t19_call_02f06900(c, 0x01c792f4ull);
        m_st16(m, obj_va + 0x14eu, 0u);
        return;
    }
    c->x[0] = (uint64_t)obj_va;
    t19_call_01c79240_slow(c, ret_lr);
}

// 16. 0x01bec1f0: Npc/PlayerBase::calcPhase1 (174 insns, 3.34 ms/f #2 [p1prof], main_p3 COLD)
ACNH_HOT ACNH_HOT_O3 void hle_game_01bec1f0(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x30ull);
    c->sp = (uint64_t)sp_va;

    // 0x01bec204: bl 0x17bde90(self) [direct C -> hle_game_017bde90]
    c->x[0] = (uint64_t)self;
    t19_call_017bde90(c, 0x01bec208ull);

    uint32_t flags_5ac = m_ld32(m, self + 0x5acu);
    uint32_t v170_a    = t19_call_bec1f0_v170(c, self, 0x01bec21cull);
    if ((flags_5ac & 8u) == 0u && v170_a != 0u) {
        c->x[0] = (uint64_t)self;
        t19_call(c, 0x01be66d0ull, 0x01bec22cull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            c->x[0] = (uint64_t)self;
            t19_call(c, 0x01be65d0ull, 0x01bec238ull);
        }
    }

    uint32_t p60 = m_ldp32(m, self + 0x60u);
    if (p60 != 0u) {
        if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d2620u)) & 1u) == 0u, 0)) {
            t19_init_rtti_guard(c, 0x042d2620u, 0x042d2628u, 0x042d2618u,
                                0x01bec444ull, 0x01bec46cull);
        }
        uint32_t v60 = m_ldp32(m, p60);
        uint64_t fn60 = m_ld64(m, v60 + 0x10u);
        uint64_t ti60 = m_ld64(m, 0x042d2628u);
        uint32_t rtti60;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn60 == 0x010582a0ull) {
            c->x[0] = ti60;
            t19_direct_call(c, hle_game_010582a0, 0x01bec268ull);
            rtti60 = (uint32_t)c->x[0] & 1u;
        } else if (fn60 == 0x01dd28f0ull) {
            rtti60 = t19_rtti_check_01dd28f0(c, ti60);
        } else {
            c->x[0] = (uint64_t)p60;
            c->x[1] = ti60;
            t19_call(c, fn60, 0x01bec268ull);
            rtti60 = (uint32_t)c->x[0] & 1u;
        }
#else
        c->x[0] = (uint64_t)p60;
        c->x[1] = ti60;
        t19_call(c, fn60, 0x01bec268ull);
        rtti60 = (uint32_t)c->x[0] & 1u;
#endif
        if (rtti60 != 0u) {
            uint8_t  b4a90 = m_ld8(m, p60 + 0x4a90u);
            uint32_t w8    = m_ld32(m, self + 0x5acu);
            if ((b4a90 & 1u) != 0u && (m_ld8(m, p60 + 0x8f9u) & 2u) != 0u) {
                w8 &= ~4u;
            } else {
                w8 |= 4u;
            }
            m_st32(m, self + 0x5acu, w8);
        }
    }

    // Inlined 0x01bc7ee0(*(0x042d0df0))
    uint32_t g_df0 = m_ldp32(m, m_ldp32(m, 0x042d0df0u));
    uint32_t w20   = (m_ld32(m, g_df0 + 0x50u) != 0u) ? 1u : 0u;

    // 0x01bec2c8: bl 0x1ca4290(*(0x042d3e18), &sp[8]) [direct C -> hle_game_01ca4290]
    m_st32(m, sp_va + 8u, m_ld32(m, self + 0x230u));
    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
    c->x[1] = (uint64_t)(sp_va + 8u);
    t19_call_01ca4290(c, 0x01bec2ccull);

    if (w20 != 0u) {
        uint32_t p5a0   = m_ldp32(m, self + 0x5a0u);
        uint32_t v170_b = t19_call_bec1f0_v170(c, self, 0x01bec2e4ull);
        if (v170_b == 0u) {
            c->x[0] = (uint64_t)self;
            t19_call_01be9480(c, 0x01bec2f0ull);
            if (p5a0 != 0u) {
                uint32_t scene16 = (uint32_t)m_ld16(m, m_ldp32(m, 0x042d7b20u));
                c->x[0] = (uint64_t)p5a0;
                c->x[1] = (uint64_t)scene16;
                t19_call(c, 0x01cc18c0ull, 0x01bec308ull);
                if (((uint32_t)c->x[0] & 1u) == 0u) {
                    c->x[0] = (uint64_t)self;
                    t19_call(c, 0x010295b0ull, 0x01bec428ull);
                    c->sp = saved_sp;
                    return;
                }
            }
        }
    }

    uint32_t w21  = 0u;
    uint32_t p2f8 = m_ldp32(m, self + 0x2f8u);
    if (p2f8 != 0u) {
        c->x[0] = (uint64_t)p2f8;
        t19_call_01c1e2e0(c, 0x01bec318ull);

        c->x[0] = m_ld64(m, self + 0x310u);
        t19_call(c, 0x017ee340ull, 0x01bec320ull);

        uint32_t p2f8_now = m_ldp32(m, self + 0x2f8u);
        w21 = (uint32_t)((m_ld8(m, p2f8_now + 0xab41u) >> 4) & 1u);

        t19_call_01c79240(c, self + 0x450u, 0x01bec338ull);

        p2f8_now = m_ldp32(m, self + 0x2f8u);
        if (p2f8_now != 0u) {
            w21 |= (uint32_t)((m_ld8(m, p2f8_now + 0xab42u) & 2u) >> 1);
        }
    } else {
        t19_call_01c79240(c, self + 0x450u, 0x01bec3d0ull);
        uint32_t p2f8_now = m_ldp32(m, self + 0x2f8u);
        if (p2f8_now != 0u) {
            w21 |= (uint32_t)((m_ld8(m, p2f8_now + 0xab42u) & 2u) >> 1);
        }
    }

    uint32_t v170_c = t19_call_bec1f0_v170(c, self, 0x01bec360ull);
    if (v170_c != 0u) {
        c->x[0] = (uint64_t)self;
        c->x[1] = 0ull;
        t19_call(c, 0x01be9590ull, 0x01bec370ull);
    } else {
        w21 |= w20;
    }

    uint32_t p90 = m_ldp32(m, self + 0x90u);
    if (p90 != 0u) {
        if (__builtin_expect((m_ld8(m, m_ldp32(m, 0x042d6d90u)) & 1u) == 0u, 0)) {
            t19_init_rtti_guard(c, 0x042d6d90u, 0x042d6d98u, 0x042d6da0u,
                                0x01bec47cull, 0x01bec4a4ull);
        }
        uint32_t v90 = m_ldp32(m, p90);
        uint64_t fn90 = m_ld64(m, v90 + 0x10u);
        uint64_t ti90 = m_ld64(m, 0x042d6d98u);
        uint32_t rtti90;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn90 == 0x010582a0ull) {
            c->x[0] = ti90;
            t19_direct_call(c, hle_game_010582a0, 0x01bec3b0ull);
            rtti90 = (uint32_t)c->x[0] & 1u;
        } else if (fn90 == 0x01dd28f0ull) {
            rtti90 = t19_rtti_check_01dd28f0(c, ti90);
        } else {
            c->x[0] = (uint64_t)p90;
            c->x[1] = ti90;
            t19_call(c, fn90, 0x01bec3b0ull);
            rtti90 = (uint32_t)c->x[0] & 1u;
        }
#else
        c->x[0] = (uint64_t)p90;
        c->x[1] = ti90;
        t19_call(c, fn90, 0x01bec3b0ull);
        rtti90 = (uint32_t)c->x[0] & 1u;
#endif
        if (rtti90 != 0u) {
            // Inlined 0x01033dd0(p90, (w21 & 1) ? 0x201 : 0x80)
            uint32_t sub278 = m_ldp32(m, p90 + 0x278u);
            m_st32(m, sub278 + 0x40u, ((w21 & 1u) != 0u) ? 0x201u : 0x80u);
        }
    }

    uint32_t v170_d = t19_call_bec1f0_v170(c, self, 0x01bec3f8ull);
    uint32_t f5ac   = m_ld32(m, self + 0x5acu);
    if (v170_d != 0u) {
        f5ac |= 8u;
    } else {
        f5ac &= ~8u;
    }
    m_st32(m, self + 0x5acu, f5ac);

    c->sp = saved_sp;
}

// 17. 0x01da93c0: PlayerBase::calcPhase1 (23 insns, 1.03 ms/f #3 [p1prof], main_p3 COLD)
ACNH_HOT void hle_game_01da93c0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    // 0x01e5a550 is `b 0x017bde90` [direct C -> hle_game_017bde90]
    c->x[0] = (uint64_t)self;
    t19_call_017bde90(c, 0x01da93d4ull);

    // Inlined 0x01047130(*(self + 0x60))
    uint32_t p60 = m_ldp32(m, self + 0x60u);
    uint32_t skip = 0u;
    uint32_t p890 = m_ldp32(m, p60 + 0x890u);
    if (p890 != 0u) {
        if (m_ld8(m, p890 + 0xa6u) == 0u) {
            skip = 1u;
        } else if (m_ld8(m, p890 + 0xacu) != 0u) {
            skip = 1u;
        }
    }
    if (skip != 0u) {
        return;
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    c->x[1] = (uint64_t)(self + 0x15e8u);
    c->x[2] = (uint64_t)(m_ldp32(m, self + 0x68u) + 0x278u);
    t19_call_01e8be40(c, 0x01da940cull);

    c->x[0] = (uint64_t)self;
    t19_call_01da9420(c, 0x01da941cull);
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t19_p1_table[] = {
    { 0x01157270u, hle_game_01157270, "game_01157270_FieldGround_getHeightAndAttr" },
    { 0x011577a0u, hle_game_011577a0, "game_011577a0_FieldGround_getBaseHeightAndAttr" },
    { 0x017bccf0u, hle_game_017bccf0, "game_017bccf0_calcGroundAndWaterHeight" },
    { 0x029a2a80u, hle_game_029a2a80, "game_029a2a80_sead_CS_lock_alias" },
    { 0x029a2a90u, hle_game_029a2a90, "game_029a2a90_sead_CS_unlock_alias" },
    { 0x01dd28f0u, hle_game_01dd28f0, "game_01dd28f0_ParamHolder_checkDerivedRTTI" },
    { 0x01e70ea0u, hle_game_01e70ea0, "game_01e70ea0_GetGlobalParamHolder" },
    { 0x01e6fb50u, hle_game_01e6fb50, "game_01e6fb50_GetDefaultGlobalParamHolder" },
    { 0x0152b280u, hle_game_0152b280, "game_0152b280_UnitPos_ctor" },
    { 0x0152b3e0u, hle_game_0152b3e0, "game_0152b3e0_UnitPos_dtor_noop" },
    { 0x0101cb70u, hle_game_0101cb70, "game_0101cb70_Angle32_calcDirXZ" },
    { 0x01bc82d0u, hle_game_01bc82d0, "game_01bc82d0_state_getter_leaf" },
    { 0x01da3fc0u, hle_game_01da3fc0, "game_01da3fc0_enum_clamp_copy_leaf" },
    { 0x01069670u, hle_game_01069670, "game_01069670_StateMachineComp_calcPhase1" },
    { 0x01586800u, hle_game_01586800, "game_01586800_FishActor_calcPhase1" },
    { 0x01bec1f0u, hle_game_01bec1f0, "game_01bec1f0_NpcPlayerBase_calcPhase1" },
    { 0x01da93c0u, hle_game_01da93c0, "game_01da93c0_PlayerBase_calcPhase1" },
    { 0x01fef6b0u, hle_game_01fef6b0, "game_01fef6b0_Stage_getIndoorType" },
    { 0x01880740u, hle_game_01880740, "game_01880740_isIndoorRoomActive" },
    { 0x01157ab0u, hle_game_01157ab0, "game_01157ab0_FieldGround_getIndoorFloorAttr" },
    { 0x011578a0u, hle_game_011578a0, "game_011578a0_FieldGround_getIndoorRugAttr" },
};

const uint32_t g_game_hot_hle_t19_p1_count = (uint32_t)(
    sizeof(g_game_hot_hle_t19_p1_table) / sizeof(g_game_hot_hle_t19_p1_table[0]));

const GameHotHleEntry *game_hot_hle_t19_p1_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t19_p1_count;
    }
    return g_game_hot_hle_t19_p1_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t19_p1_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t19_p1_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t19_p1_table[i].guest_pc,
                     g_game_hot_hle_t19_p1_table[i].fn,
                     g_game_hot_hle_t19_p1_table[i].name);
    }
}
#endif
