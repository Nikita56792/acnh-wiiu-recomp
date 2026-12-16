// Native C HLE implementations of Tier-34 (Wave F + Wave G + Wave H + Wave I A2 + Wave J2-A) ACNH v1.0.0 P1 Serial,
// Fish P1, FtrActor P1, [p1-sm-top] SM, Field/Actor, PlayerSub P1 & Callees, P0 Fast-Path Pack — 96 registered PCs:
//
//  Wave F (11 PCs):
//    1. 0x02001360: ProximityTimer StateMachine exec          ( 40i COLD, 3000/600f)
//    2. 0x020017d0: ProximityTimer player dist/speed loop     ( 68i COLD, called by 02001360)
//    3. 0x01e6fbf0: Player speed query leaf                   ( 33i COLD, called by 020017d0)
//    4. 0x01e6f860: Player pos query leaf                     ( 31i hot, called by 020017d0/0207f900)
//    5. 0x01e66710: Player pos query thunk -> 0x01e6f860      (  2i COLD, called by 020017d0)
//    6. 0x011981a0: FieldActor/Critter P1 inner dispatcher    ( 39i COLD, called via 018d9070)
//    7. 0x018d9070: Thunk -> 0x011981a0                       (  1i COLD, called by 01885950)
//    8. 0x014931f0: FieldObjMgr::calcPhase1 (1000-entry loop) (122i hot_0_t0_001, 2x/f serial)
//    9. 0x014933e0: FieldObjEntry::calcPhase1 (28-case switch)(242i hot_0_t0_001, 1000x loop)
//   10. 0x01dc63c0: Thunk -> 0x01dc63d0                       (  1i hot_0_t0_000, vtbl 040e4618)
//   11. 0x01dc63d0: PlayerCameraVisMgr::calcPhase1 + 01dc68f4 (440i hot_0_t0_000 + 221i COLD tail)
//  Wave G (31 PCs):
//   12-18. Fish P1 COLD pack: 0x01585630, 0x015866e0, 0x01585800, 0x01587980,
//          0x01585970, 0x01586bd0, 0x01587610
//   19-25. FtrActor P1 + StateMachine pack: 0x015e6020, 0x02f06750, 0x02f068d0,
//          0x015e6ec0, 0x015ed170, 0x015e4b80, 0x015e4130
//   26-32. [p1-sm-top] COLD SM handlers: 0x01892410, 0x018ba980, 0x018b12a0,
//          0x01899e70, 0x0103eb60, 0x0106bc10, 0x0106e160
//   33-37. Field/Actor helpers: 0x01493070, 0x014bd270, 0x014937b0, 0x01885a70, 0x0149f6e0
//   38-42. P0 Fast-Path: 0x0102e370, 0x010262b0, 0x01dbab20, 0x010d45c0, 0x010c2a10
//  Wave H (29 PCs):
//   43-49. FtrActor vt+0x180 & General P1 COLD: 0x015e6eb0, 0x01e5a550, 0x01047130,
//          0x01e712f0, 0x01e887f0, 0x0149d960, 0x01dbb050
//   50-57. Fish P1 COLD callees (8): 0x01587120, 0x01589920, 0x01586a90, 0x01587b60,
//          0x015883f0, 0x01588d40, 0x01588db0, 0x01587340
//   58-64. Insect P1 COLD callees (7): 0x01884e20, 0x01885de0, 0x018bb130, 0x018b1910,
//          0x01893d00, 0x01893f90, 0x0189af60
//   65-71. FieldObjSubMgr P1 COLD callees (7): 0x014be1c0, 0x014a1d90, 0x014a1f70,
//          0x0149fb00, 0x0149fcd0, 0x0149fe30, 0x0149ff60
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO FMA (-ffp-contract=off + pragma FP_CONTRACT OFF) for 0-ULP IEEE single-precision parity.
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

#ifndef GAME_HOT_HLE_STANDALONE
#include "kernel.h"
#include "rt.h"
// Real Wii U safety contract: ALWAYS provide weak fallback bodies (ZERO undefined weak relocations!)
#define T34_WEAK_HLE(hex) \
    __attribute__((weak)) void hle_game_##hex(Cpu *c) { \
        c->pc = 0x##hex##ull; \
        rt_dispatch(c); \
    }
T34_WEAK_HLE(0101c360)
T34_WEAK_HLE(0101c780)
T34_WEAK_HLE(0101cb70)
T34_WEAK_HLE(0103fef0)
T34_WEAK_HLE(01043e50)
T34_WEAK_HLE(01046c90)
T34_WEAK_HLE(01046e10)
T34_WEAK_HLE(01047080)
T34_WEAK_HLE(01047660)
T34_WEAK_HLE(01069670)
T34_WEAK_HLE(01157270)
T34_WEAK_HLE(0152b260)
T34_WEAK_HLE(0152b280)
T34_WEAK_HLE(0152b340)
T34_WEAK_HLE(0152b3e0)
T34_WEAK_HLE(0152c9e0)
T34_WEAK_HLE(015685d0)
T34_WEAK_HLE(0171dcd0)
T34_WEAK_HLE(0173ca90)
T34_WEAK_HLE(017bccf0)
T34_WEAK_HLE(017bde90)
T34_WEAK_HLE(017bfcd0)
T34_WEAK_HLE(017d1030)
T34_WEAK_HLE(017d1f10)
T34_WEAK_HLE(017f4180)
T34_WEAK_HLE(01a9c290)
T34_WEAK_HLE(01bc82d0)
T34_WEAK_HLE(01bc8610)
T34_WEAK_HLE(01da3fb0)
T34_WEAK_HLE(01da3fc0)
T34_WEAK_HLE(01da4020)
T34_WEAK_HLE(01dd5bf0)
T34_WEAK_HLE(01e66810)
T34_WEAK_HLE(01e66950)
T34_WEAK_HLE(01e669b0)
T34_WEAK_HLE(01e669c0)
T34_WEAK_HLE(01e669e0)
T34_WEAK_HLE(01e6f120)
T34_WEAK_HLE(01f58d00)
T34_WEAK_HLE(01f59280)
T34_WEAK_HLE(01fe8ab0)
T34_WEAK_HLE(02665ea0)
T34_WEAK_HLE(02990780)
T34_WEAK_HLE(029aa0e0)
T34_WEAK_HLE(02f06900)
T34_WEAK_HLE(03201820)
// Wave K T46 direct-C callees + T28 0x01044c70
T34_WEAK_HLE(0101caa0)
T34_WEAK_HLE(01044c70)
T34_WEAK_HLE(01064a20)
T34_WEAK_HLE(0113c440)
T34_WEAK_HLE(011875b0)
T34_WEAK_HLE(01197f00)
T34_WEAK_HLE(01197f10)
T34_WEAK_HLE(01197f20)
T34_WEAK_HLE(0152b3a0)
T34_WEAK_HLE(0152bc00)
T34_WEAK_HLE(0152c950)
T34_WEAK_HLE(0152c960)
T34_WEAK_HLE(0152c970)
T34_WEAK_HLE(0152c9b0)
T34_WEAK_HLE(01759730)
T34_WEAK_HLE(017cfaf0)
T34_WEAK_HLE(017d0be0)
T34_WEAK_HLE(017d1150)
T34_WEAK_HLE(017d1710)
T34_WEAK_HLE(017f42f0)
T34_WEAK_HLE(018857a0)
T34_WEAK_HLE(01886ec0)
T34_WEAK_HLE(01886ee0)
T34_WEAK_HLE(0189a7c0)
T34_WEAK_HLE(0189aa50)
T34_WEAK_HLE(0189ac50)
T34_WEAK_HLE(018d8c70)
T34_WEAK_HLE(01954e20)
T34_WEAK_HLE(01a13760)
T34_WEAK_HLE(01a13820)
T34_WEAK_HLE(01c62200)
T34_WEAK_HLE(01c62830)
T34_WEAK_HLE(01c634f0)
T34_WEAK_HLE(01c63ed0)
T34_WEAK_HLE(01db89c0)
T34_WEAK_HLE(01dbab30)
T34_WEAK_HLE(01dbce10)
T34_WEAK_HLE(01dbd0f0)
T34_WEAK_HLE(026500d0)
T34_WEAK_HLE(02665500)
T34_WEAK_HLE(02ab6310)
T34_WEAK_HLE(02ab6da0)
// Wave M M4: Insect ActorHandle::lock sibling HLE
T34_WEAK_HLE(0103fe00)
// Wave Q8: Direct-C callees for FieldObjSubMgr & HumanModelComp
T34_WEAK_HLE(017f2c00)
T34_WEAK_HLE(01ca4370)
#undef T34_WEAK_HLE
__attribute__((weak)) bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    (void)mc_va;
    return false;
}
__attribute__((weak)) bool acnh_perf_dense_island_active(void) {
    return false;
}
__attribute__((weak)) bool acnh_perf_indoor_pressure_active(void) {
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_cpu_gov_level(void) {
    return 0u;
}
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) {
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) {
    return 0u;
}
__attribute__((weak)) uint32_t acnh_perf_get_scene_epoch(void) {
    return 0u;
}
__attribute__((weak)) void acnh_perf_record_mc_skipped(uint32_t mc_va) {
    (void)mc_va;
}
__attribute__((weak)) bool acnh_perf_should_throttle_insect_p2(
    const uint8_t *mem, uint32_t actor_va, uint32_t mc_flags, bool stationary) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    (void)stationary;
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
__attribute__((weak)) bool acnh_perf_outdoor_dialogue_ev_active(void) { return false; }
ACNH_ALWAYS_INLINE int t34_va_ok(uint64_t va, uint64_t len) {
#ifdef ACNH_RT_HAS_GUEST_VA_OK
    if (__builtin_expect((len >> 32) != 0ull, 0)) return 0;
    return guest_va_ok(va, (uint32_t)len);
#elif defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}
ACNH_ALWAYS_INLINE uint32_t t34_core_idx(void) {
#if defined(__WIIU__)
    return (uint32_t)(wiiu_current_core() & 3u);
#else
    return 0u;
#endif
}
ACNH_ALWAYS_INLINE uint32_t t34_core_idx3(void) {
#if defined(__WIIU__)
    uint32_t cid = (uint32_t)wiiu_current_core();
    return (cid < 3u) ? cid : 0u;
#else
    return 0u;
#endif
}
ACNH_ALWAYS_INLINE uint32_t t34_heap_epoch(void) {
#ifdef ACNH_RT_HAS_HEAP_EPOCH
    return rt_heap_destroy_epoch();
#else
    return 1u;
#endif
}
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for intra-TU direct HLE calls and table export
void hle_game_02001360(Cpu *c);
void hle_game_020017d0(Cpu *c);
void hle_game_01e6fbf0(Cpu *c);
void hle_game_01e6f860(Cpu *c);
void hle_game_011981a0(Cpu *c);
void hle_game_014931f0(Cpu *c);
void hle_game_014933e0(Cpu *c);
void hle_game_01dc63d0(Cpu *c);
void hle_game_01585630(Cpu *c);
void hle_game_015866e0(Cpu *c);
void hle_game_01585800(Cpu *c);
void hle_game_01587980(Cpu *c);
void hle_game_01585970(Cpu *c);
void hle_game_01586bd0(Cpu *c);
void hle_game_01587610(Cpu *c);
void hle_game_015e6020(Cpu *c);
void hle_game_02f06750(Cpu *c);
void hle_game_02f068d0(Cpu *c);
void hle_game_015e6ec0(Cpu *c);
void hle_game_015e4b80(Cpu *c);
void hle_game_015e4130(Cpu *c);
void hle_game_01892410(Cpu *c);
void hle_game_018ba980(Cpu *c);
void hle_game_018b12a0(Cpu *c);
void hle_game_01899e70(Cpu *c);
void hle_game_0103eb60(Cpu *c);
void hle_game_0106bc10(Cpu *c);
void hle_game_0106e160(Cpu *c);
void hle_game_01493070(Cpu *c);
void hle_game_014bd270(Cpu *c);
void hle_game_014937b0(Cpu *c);
void hle_game_01885a70(Cpu *c);
void hle_game_0149f6e0(Cpu *c);
void hle_game_0102e370(Cpu *c);
void hle_game_010262b0(Cpu *c);
void hle_game_01dbab20(Cpu *c);
void hle_game_010d45c0(Cpu *c);
void hle_game_010c2a10(Cpu *c);
// Wave H (29 PCs)
void hle_game_015e6eb0(Cpu *c);
void hle_game_01e5a550(Cpu *c);
void hle_game_01047130(Cpu *c);
void hle_game_01e712f0(Cpu *c);
void hle_game_01e887f0(Cpu *c);
void hle_game_0149d960(Cpu *c);
void hle_game_01dbb050(Cpu *c);
void hle_game_01587120(Cpu *c);
void hle_game_01589920(Cpu *c);
void hle_game_01586a90(Cpu *c);
void hle_game_01587b60(Cpu *c);
void hle_game_015883f0(Cpu *c);
void hle_game_01588d40(Cpu *c);
void hle_game_01588db0(Cpu *c);
void hle_game_01587340(Cpu *c);
void hle_game_01884e20(Cpu *c);
void hle_game_01885de0(Cpu *c);
void hle_game_018bb130(Cpu *c);
void hle_game_018b1910(Cpu *c);
void hle_game_01893d00(Cpu *c);
void hle_game_01893f90(Cpu *c);
void hle_game_0189af60(Cpu *c);
void hle_game_014be1c0(Cpu *c);
void hle_game_014a1d90(Cpu *c);
void hle_game_014a1f70(Cpu *c);
void hle_game_0149fb00(Cpu *c);
void hle_game_0149fcd0(Cpu *c);
void hle_game_0149fe30(Cpu *c);
void hle_game_0149ff60(Cpu *c);
// Wave I A2 — PlayerSub P1 (0x01dbb050) hot callees pack (22 PCs)
void hle_game_017d1e80(Cpu *c);
void hle_game_01032310(Cpu *c);
void hle_game_0103fcc0(Cpu *c);
void hle_game_01034f20(Cpu *c);
void hle_game_01150650(Cpu *c);
void hle_game_01f589e0(Cpu *c);
void hle_game_01f589b0(Cpu *c);
void hle_game_01a9d000(Cpu *c);
void hle_game_01a9f670(Cpu *c);
void hle_game_017d1e60(Cpu *c);
void hle_game_01031710(Cpu *c);
void hle_game_010316f0(Cpu *c);
void hle_game_01dbcd60(Cpu *c);
void hle_game_01db6da0(Cpu *c);
void hle_game_01e76d70(Cpu *c);
void hle_game_01f4a810(Cpu *c);
void hle_game_01062e50(Cpu *c);
void hle_game_0103fa40(Cpu *c);
void hle_game_01034ad0(Cpu *c);
void hle_game_01dbcfd0(Cpu *c);
void hle_game_01db8cd0(Cpu *c);
void hle_game_0105ce40(Cpu *c);
// Wave J2-A — Phase-0 Model/HumanModel/PlayerItemEquip pack (3 PCs)
void hle_game_01043de0(Cpu *c);
void hle_game_017d0b00(Cpu *c);
void hle_game_01c647b0(Cpu *c);
// Wave L Task 6b — P0 0x01c655c0 + FieldObjSubMgr/XLink leaves (4 PCs)
void hle_game_014d9d60(Cpu *c);
void hle_game_014d9e20(Cpu *c);
void hle_game_02650090(Cpu *c);
void hle_game_01c655c0(Cpu *c);
// Wave M M4 — Insect P2/P3 native HLEs (5 PCs)
void hle_game_018d9080(Cpu *c);
void hle_game_01953bd0(Cpu *c);
void hle_game_01953bc0(Cpu *c);
void hle_game_01953ec0(Cpu *c);
void hle_game_01197d10(Cpu *c);
// Wave Q8 — FieldObjSubMgr / ActorRef / LookAt COLD sub-callees (15 PCs)
void hle_game_014c0b70(Cpu *c);
void hle_game_014c0ba0(Cpu *c);
void hle_game_014d8b80(Cpu *c);
void hle_game_014d8bd0(Cpu *c);
void hle_game_014ac510(Cpu *c);
void hle_game_014be700(Cpu *c);
void hle_game_014bd110(Cpu *c);
void hle_game_014a2740(Cpu *c);
void hle_game_014d9d40(Cpu *c);
void hle_game_014da640(Cpu *c);
void hle_game_01494d70(Cpu *c);
void hle_game_01494760(Cpu *c);
void hle_game_014947c0(Cpu *c);
void hle_game_0103fb30(Cpu *c);
void hle_game_017f2f00(Cpu *c);

const GameHotHleEntry *game_hot_hle_t34_p1_serial_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t34_p1_serial_register(void);
#endif

// ============================================================================
// Common endian-safe memory, float, guard, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32_off(m, a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q14: Read true unshifted world-space camera pos & at (matching t7_read_cam_pos; read-only).
static inline int t34_read_cam_pos(const uint8_t *m, float *out_px, float *out_pz,
                                   float *out_tx, float *out_tz) {
    if (!t34_va_ok(0x042e8158ull, 8ull)) return 0;
    uint64_t got_va = m_ld64(m, 0x042e8158u);
    if (!t34_va_ok(got_va, 8ull)) return 0;
    uint64_t renderer = m_ld64(m, (uint32_t)got_va);
    if (!t34_va_ok(renderer, 0x30ull) || m_ld32(m, (uint32_t)renderer + 0x20u) == 0u) return 0;
    uint64_t layer_arr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (!t34_va_ok(layer_arr, 8ull)) return 0;
    uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
    if (!t34_va_ok(layer0, 0x80ull)) return 0;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t34_va_ok(cam, 0x50ull)) return 0;

    uint32_t c32 = (uint32_t)cam;
    float px = m_ldf32(m, c32 + 0x38u);
    float pz = m_ldf32(m, c32 + 0x40u);
    float tx = m_ldf32(m, c32 + 0x44u);
    float tz = m_ldf32(m, c32 + 0x4cu);

    if (t34_va_ok(0x042d0780ull, 8ull)) {
        uint64_t ms = m_ld64(m, 0x042d0780u);
        if (t34_va_ok(ms, 8ull)) {
            uint64_t mgr = m_ld64(m, (uint32_t)ms);
            if (t34_va_ok(mgr, 0x80ull)) {
                uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                if (t34_va_ok(wc, 0x40ull) && m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                    float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                    if (isfinite(z_off)) {
                        pz -= z_off;
                        tz -= z_off;
                    }
                }
            }
        }
    }
    if (!isfinite(px) || !isfinite(pz) || !isfinite(tx) || !isfinite(tz)) return 0;
    *out_px = px;
    *out_pz = pz;
    *out_tx = tx;
    *out_tz = tz;
    return 1;
}

// Wave Q16: Read true unshifted world-space camera `at` (tx, ty, tz) with WorldCurve z_off comp.
static inline int t34_read_cam_at_xyz(const uint8_t *m, float *out_tx, float *out_ty, float *out_tz) {
    if (!t34_va_ok(0x042e8158ull, 8ull)) return 0;
    uint64_t got_va = m_ld64(m, 0x042e8158u);
    if (!t34_va_ok(got_va, 8ull)) return 0;
    uint64_t renderer = m_ld64(m, (uint32_t)got_va);
    if (!t34_va_ok(renderer, 0x30ull) || m_ld32(m, (uint32_t)renderer + 0x20u) == 0u) return 0;
    uint64_t layer_arr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (!t34_va_ok(layer_arr, 8ull)) return 0;
    uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
    if (!t34_va_ok(layer0, 0x80ull)) return 0;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t34_va_ok(cam, 0x50ull)) return 0;

    uint32_t c32 = (uint32_t)cam;
    float tx = m_ldf32(m, c32 + 0x44u);
    float ty = m_ldf32(m, c32 + 0x48u);
    float tz = m_ldf32(m, c32 + 0x4cu);

    if (t34_va_ok(0x042d0780ull, 8ull)) {
        uint64_t ms = m_ld64(m, 0x042d0780u);
        if (t34_va_ok(ms, 8ull)) {
            uint64_t mgr = m_ld64(m, (uint32_t)ms);
            if (t34_va_ok(mgr, 0x80ull)) {
                uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                if (t34_va_ok(wc, 0x40ull) && m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                    float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                    if (isfinite(z_off)) {
                        tz -= z_off;
                    }
                }
            }
        }
    }
    if (!isfinite(tx) || !isfinite(ty) || !isfinite(tz) ||
        fabsf(tx) >= 1e6f || fabsf(ty) >= 1e6f || fabsf(tz) >= 1e6f) {
        return 0;
    }
    *out_tx = tx;
    *out_ty = ty;
    *out_tz = tz;
    return 1;
}

static inline int t34_ev_active(const uint8_t *m) {
    if (!t34_va_ok(0x042d3d98ull, 8ull)) return 0;
    uint64_t efm_slot = m_ld64(m, 0x042d3d98u);
    if (!t34_va_ok(efm_slot, 8ull)) return 0;
    uint64_t efm = m_ld64(m, (uint32_t)efm_slot);
    if (!t34_va_ok(efm, 0x1da8ull)) return 0;
    return (m_ld64(m, (uint32_t)efm + 0x1da0u) != 0ull) ? 1 : 0;
}

static inline int t34_is_single_player(const uint8_t *m) {
    if (!t34_va_ok(0x042d0df0ull, 8ull)) return 0;
    uint64_t slot = m_ld64(m, 0x042d0df0u);
    if (!t34_va_ok(slot, 8ull)) return 0;
    uint64_t mgr = m_ld64(m, (uint32_t)slot);
    if (!t34_va_ok(mgr, 8ull)) return 0;
    uint64_t inner = m_ld64(m, (uint32_t)mgr);
    if (!t34_va_ok(inner, 0x478ull)) return 0;
    return (m_ld8(m, (uint32_t)inner + 0x476u) <= 1u) ? 1 : 0;
}

// Wave Q14: Cross-phase (P3 -> next-frame P1, separated by full AMC barrier) dirty sequence &
// published FieldObjSubMgr VA so FieldObjMgr::calcPhase1 (0x014931f0) wakes with 0-frame latency
// on any FieldObjSubMgr edit, ring enqueue, drop, compaction, or active timer.
static uint32_t s_t34_fsub_dirty_seq    = 1u;
static uint32_t s_t34_fsub_last_x19_pub = 0u;
static uint32_t s_t34_fsub_last_x19_ep  = 0u;
#endif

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

// Exact AArch64 FCVTZU x0, s0 (64-bit unsigned saturate, round toward zero, NaN/<=0 -> 0)
static inline uint64_t arm_fcvtzu_u64(float f) {
    if (isnan(f) || f <= 0.0f) return 0ull;
    if (f >= 18446744073709551616.0f) return 0xffffffffffffffffull;
    return (uint64_t)f;
}

// Exact AArch64 FCVTZS x0, s0 (64-bit signed saturate, round toward zero, NaN -> 0)
static inline int64_t arm_fcvtzs_i64(float f) {
    if (isnan(f)) return 0ll;
    if (f >= 9223372036854775808.0f) return (int64_t)0x7fffffffffffffffll;
    if (f <= -9223372036854775808.0f) return (int64_t)0x8000000000000000ull;
    return (int64_t)f;
}

// Exact AArch64 FCVTZS w0, s0 (32-bit signed saturate, round toward zero, NaN -> 0)
static inline int32_t arm_fcvtzs_i32(float f) {
    if (isnan(f)) return 0;
    if (f >= 2147483648.0f) return 0x7fffffff;
    if (f <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)f;
}

ACNH_ALWAYS_INLINE uint8_t t34_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE void t34_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5: Inline 0x01050110 (`add x0, x0, #0x24; ret`) at hot indirect vcall sites
    // (constant-folded away completely for direct static addresses!).
    if (__builtin_expect(!__builtin_constant_p(addr) && addr == 0x01050110ull, 0)) {
        c->x[0] += 0x24ull;
        return;
    }
#endif
    c->x[30] = ret_lr;
    guest_call(c, addr);
}

// Wave H: Inline Horizon OS TLS slot lookup (replaces t34_call(c, 0x0320e5c0) in production!)
// Matches hle_game_0320e5c0 in game_hot_hle_t42_main_outside.c bit-for-bit.
static inline uint64_t t34_get_tls_value(Cpu *c, uint32_t slot, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    const uint8_t *m     = c->mem;
    const KThread *kt    = (const KThread *)c->thread;
    uint32_t       ttype = (kt && kt->nn_ttype_ga)
                               ? (uint32_t)kt->nn_ttype_ga
                               : (c->tpidrro ? m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u) : 0u);
    if (__builtin_expect(ttype != 0u, 1)) {
        (void)ret_lr;
        return m_ld64(m, ttype + 0x80u + (slot << 3));
    }
#endif
    c->x[0] = (uint64_t)slot;
    t34_call(c, 0x0320e5c0ull, ret_lr);
    return c->x[0];
}

ACNH_ALWAYS_INLINE void t34_tail_call(Cpu *c, uint64_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(!__builtin_constant_p(addr) && addr == 0x01050110ull, 0)) {
        c->x[0] += 0x24ull;
        return;
    }
#endif
    guest_call(c, addr);
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t34_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}
ACNH_ALWAYS_INLINE void t34_tail_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}
#else
#define t34_call_hle(c, fn, addr, ret_lr) t34_call((c), (addr), (ret_lr))
#define t34_tail_hle(c, fn, addr)         t34_tail_call((c), (addr))
#endif

// Pure leaf inline for 0x01da4020 (11 insns: returns 1 iff byte at [addr] < 8)
ACNH_ALWAYS_INLINE uint32_t t34_player_id_valid(const uint8_t *m, uint32_t addr) {
    return (m_ld8(m, addr) < 8u) ? 1u : 0u;
}

// Pure leaf inline for 0x01da3fc0 (5 insns: dst[0] = (src[0] < 8) ? src[0] : 0xff)
ACNH_ALWAYS_INLINE void t34_player_id_copy(uint8_t *m, uint32_t dst, uint32_t src) {
    uint8_t b = m_ld8(m, src);
    m_st8(m, dst, (b < 8u) ? b : 0xffu);
}

// Pure leaf inline for 0x01029ac0 (5 insns: [self+0x70] ? [self+0x70]+0x278 : 0)
ACNH_ALWAYS_INLINE uint64_t t34_get_sm_ptr(const uint8_t *m, uint32_t self) {
    uint64_t p70 = m_ld64(m, self + 0x70u);
    return (p70 != 0ull) ? (p70 + 0x278ull) : 0ull;
}

// Fast-path inline for 0x01e6f6b0 (player runtime info slot lookup):
// When *(u64*)0x042d3e00 != 0 and byte [id_va] <= 7, resolves directly with 0 calls.
static inline uint64_t t34_player_info_slot(Cpu *c, uint64_t id_va, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    const uint8_t *m   = c->mem;
    uint32_t       mgr = m_ldp32(m, m_ldp32(m, 0x042d3e00u));
    if (__builtin_expect(mgr != 0u, 1)) {
        uint8_t b = m_ld8(m, (uint32_t)id_va);
        if (__builtin_expect(b <= 7u, 1)) {
            uint32_t p20 = mgr + 0x664u + ((uint32_t)b * 0xb0u);
            uint32_t p22 = mgr + 0xbe4u + ((uint32_t)b << 2);
            uint32_t idx = m_ld32(m, p22) & 1u;
            return (uint64_t)(p20 + idx * 0x58u);
        }
    }
#endif
    c->x[0] = id_va;
    t34_call(c, 0x01e6f6b0ull, ret_lr);
    return c->x[0];
}

// ============================================================================
// 1. 0x01e6fbf0: Pure read-only player speed query leaf (33 insns COLD)
//    Inlines 0x01da4020 + 0x01e6f6b0 fast path; returns float in v[0] (0-ULP).
// ============================================================================
ACNH_HOT void hle_game_01e6fbf0(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];
    uint64_t       x20      = c->x[0];
    uint32_t       w19      = (uint32_t)c->x[1];
    uint32_t       res_bits = 0u;

    if (t34_player_id_valid(m, (uint32_t)x20) != 0u && m_ld8(m, (uint32_t)x20) <= 7u) {
        uint64_t info = t34_player_info_slot(c, x20, 0x01e6fc28ull);
        uint32_t i32  = (uint32_t)info;
        if (m_ld8(m, i32 + 0x54u) != 0u) {
            uint16_t gen_slot = m_ld16(m, i32);
            uint16_t gen_cur  = m_ld16(m, m_ldp32(m, 0x042d7b20u));
            if (gen_slot == gen_cur) {
#ifndef GAME_HOT_HLE_STANDALONE
                uint32_t allow = w19 & 1u;
                if (allow == 0u) {
                    c->x[0] = (uint64_t)m_ld32(m, i32 + 4u);
                    c->x[1] = 0ull;
                    t34_call(c, 0x01dad500ull, 0x01e6fc58ull);
                    allow = (uint32_t)c->x[0] & 1u;
                }
#else
                c->x[0] = (uint64_t)m_ld32(m, i32 + 4u);
                c->x[1] = (uint64_t)(w19 & 1u);
                t34_call(c, 0x01dad500ull, 0x01e6fc58ull);
                uint32_t allow = (uint32_t)c->x[0] & 1u;
#endif
                if (allow != 0u) {
                    res_bits = m_ld32(m, i32 + 0x3cu);
                }
            }
        }
    }

    v_set_u32_zero_hi(c, 0u, res_bits);
    c->x[30] = saved_lr;
}

// ============================================================================
// 2. 0x01e6f860 (+ 2-insn thunk 0x01e66710): Player pos query leaf (31 insns)
//    Returns (info + 8) or NULL in x[0].
// ============================================================================
ACNH_HOT void hle_game_01e6f860(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];
    uint64_t       x21      = c->x[0];
    uint32_t       w20      = (uint32_t)c->x[1];
    uint64_t       out      = 0ull;

    if (t34_player_id_valid(m, (uint32_t)x21) != 0u && m_ld8(m, (uint32_t)x21) <= 7u) {
        uint64_t info = t34_player_info_slot(c, x21, 0x01e6f898ull);
        uint32_t i32  = (uint32_t)info;
        if (m_ld8(m, i32 + 0x54u) != 0u) {
            uint16_t gen_slot = m_ld16(m, i32);
            uint16_t gen_cur  = m_ld16(m, m_ldp32(m, 0x042d7b20u));
            if (gen_slot == gen_cur) {
#ifndef GAME_HOT_HLE_STANDALONE
                uint32_t allow = w20 & 1u;
                if (allow == 0u) {
                    c->x[0] = (uint64_t)m_ld32(m, i32 + 4u);
                    c->x[1] = 0ull;
                    t34_call(c, 0x01dad500ull, 0x01e6f8c8ull);
                    allow = (uint32_t)c->x[0] & 1u;
                }
#else
                c->x[0] = (uint64_t)m_ld32(m, i32 + 4u);
                c->x[1] = (uint64_t)(w20 & 1u);
                t34_call(c, 0x01dad500ull, 0x01e6f8c8ull);
                uint32_t allow = (uint32_t)c->x[0] & 1u;
#endif
                if (allow != 0u && info != 0ull) {
                    out = info + 8ull;
                }
            }
        }
    }

    c->x[0]  = out;
    c->x[30] = saved_lr;
}

// ============================================================================
// 3. 0x020017d0: ProximityTimer player distance/speed loop (68 insns COLD)
//    Iterates active players, resets [x19+0x2bc]=0 if dist < 10.0f && speed > 0.0f,
//    returns 1 iff any player is within *(float*)0x039d6108 of (x19+0x274, x19+0x27c).
// ============================================================================
ACNH_HOT void hle_game_020017d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t sp32     = (uint32_t)sp;
#endif
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t w20 = 0u;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q12: Single-player direct PlayerRuntimeInfo fast-path — eliminates all 6 HLE iterator
    // calls (01e669c0, 01e66950 x2, 01e6f860, 01e6fbf0, 01e66810) + 01dad500 per ProximityTimer
    // with 0-ULP exact 30 Hz semantics and zero Wave-1A data races!
    {
        uint32_t net_slot = m_ldp32(m, 0x042d0df0u);
        uint32_t net_mgr  = t34_va_ok((uint64_t)net_slot, 8ull) ? m_ldp32(m, net_slot) : 0u;
        uint32_t net_in   = t34_va_ok((uint64_t)net_mgr, 8ull) ? m_ldp32(m, net_mgr) : 0u;
        uint32_t f90_slot = m_ldp32(m, 0x042d4f90u);
        uint32_t p_f90    = t34_va_ok((uint64_t)f90_slot, 8ull) ? m_ldp32(m, f90_slot) : 0u;
        uint32_t ff0_slot = m_ldp32(m, 0x042d4ff0u);
        uint32_t p_ff0    = t34_va_ok((uint64_t)ff0_slot, 8ull) ? m_ldp32(m, ff0_slot) : 0u;
        uint32_t mgr_slot = m_ldp32(m, 0x042d3e00u);
        uint32_t mgr      = t34_va_ok((uint64_t)mgr_slot, 8ull) ? m_ldp32(m, mgr_slot) : 0u;
        uint32_t tbl      = m_ldp32(m, 0x042e4e28u);
        uint32_t gen_slot = m_ldp32(m, 0x042d7b20u);
        uint32_t init_va  = m_ldp32(m, 0x042fbb58u);
        uint32_t cache_va = m_ldp32(m, 0x042fbb60u);
        if (t34_va_ok((uint64_t)net_in, 0x478ull) &&
            m_ld8(m, net_in + 0x476u) <= 1u &&
            t34_va_ok((uint64_t)p_f90, 0x3cdd28ull) &&
            m_ld8(m, p_f90 + 0x3cdd24u) == 0u &&
            m_ld32(m, p_f90 + 0x3cdd20u) == 0u &&
            t34_va_ok((uint64_t)p_ff0, 8ull * 0xb28ull) &&
            t34_va_ok((uint64_t)mgr, 0xd00ull) &&
            t34_va_ok((uint64_t)tbl, 8ull) &&
            t34_va_ok((uint64_t)gen_slot, 2ull) &&
            t34_va_ok((uint64_t)init_va, 1ull) &&
            t34_va_ok((uint64_t)cache_va, 0x70ull) &&
            m_ld8(m, init_va) != 0u) {
            int32_t col_off = (int32_t)m_ld32(m, cache_va + 0x6cu);
            if (col_off != -1) {
                uint16_t    gen_cur   = m_ld16(m, gen_slot);
                const float s11       = m_ldf32(m, 0x039d6108u);
                const float tx        = m_ldf32(m, x19 + 0x274u);
                const float tz        = m_ldf32(m, x19 + 0x27cu);
                uint32_t    any_hit   = 0u;
                int         reset_2bc = 0;
                int         fast_ok   = 1;
                for (uint32_t i = 0u; i < 8u; i++) {
                    uint8_t b = m_ld8(m, tbl + i);
                    if (b != (uint8_t)i || m_ld32(m, p_f90 + (i << 2)) != 0xffffffffu) {
                        fast_ok = 0;
                        break;
                    }
                    if (m_ld8(m, p_ff0 + i * 0xb28u + 0xb0cu) == 0u) {
                        continue;
                    }
                    if (m_ld32(m, mgr + 0xc64u + (i << 2)) == 0u) {
                        continue;
                    }
                    uint32_t idx  = m_ld32(m, mgr + 0xbe4u + (i << 2)) & 1u;
                    uint32_t info = mgr + 0x664u + (i * 0xb0u) + idx * 0x58u;
                    if (m_ld8(m, info + 0x54u) == 0u || m_ld16(m, info) != gen_cur) {
                        continue;
                    }
                    uint32_t allow = 1u;
                    if (col_off >= 0) {
                        uint32_t act_id = m_ld32(m, info + 4u);
                        uint32_t bcsv   = mgr + 0x20u;
                        int32_t  cnt    = (int32_t)m_ld32(m, bcsv + 0x1c0u);
                        uint64_t row    = 0ull;
                        if (cnt >= 1 && act_id < (uint32_t)cnt) {
                            uint32_t cap  = m_ld32(m, bcsv + 0x1b0u);
                            uint32_t arr  = m_ldp32(m, bcsv + 0x1b8u);
                            uint32_t slot = (cap > act_id) ? (act_id << 3) : 0u;
                            if (t34_va_ok((uint64_t)arr + (uint64_t)slot, 8ull)) {
                                row = m_ld64(m, arr + slot);
                            }
                        }
                        if (row == 0ull || !t34_va_ok(row, (uint64_t)(uint32_t)col_off + 4ull)) {
                            fast_ok = 0;
                            break;
                        }
                        if (m_ld32(m, (uint32_t)row) != 0u) {
                            allow = (m_ld8(m, (uint32_t)row + (uint32_t)col_off) != 0u) ? 1u : 0u;
                        }
                    }
                    if (!allow) {
                        continue;
                    }
                    float dx = m_ldf32(m, info + 8u)  - tx;
                    float dz = m_ldf32(m, info + 16u) - tz;
                    float d2 = (dx * dx) + (dz * dz);
                    float s8 = sqrtf(d2);
                    if (__builtin_expect(isnan(s8), 0)) {
                        fast_ok = 0;
                        break;
                    }
                    float spd = m_ldf32(m, info + 0x3cu);
                    if ((s8 < 10.0f) && (spd > 0.0f)) {
                        reset_2bc = 1;
                    }
                    if (s8 < s11) {
                        any_hit = 1u;
                    }
                }
                if (fast_ok) {
                    if (reset_2bc) {
                        m_st32(m, x19 + 0x2bcu, 0u);
                    }
                    c->x[0]  = (uint64_t)any_hit;
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
            }
        }
    }
#endif

    c->x[8] = sp + 0x10ull;
    t34_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x020017f4ull);

#ifndef GAME_HOT_HLE_STANDALONE
    m_st8(m, sp32, 0xffu);
    m_st32(m, sp32 + 4u, 7u);
    m_st8(m, sp32 + 8u, 1u);
#else
    c->x[8] = sp;
    t34_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x020017fcull);
#endif

    c->x[0] = sp + 0x10ull;
    c->x[1] = sp;
    t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x02001808ull);

    if ((c->x[0] & 1ull) != 0ull) {
        const float s11 = m_ldf32(m, 0x039d6108u);
        const float s9  = 1.5f;
        const float s10 = 10.0f;

        for (;;) {
            c->x[0] = sp + 0x10ull;
            c->x[1] = 0ull;
            t34_call_hle(c, hle_game_01e6f860, 0x01e66710ull, 0x0200182cull);
            uint64_t pos = c->x[0];

            if (pos != 0ull) {
                uint32_t p32 = (uint32_t)pos;
                float    dx  = m_ldf32(m, p32 + 0u) - m_ldf32(m, x19 + 0x274u);
                float    dz  = m_ldf32(m, p32 + 8u) - m_ldf32(m, x19 + 0x27cu);
                float    d2  = (dx * dx) + (dz * dz);
                float    s8  = sqrtf(d2);
                if (__builtin_expect(isnan(s8), 0)) {
                    v_setf32_zero_hi(c, 0u, d2);
                    t34_call(c, 0x0320e570ull, 0x02001864ull);
                    s8 = v_get_f32(c, 0u);
                }

                c->x[0] = sp + 0x10ull;
                c->x[1] = 0ull;
                t34_call_hle(c, hle_game_01e6fbf0, 0x01e6fbf0ull, 0x02001874ull);
                float    spd = v_get_f32(c, 0u);
                uint32_t w8  = (spd > 0.0f) ? 1u : 0u;
                uint32_t w9  = (spd > s9) ? 1u : 0u;
                if ((s8 < s10) && ((w8 | w9) != 0u)) {
                    m_st32(m, x19 + 0x2bcu, 0u);
                }
                if (s8 < s11) {
                    w20 |= 1u;
                }
            }

            c->x[0] = sp + 0x10ull;
            t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x020018acull);

#ifndef GAME_HOT_HLE_STANDALONE
            m_st8(m, sp32, 0xffu);
            m_st32(m, sp32 + 4u, 7u);
            m_st8(m, sp32 + 8u, 1u);
#else
            c->x[8] = sp;
            t34_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x020018b4ull);
#endif
            c->x[0] = sp + 0x10ull;
            c->x[1] = sp;
            t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x020018c0ull);
            if ((c->x[0] & 1ull) == 0ull) {
                break;
            }
        }
    }

    c->x[0]  = (uint64_t)(w20 & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 4. 0x02001360: ProximityTimer StateMachine exec (40 insns COLD, 3000/600f)
//    Direct-calls hle_game_020017d0, inlines 0x01029ac0, updates [x19+0x2bc/2c8/2da].
// ============================================================================
ACNH_HOT void hle_game_02001360(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_020017d0, 0x020017d0ull, 0x02001374ull);

    if ((c->x[0] & 1ull) != 0ull) {
        int32_t w8 = (int32_t)m_ld32(m, x19 + 0x2bcu);
        m_st32(m, x19 + 0x2bcu, (uint32_t)(w8 + 1));
        if (m_ld8(m, x19 + 0x2c8u) == 0u && w8 >= (int32_t)m_ld32(m, x19 + 0x2c4u)) {
            m_st8(m, x19 + 0x2c8u, 1u);
            c->x[0] = t34_get_sm_ptr(m, x19);
            c->x[1] = 1ull;
            t34_call(c, 0x02f067b0ull, 0x020013b0ull);
        }
    } else {
        m_st8(m, x19 + 0x2c8u, 0u);
    }

    if ((int32_t)m_ld32(m, x19 + 0x2bcu) > (int32_t)m_ld32(m, x19 + 0x2c0u)) {
        c->x[0] = t34_get_sm_ptr(m, x19);
        c->x[1] = 1ull;
        t34_call(c, 0x02f067b0ull, 0x020013e8ull);
    }

    m_st16(m, x19 + 0x2dau, (uint16_t)(m_ld16(m, x19 + 0x2dau) - 1u));
    c->x[30] = saved_lr;
}

// ============================================================================
// 5. 0x011981a0 (+ 1-insn thunk 0x018d9070): FieldActor/Critter P1 inner dispatcher
//    (39 insns COLD) — inlines 0x0101ce00, direct-calls hle_game_01069670,
//    inlines 0x01887030 ([x19+0x3a8]) and 0x01198850 (1-insn ret).
// ============================================================================
ACNH_HOT void hle_game_011981a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    if (m_ld8(m, x19 + 0x36bu) != 0u) {
        m_st64(m, x19 + 0x340u, 0ull);
        m_st32(m, x19 + 0x348u, 0u);
        // Inlined 0x0101ce00(sp, x1, x1, x1) where x1 = *(u64*)0x042d73f0
        uint32_t f_va  = m_ldp32(m, 0x042d73f0u);
        uint32_t f_val = m_ld32(m, f_va);
        m_st32(m, x19 + 0x34cu, f_val);
        m_st32(m, x19 + 0x350u, f_val);
        m_st32(m, x19 + 0x354u, f_val);
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01069670, 0x01069670ull, 0x011981fcull);

    uint64_t vfn_f8 = m_ld64(m, m_ldp32(m, x19) + 0xf8u);
    uint32_t ok;
    if (__builtin_expect(vfn_f8 == 0x01198810ull, 1)) {
        // Wave O (Cut 4): Inlined 0x01198810 (2 insns: mov w0, wzr; ret — 29/30 Insect classes!)
        ok = 0u;
    } else if (vfn_f8 == 0x01887030ull) {
        // Inlined 0x01887030 (2 insns: ldr w0, [x0, #0x3a8]; ret)
        ok = m_ld32(m, x19 + 0x3a8u) & 1u;
    } else {
        c->x[0] = (uint64_t)x19;
        t34_call(c, vfn_f8, 0x0119820cull);
        ok = (uint32_t)c->x[0] & 1u;
    }

    if (ok != 0u) {
        uint64_t vfn_120 = m_ld64(m, m_ldp32(m, x19) + 0x120u);
        if (vfn_120 != 0x01198850ull) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, vfn_120, 0x01198220ull);
        }
        uint64_t vfn_128 = m_ld64(m, m_ldp32(m, x19) + 0x128u);
        if (vfn_128 != 0x01198850ull) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, vfn_128, 0x01198230ull);
        }
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 6. 0x014933e0: FieldObjEntry::calcPhase1 (242 insns hot_0_t0_001)
//    Inner 1000-entry loop body called by 0x014931f0.
//    Fast-outs in 3 loads when idle ((flags & 3) == 2 && (flags & 0x4000) == 0).
// ============================================================================
ACNH_HOT void hle_game_014933e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t x8       = m_ld64(m, x19 + 0xd0u);

    // Ultra-fast idle exit (no stack frame needed): ~99% of entries in 1000-entry loop!
    if (__builtin_expect((x8 & 1ull) == 0ull && (x8 & 2ull) != 0ull && (x8 & 0x4000ull) == 0ull, 1)) {
        return;
    }

    uint64_t sp   = saved_sp - 0x40ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp         = sp;

    if ((x8 & 1ull) != 0ull) {
        uint32_t w9 = m_ld32(m, x19 + 0xc8u);
        if (w9 == 0u) {
            if ((x8 & (1ull << 29)) == 0ull) {
                c->x[0] = (uint64_t)(x19 + 0x70u);
                t34_call(c, 0x014a03e0ull, 0x014934a8ull);
                int32_t d9 = (int32_t)(int8_t)m_ld8(m, x19 + 0xd9u);
                if (d9 != -1) {
                    c->x[0] = (uint64_t)(uint32_t)d9;
                    t34_call(c, 0x014d8a10ull, 0x014934b8ull);
                    m_st8(m, x19 + 0xd9u, 0xffu);
                }
                x8 = m_ld64(m, x19 + 0xd0u);
                if ((x8 & 0x10ull) != 0ull) {
                    c->x[0] = (uint64_t)m_ld32(m, x19 + 0xccu);
                    c->x[1] = (uint64_t)m_ld8(m, x19 + 0xdeu);
                    c->x[2] = 0xffffffffull;
                    t34_call(c, 0x01d8ae30ull, 0x014934d8ull);
                    x8 = m_ld64(m, x19 + 0xd0u) & ~0x10ull;
                    m_st64(m, x19 + 0xd0u, x8);
                }
            }
            m_st64(m, x19 + 0xd0u, x8 & ~1ull);
        } else if (w9 == 0x1au) {
            c->x[0] = (uint64_t)(x19 + 0x8cu);
            c->x[1] = (uint64_t)(x19 + 0xbcu);
            c->x[2] = (uint64_t)(x19 + 0xb4u);
            t34_call(c, 0x014bd430ull, 0x014934f4ull);
            x8 = (m_ld64(m, x19 + 0xd0u) & ~8ull) | 0x1000000ull;
            m_st64(m, x19 + 0xd0u, x8);
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x014996f0ull, 0x0149350cull);
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x01494960ull, 0x01493514ull);
            x8 = m_ld64(m, x19 + 0xd0u);
            m_st64(m, x19 + 0xd0u, x8 & ~1ull);
        } else if (w9 == 0x19u) {
            uint32_t arr9  = m_ldp32(m, 0x042e22d0u);
            int32_t  found = -1;
            for (int32_t i = 0; i < 0x78; i++) {
                uint32_t e = arr9 + (uint32_t)i * 0x28u;
                if (m_ldf32(m, e + 0x1cu) == m_ldf32(m, e + 0x20u)) {
                    found = i;
                    break;
                }
            }
            if (found >= 0) {
                m_st8(m, x19 + 0xe0u, (uint8_t)found);
                m_st64(m, sp32 + 8u, m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp32 + 0x10u, 0x0399765bull);
                c->x[0] = (uint64_t)(arr9 + (uint32_t)found * 0x28u);
                c->x[1] = sp + 8ull;
                t34_call(c, 0x025b84c0ull, 0x01493584ull);
                x8 = (m_ld64(m, x19 + 0xd0u) | 0x2000000ull) & ~2ull;
                m_st64(m, x19 + 0xd0u, x8);
                m_st64(m, x19 + 0xd0u, x8 & ~1ull);
            } else {
                m_st8(m, x19 + 0xe0u, 0xffu);
                if (m_ld8(m, x19 + 0xd9u) == 0xffu) {
                    int32_t de = (int32_t)(int8_t)m_ld8(m, x19 + 0xdeu);
                    if (de >= 0) {
                        c->x[0] = (uint64_t)m_ld32(m, x19 + 0xccu);
                        c->x[1] = (uint64_t)(uint32_t)de;
                        c->x[2] = 0xffffffffull;
                        t34_call(c, 0x01d8ae30ull, 0x014935b0ull);
                        x8 = m_ld64(m, x19 + 0xd0u);
                    }
                }
                m_st32(m, x19 + 0xc8u, 0u);
                m_st64(m, x19 + 0xd0u, x8 & ~3ull);
            }
        } else {
            m_st64(m, x19 + 0xd0u, x8 & ~1ull);
        }
    } else if ((x8 & 2ull) == 0ull) {
        uint32_t st = m_ld32(m, x19 + 0xc8u);
        switch (st) {
        case 1u:
            x8 |= 3ull;
            m_st32(m, x19 + 0xc8u, 0u);
            m_st64(m, x19 + 0xd0u, x8);
            break;
        case 2u:
        case 11u:
        case 28u:
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x0149a060ull, 0x01493524ull);
            break;
        case 10u:
        case 12u:
        case 15u:
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x01499ef0ull, 0x01493538ull);
            break;
        case 14u: {
            int32_t da = (int32_t)(int8_t)m_ld8(m, x19 + 0xdau);
            if (da < 2) {
                m_st64(m, x19 + 0xd0u, x8 | 0x28ull);
                if ((x8 & (1ull << 27)) != 0ull) {
                    c->x[0] = (uint64_t)(x19 + 0xd8u);
                    t34_call(c, 0x01e75f20ull, 0x0149376cull);
                }
            } else {
                uint8_t nda = (uint8_t)(da - 1);
                m_st8(m, x19 + 0xdau, nda);
                float f = (float)(int32_t)(int8_t)nda * m_ldf32(m, 0x039d5e88u);
                m_stf32(m, x19 + 0xb4u, f);
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x01494960ull, 0x01493684ull);
            }
            break;
        }
        case 16u: {
            int32_t da = (int32_t)(int8_t)m_ld8(m, x19 + 0xdau) - 1;
            if (da < 0) {
                m_st32(m, x19 + 0xc8u, 0u);
                m_st64(m, x19 + 0xd0u, x8 | 3ull);
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(x19 + 0x80u);
                c->x[2] = 1ull;
                c->x[3] = 2ull;
                c->x[4] = 1ull;
                t34_call(c, 0x014aa360ull, 0x0149379cull);
            } else {
                float s_bc = m_ldf32(m, x19 + 0xbcu);
                float s_80 = m_ldf32(m, x19 + 0x80u);
                float s_84 = m_ldf32(m, x19 + 0x84u);
                float s_88 = m_ldf32(m, x19 + 0x88u);
                float s_8c = m_ldf32(m, x19 + 0x8cu);
                float s_90 = m_ldf32(m, x19 + 0x90u);
                float s_94 = m_ldf32(m, x19 + 0x94u);
                m_stf32(m, x19 + 0x80u, (s_80 - s_bc) + s_8c);
                m_stf32(m, x19 + 0x84u, s_84 + s_90);
                m_stf32(m, x19 + 0x88u, s_88 + s_94);
                m_st8(m, x19 + 0xdau, (uint8_t)da);
                float ang_f = (float)(int32_t)(int8_t)da * m_ldf32(m, 0x039d641cu);
                c->x[0] = arm_fcvtzu_u64(ang_f);
                t34_call_hle(c, hle_game_0101c360, 0x0101c360ull, 0x014936e8ull);
                float s0   = v_get_f32(c, 0u);
                float s0_2 = s0 + s0;
                float c80  = m_ldf32(m, x19 + 0x80u);
                m_stf32(m, x19 + 0xbcu, s0_2);
                m_stf32(m, x19 + 0x80u, s0_2 + c80);
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x01494960ull, 0x01493704ull);
            }
            break;
        }
        case 19u:
            if (m_ld8(m, x19 + 0xdau) == 0u && m_ld8(m, x19 + 0xdbu) != 0u) {
                c->x[0] = (uint64_t)(x19 + 0x70u);
                c->x[1] = 0x039aad64ull;
                c->x[2] = (uint64_t)(x19 + 0x80u);
                t34_call(c, 0x014aa9f0ull, 0x01493734ull);
            }
            break;
        case 20u:
        case 21u:
        case 22u:
        case 23u:
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x0149a140ull, 0x01493430ull);
            break;
        case 24u:
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x0149a2d0ull, 0x01493748ull);
            break;
        default:
            break;
        }
    }

    if ((m_ld8(m, x19 + 0xd1u) & 0x40u) != 0u) {
        c->x[0] = sp + 8ull;
        t34_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x014935dcull);
        m_st64(m, sp32 + 8u, m_ld64(m, 0x042e2230u) + 0x10ull);
        c->x[8] = sp;
        t34_call(c, 0x014d7c20ull, 0x014935f4ull);
        c->x[0] = sp + 8ull;
        c->x[1] = 0ull;
        c->x[2] = sp;
        c->x[3] = (uint64_t)(x19 + 0x70u);
        t34_call(c, 0x014ad1f0ull, 0x0149360cull);
        m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) & ~0x4000ull);
        c->x[0] = (uint64_t)(x19 + 0x70u);
        t34_call(c, 0x014a0cd0ull, 0x01493620ull);
        c->x[0] = sp + 8ull;
        t34_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x01493628ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 7. 0x014931f0: FieldObjMgr::calcPhase1 (122 insns hot_0_t0_001, 2x/f serial)
//    Runs up to 1000 FieldObj entries via direct hle_game_014933e0 + deferred ring
//    + seasonal animation check + phase-1 secondary entry pass.
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q14 Rank 2: 2-slot 128B active-entry bitset cache for FieldObjMgr::calcPhase1 (0x014931f0),
// keyed by (mem, self_va, scene_epoch) and indexed by [x19+0x174] & 1 (both FieldObjMgr instances).
// Eliminates scanning 2 x 1,000 x 232B = 464 KiB/frame of idle entries on Core 1!
// Full 1,000-slot sweep runs every 30 frames (1 Hz) AND immediately on scene_epoch change,
// cam_cut, sync flag [x19+0x248]&0x80, lim change, FieldObjMgr ring non-empty, or any
// FieldObjSubMgr ring/flag/drop/compaction/timer activity.
typedef struct __attribute__((aligned(64))) T34FieldObjP1Cache {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       self_va;
    uint32_t       scene_epoch;
    uint32_t       last_lim;
    uint32_t       last_fsub_seq;
    uint32_t       last_full_frame;
    uint32_t       clean_sweeps;
    uint32_t       active_bits[32]; // 128 B bitset for Pass 1 (indices 0..1023)
    uint32_t       sec_bits[32];    // 128 B bitset for Pass 2 ([x19+0x174] == 1)
    uint8_t        valid;
    uint8_t        active_any;      // Wave Q16/W: 1 iff any Pass-1 bit set (1-byte atomic)
    uint8_t        sec_any;         // Wave Q16/W: 1 iff any Pass-2 bit set (1-byte atomic)
} T34FieldObjP1Cache;

static T34FieldObjP1Cache s_t34_fo_p1_cache[2];

// Wave Q16 + Wave W + Wave W.6: Strong cross-TU query overriding weak fallback in game_hot_hle_t12_sys.c.
// Uses 1 single ACQUIRE on heap_epoch (pairing with producer's 1 single RELEASE on heap_epoch)
// followed by RELAXED atomic loads for payload fields (ZERO stacked isyncs, 100% TSan/ASan race-free!).
uint32_t t34_fo_p1_has_active_entries(uint32_t x19) {
    uint32_t cur_heap_ep = t34_heap_epoch();
    for (uint32_t s = 0u; s < 2u; s++) {
        const T34FieldObjP1Cache *fo = &s_t34_fo_p1_cache[s];
        uint32_t ep = __atomic_load_n(&fo->heap_epoch, __ATOMIC_ACQUIRE);
        if (ep == cur_heap_ep) {
            uint8_t  val = __atomic_load_n(&fo->valid, __ATOMIC_RELAXED);
            uint32_t sva = __atomic_load_n(&fo->self_va, __ATOMIC_RELAXED);
            if (val != 0u && sva == x19) {
                uint8_t  aa = __atomic_load_n(&fo->active_any, __ATOMIC_RELAXED);
                uint8_t  sa = __atomic_load_n(&fo->sec_any, __ATOMIC_RELAXED);
                uint32_t cs = __atomic_load_n(&fo->clean_sweeps, __ATOMIC_RELAXED);
                return (aa == 0u && sa == 0u && cs < 28u) ? 0u : 1u;
            }
        }
    }
    return 1u;
}

// 3-state FieldObjMgr P1 activity query for game_hot_hle_t12_sys.c:
//   2 = confirmed active fruit/twig/shake entries (or ring just drained) -> instant 30 Hz!
//   0 = confirmed idle cache (< 28 clean sweeps) -> eligible for 10 Hz / 15 Hz
//   1 = unknown / uncached -> default 15 Hz
uint32_t t34_fo_p1_active_state(uint32_t x19) {
    uint32_t cur_heap_ep = t34_heap_epoch();
    for (uint32_t s = 0u; s < 2u; s++) {
        const T34FieldObjP1Cache *fo = &s_t34_fo_p1_cache[s];
        uint32_t ep = __atomic_load_n(&fo->heap_epoch, __ATOMIC_ACQUIRE);
        if (ep == cur_heap_ep) {
            uint32_t sva = __atomic_load_n(&fo->self_va, __ATOMIC_RELAXED);
            if (sva == x19) {
                uint8_t aa = __atomic_load_n(&fo->active_any, __ATOMIC_RELAXED);
                uint8_t sa = __atomic_load_n(&fo->sec_any, __ATOMIC_RELAXED);
                if (aa != 0u || sa != 0u) {
                    return 2u;
                }
                uint8_t  val = __atomic_load_n(&fo->valid, __ATOMIC_RELAXED);
                uint32_t cs  = __atomic_load_n(&fo->clean_sweeps, __ATOMIC_RELAXED);
                if (val != 0u && cs < 28u) {
                    return 0u;
                }
            }
        }
    }
    return 1u;
}

// Exact provenance-verified idle test for hle_game_014933e0 in 0x014931f0 Pass 1:
//   - (ep[0xd0] & 3) == 2 && (ep[0xd1] & 0x40) == 0 -> instant 3-load no-op in 0x014933e0
//   - [x20+0xc4] == 4 -> skipped unconditionally by 0x014931f0 loop
//   - (ep[0xd0] & 1) == 0 && (ep[0xd1] & 0x40) == 0 && st not in active switch cases 0x11f9dc06u -> 0-write no-op
static inline bool t34_fo_entry_needs_p1(const uint8_t *m, uint32_t x20, const uint8_t *ep) {
    uint8_t b_d0 = ep[0xd0u];
    uint8_t b_d1 = ep[0xd1u];
    if (__builtin_expect(((b_d0 & 3u) == 2u) && ((b_d1 & 0x40u) == 0u), 1)) {
        return false;
    }
    if (m_ld32(m, x20 + 0xc4u) == 4u) {
        return false;
    }
    if (((b_d0 & 1u) == 0u) && ((b_d1 & 0x40u) == 0u)) {
        uint32_t st = m_ld32(m, x20 + 0xc8u);
        if (st > 28u || (((1u << st) & 0x11f9dc06u) == 0u)) {
            return false;
        }
    }
    return true;
}

static inline bool t34_fo_external_queues_dirty(const uint8_t *m) {
    if (t34_va_ok(0x042e23d0ull, 8ull)) {
        uint64_t f22_va = m_ld64(m, 0x042e23d0u);
        if (t34_va_ok(f22_va, 2ull) && (m_ld16(m, (uint32_t)f22_va) & 9u) != 0u) {
            return true;
        }
    }
    if (t34_va_ok(0x042d3e60ull, 8ull)) {
        uint64_t g_e60 = m_ld64(m, 0x042d3e60u);
        if (t34_va_ok(g_e60, 8ull)) {
            uint64_t mgr0 = m_ld64(m, (uint32_t)g_e60);
            if (t34_va_ok(mgr0, 0x9154ull)) {
                uint32_t m32 = (uint32_t)mgr0;
                if ((int32_t)m_ld32(m, m32 + 0x9150u) > 0 || (m_ld8(m, m32 + 0x2074u) & 1u) != 0u) {
                    return true;
                }
            }
        }
    }
    uint32_t fsub_ep = __atomic_load_n(&s_t34_fsub_last_x19_ep, __ATOMIC_ACQUIRE);
    uint32_t fsub_va = __atomic_load_n(&s_t34_fsub_last_x19_pub, __ATOMIC_RELAXED);
    if (fsub_va != 0u && fsub_ep == t34_heap_epoch() &&
        t34_va_ok((uint64_t)fsub_va, 0x14428ull)) {
        uint32_t rbase = fsub_va + 0x143c8u;
        if (m_ld32(m, rbase + 0x10u) != 0u || m_ld32(m, rbase + 0x28u) != 0u ||
            m_ld32(m, rbase + 0x40u) != 0u || m_ld32(m, rbase + 0x58u) != 0u) {
            return true;
        }
    }
    return false;
}
#endif

ACNH_HOT void hle_game_014931f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t x21      = x19 + 0x38cb8u;

#ifndef GAME_HOT_HLE_STANDALONE
    bool sync_dirty = ((m_ld32(m, x19 + 0x248u) & 0x80u) != 0u);
    if (sync_dirty) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01493070, 0x01493070ull, 0x01493220ull);
    }
#else
    if ((m_ld32(m, x19 + 0x248u) & 0x80u) != 0u) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01493070, 0x01493070ull, 0x01493220ull);
    }
#endif

    // Pass 1: up to 1000 FieldObj entries (direct-call hle_game_014933e0!)
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t mgr_slot_idx = m_ld32(m, x19 + 0x174u) & 1u;
    T34FieldObjP1Cache *fo_c = &s_t34_fo_p1_cache[mgr_slot_idx];
    uint32_t cur_heap_ep  = t34_heap_epoch();
    uint32_t cur_epoch    = acnh_perf_get_scene_epoch();
    uint32_t cur_frame    = acnh_perf_get_frame_count32();
    uint32_t cur_fsub_seq = __atomic_load_n(&s_t34_fsub_dirty_seq, __ATOMIC_RELAXED);
    bool     fo_dense     = acnh_perf_dense_island_active();
    bool     fo_cam_cut   = acnh_perf_is_cam_cut_cooldown();
    bool     fo_use_bits  = false;
    uint8_t  fo_next_val  = 0u;
    uint8_t  fo_act_any   = 0u;
    uint8_t  fo_sec_any   = 0u;
    {
        uint32_t base_x20 = x19 + 0x278u;
        int32_t  lim_s    = (int32_t)m_ld32(m, x21 + 0x18u);
        uint32_t lim      = (lim_s <= 0) ? 0u : ((lim_s > 0x3e8) ? 0x3e8u : (uint32_t)lim_s);
        bool     q_empty  = (m_ld32(m, x21 + 0x10u) == 0u);
        uint32_t fo_ep    = __atomic_load_n(&fo_c->heap_epoch, __ATOMIC_ACQUIRE);
        uint32_t cur_clean = __atomic_load_n(&fo_c->clean_sweeps, __ATOMIC_RELAXED);
        if (fo_dense && !fo_cam_cut && !sync_dirty && q_empty &&
            cur_frame != 0u &&
            fo_ep == cur_heap_ep &&
            __atomic_load_n(&fo_c->valid, __ATOMIC_RELAXED) != 0u &&
            fo_c->mem == m &&
            __atomic_load_n(&fo_c->self_va, __ATOMIC_RELAXED) == x19 &&
            fo_c->scene_epoch == cur_epoch &&
            fo_c->last_lim == lim &&
            fo_c->last_fsub_seq == cur_fsub_seq &&
            (cur_frame - fo_c->last_full_frame) < 30u &&
            cur_clean < 30u &&
            !t34_fo_external_queues_dirty(m)) {
            fo_use_bits = true;
            fo_next_val = 1u;
        }

        if (fo_use_bits) {
            __atomic_store_n(&fo_c->clean_sweeps, cur_clean + 1u, __ATOMIC_RELAXED);
            for (uint32_t w = 0u; w < 32u; w++) {
                uint32_t bits = fo_c->active_bits[w];
                while (bits != 0u) {
                    uint32_t b   = (uint32_t)__builtin_ctz(bits);
                    bits &= (bits - 1u);
                    uint32_t idx = (w << 5) | b;
                    if (idx >= lim) {
                        fo_c->active_bits[w] &= ~(1u << b);
                        continue;
                    }
                    uint32_t       x20 = base_x20 + idx * 0xe8u;
                    const uint8_t *ep  = m + x20;
                    if (!t34_fo_entry_needs_p1(m, x20, ep)) {
                        fo_c->active_bits[w] &= ~(1u << b);
                        continue;
                    }
                    c->x[0] = (uint64_t)x20;
                    t34_call_hle(c, hle_game_014933e0, 0x014933e0ull, 0x01493248ull);
                    if (!t34_fo_entry_needs_p1(m, x20, ep)) {
                        fo_c->active_bits[w] &= ~(1u << b);
                    }
                    int32_t  nlim_s = (int32_t)m_ld32(m, x21 + 0x18u);
                    uint32_t nlim   = (nlim_s <= 0) ? 0u : ((nlim_s > 0x3e8) ? 0x3e8u : (uint32_t)nlim_s);
                    if (nlim != lim) {
                        if (nlim > lim) {
                            uint32_t       nx20 = base_x20 + lim * 0xe8u;
                            const uint8_t *nep  = m + nx20;
                            for (uint32_t j = lim; j < nlim; j++, nx20 += 0xe8u, nep += 0xe8u) {
                                if (t34_fo_entry_needs_p1(m, nx20, nep)) {
                                    c->x[0] = (uint64_t)nx20;
                                    t34_call_hle(c, hle_game_014933e0, 0x014933e0ull, 0x01493248ull);
                                }
                            }
                        }
                        lim         = nlim;
                        fo_next_val = 0u;
                        fo_use_bits = false;
                    }
                }
            }
        } else {
            // Full 1,000-slot sweep (1 Hz refresh or dirty wake): rebuild 128B active_bits!
            memset(fo_c->active_bits, 0, sizeof(fo_c->active_bits));
            uint32_t       x20 = base_x20;
            const uint8_t *ep  = m + x20;
            for (uint32_t idx = 0u; idx < lim; idx++, x20 += 0xe8u, ep += 0xe8u) {
                if (!t34_fo_entry_needs_p1(m, x20, ep)) {
                    continue;
                }
                c->x[0] = (uint64_t)x20;
                t34_call_hle(c, hle_game_014933e0, 0x014933e0ull, 0x01493248ull);
                if (t34_fo_entry_needs_p1(m, x20, ep)) {
                    fo_c->active_bits[idx >> 5] |= (1u << (idx & 31u));
                }
                lim_s = (int32_t)m_ld32(m, x21 + 0x18u);
                lim   = (lim_s <= 0) ? 0u : ((lim_s > 0x3e8) ? 0x3e8u : (uint32_t)lim_s);
            }
            fo_c->mem             = m;
            fo_c->scene_epoch     = cur_epoch;
            fo_c->last_lim        = lim;
            fo_c->last_fsub_seq   = cur_fsub_seq;
            fo_c->last_full_frame = cur_frame;
            __atomic_store_n(&fo_c->clean_sweeps, 0u, __ATOMIC_RELAXED);
            fo_next_val = (fo_dense && !fo_cam_cut && cur_frame != 0u &&
                           t34_heap_epoch() == cur_heap_ep) ? 1u : 0u;
        }
        uint32_t act_or = 0u;
        for (uint32_t w = 0u; w < 32u; w++) {
            act_or |= fo_c->active_bits[w];
        }
        fo_act_any = (act_or != 0u) ? 1u : 0u;
    }
#else
    {
        uint32_t x20 = x19 + 0x278u;
        for (int64_t x22 = 0; x22 < 0x3e8; x22++, x20 += 0xe8u) {
            int64_t lim = (int64_t)(int32_t)m_ld32(m, x21 + 0x18u);
            if (x22 >= lim) break;
            if (m_ld32(m, x20 + 0xc4u) != 4u) {
                c->x[0] = (uint64_t)x20;
                t34_call_hle(c, hle_game_014933e0, 0x014933e0ull, 0x01493248ull);
            }
        }
    }
#endif

    // Deferred ring-buffer callback drain
    {
        uint64_t qbuf = m_ld64(m, x21);
        if (qbuf != 0ull) {
            int32_t qcnt = (int32_t)m_ld32(m, x21 + 0x10u);
            if (qcnt >= 1) {
#ifndef GAME_HOT_HLE_STANDALONE
                // Ring callback (e.g., tree shake / fruit drop / chop) may activate an entry:
                // invalidate bitset AND mark active_any=1 so the very next frame wakes at 30 Hz!
                fo_next_val = 0u;
                fo_act_any  = 1u;
                fo_use_bits = false;
#endif
                int32_t  cap  = (int32_t)m_ld32(m, x21 + 0x08u);
                int32_t  head = (int32_t)m_ld32(m, x21 + 0x0cu);
                int32_t  wrap = (head < cap) ? 0 : cap;
                int32_t  idx0 = head - wrap;
                uint64_t el0  = (uint64_t)((int64_t)qbuf + ((int64_t)idx0 << 4));
                uint64_t fn0  = m_ld64(m, m_ldp32(m, (uint32_t)el0));
                c->x[0]       = el0;
                t34_call(c, fn0, 0x0149328cull);

                qcnt = (int32_t)m_ld32(m, x21 + 0x10u);
                if (qcnt >= 2) {
                    int32_t w20 = 1;
                    do {
                        int32_t  cap2  = (int32_t)m_ld32(m, x21 + 0x08u);
                        int32_t  head2 = (int32_t)m_ld32(m, x21 + 0x0cu);
                        int32_t  sum   = (int32_t)((uint32_t)w20 + (uint32_t)head2);
                        uint64_t qb2   = m_ld64(m, x21);
                        int32_t  wrap2 = (sum < cap2) ? 0 : cap2;
                        int32_t  idx2  = (int32_t)((uint32_t)w20 + (uint32_t)(head2 - wrap2));
                        uint64_t el2   = (uint64_t)((int64_t)qb2 + ((int64_t)idx2 << 4));
                        uint64_t fn2   = m_ld64(m, m_ldp32(m, (uint32_t)el2));
                        c->x[0]        = el2;
                        t34_call(c, fn2, 0x014932c8ull);
                        qcnt = (int32_t)m_ld32(m, x21 + 0x10u);
                        w20++;
                    } while (w20 < qcnt);
                }
            }
            m_st32(m, x19 + 0x38cc4u, 0u);
            m_st32(m, x21 + 0x10u, 0u);
        }
    }

    // Seasonal anim frame sync
    // Wave Q11 (Cut #8b): 0x014bd270 -> 0x011fd800 is pure read-only calendar date check; skip it
    // cleanly on the secondary FieldObjMgr instance ([x19+0x174] != 0)!
    uint32_t mgr_mode = m_ld32(m, x19 + 0x174u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (mgr_mode == 0u) {
        t34_call_hle(c, hle_game_014bd270, 0x014bd270ull, 0x014932ecull);
        if ((c->x[0] & 1ull) != 0ull) {
#else
    t34_call_hle(c, hle_game_014bd270, 0x014bd270ull, 0x014932ecull);
    if ((c->x[0] & 1ull) != 0ull && mgr_mode == 0u) {
        {
#endif
            uint64_t p60  = m_ld64(m, x19 + 0x60u);
            uint64_t p890 = m_ld64(m, (uint32_t)p60 + 0x890u);
            if (p890 != 0ull) {
                c->x[0] = p60;
                c->x[1] = 0ull;
                t34_call_hle(c, hle_game_01046e10, 0x01046e10ull, 0x01493360ull);
                uint8_t ch0 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
                uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
                if (ch0 != nul) {
                    c->x[0] = p890;
                    c->x[1] = 0ull;
                    t34_call(c, 0x02661d10ull, 0x01493388ull);
                    m_st32(m, m_ldp32(m, 0x042e2258u), v_get_u32(c, 0u));
                }

                c->x[0] = m_ld64(m, x19 + 0x60u);
                c->x[1] = 1ull;
                t34_call_hle(c, hle_game_01046e10, 0x01046e10ull, 0x014933a0ull);
                uint8_t ch1 = m_ld8(m, m_ldp32(m, (uint32_t)c->x[0] + 8u));
                if (ch1 != nul) {
                    c->x[0] = p890;
                    c->x[1] = 1ull;
                    t34_call(c, 0x02661d10ull, 0x014933bcull);
                    m_st32(m, m_ldp32(m, 0x042e2258u), v_get_u32(c, 0u));
                }
            }
        }
    }

    // Pass 2: secondary entry update when [x19+0x174] == 1
    if (m_ld32(m, x19 + 0x174u) == 1u) {
        uint32_t base_ent = x19 + 0x278u;
#ifndef GAME_HOT_HLE_STANDALONE
        int32_t  lim_s = (int32_t)m_ld32(m, x21 + 0x18u);
        uint32_t lim   = (lim_s <= 0) ? 0u : ((lim_s > 0x3e8) ? 0x3e8u : (uint32_t)lim_s);
        if (fo_use_bits) {
            for (uint32_t w = 0u; w < 32u; w++) {
                uint32_t bits = fo_c->sec_bits[w];
                while (bits != 0u) {
                    uint32_t b   = (uint32_t)__builtin_ctz(bits);
                    bits &= (bits - 1u);
                    uint32_t idx = (w << 5) | b;
                    if (idx >= lim) {
                        fo_c->sec_bits[w] &= ~(1u << b);
                        continue;
                    }
                    uint32_t       entry = base_ent + idx * 0xe8u;
                    const uint8_t *ep    = m + entry;
                    if ((ep[0xd3u] & 4u) == 0u || m_ld32(m, entry + 0xc4u) == 4u) {
                        fo_c->sec_bits[w] &= ~(1u << b);
                        continue;
                    }
                    c->x[0] = (uint64_t)entry;
                    t34_call_hle(c, hle_game_014937b0, 0x014937b0ull, 0x0149332cull);
                    if ((ep[0xd3u] & 4u) == 0u || m_ld32(m, entry + 0xc4u) == 4u) {
                        fo_c->sec_bits[w] &= ~(1u << b);
                    }
                    lim_s = (int32_t)m_ld32(m, x21 + 0x18u);
                    lim   = (lim_s <= 0) ? 0u : ((lim_s > 0x3e8) ? 0x3e8u : (uint32_t)lim_s);
                }
            }
        } else {
            memset(fo_c->sec_bits, 0, sizeof(fo_c->sec_bits));
            uint32_t       entry = base_ent;
            const uint8_t *ep    = m + entry;
            for (uint32_t idx = 0u; idx < lim; idx++, entry += 0xe8u, ep += 0xe8u) {
                if (__builtin_expect((ep[0xd3u] & 4u) == 0u, 1)) continue;
                if (m_ld32(m, entry + 0xc4u) == 4u) continue;
                c->x[0] = (uint64_t)entry;
                t34_call_hle(c, hle_game_014937b0, 0x014937b0ull, 0x0149332cull);
                if ((ep[0xd3u] & 4u) != 0u && m_ld32(m, entry + 0xc4u) != 4u) {
                    fo_c->sec_bits[idx >> 5] |= (1u << (idx & 31u));
                }
                lim_s = (int32_t)m_ld32(m, x21 + 0x18u);
                lim   = (lim_s <= 0) ? 0u : ((lim_s > 0x3e8) ? 0x3e8u : (uint32_t)lim_s);
            }
            fo_c->last_lim = lim;
        }
        uint32_t sec_or = 0u;
        for (uint32_t w = 0u; w < 32u; w++) {
            sec_or |= fo_c->sec_bits[w];
        }
        fo_sec_any = (sec_or != 0u) ? 1u : 0u;
#else
        uint32_t entry = base_ent;
        for (int64_t x20 = 0; x20 < 0x3e8; x20++, entry += 0xe8u) {
            int64_t lim = (int64_t)(int32_t)m_ld32(m, x21 + 0x18u);
            if (x20 >= lim) break;
            if (m_ld32(m, entry + 0xc4u) != 4u) {
                c->x[0] = (uint64_t)entry;
                t34_call_hle(c, hle_game_014937b0, 0x014937b0ull, 0x0149332cull);
            }
        }
#endif
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave W.6: Publish all updated cache payload fields via relaxed atomic stores followed by
    // ONE single RELEASE store to heap_epoch (collapses up to 9 stacked Espresso syncs -> 1!).
    __atomic_store_n(&fo_c->self_va, x19, __ATOMIC_RELAXED);
    __atomic_store_n(&fo_c->active_any, fo_act_any, __ATOMIC_RELAXED);
    __atomic_store_n(&fo_c->sec_any, fo_sec_any, __ATOMIC_RELAXED);
    __atomic_store_n(&fo_c->valid, fo_next_val, __ATOMIC_RELAXED);
    __atomic_store_n(&fo_c->heap_epoch, cur_heap_ep, __ATOMIC_RELEASE);
#endif

    c->x[30] = saved_lr;
}

// ============================================================================
// 8. 0x01dc63d0 (+ 1-insn thunk 0x01dc63c0): PlayerCameraVisMgr::calcPhase1
//    Unified native C implementation of 0x01dc63d0..0x01dc6ca0 (220i hot_0_t0_000
//    + 221i COLD tail 0x01dc68f4, 1x/f serial!).
// ============================================================================
static inline void t34_01dc63d0_rtti_check(Cpu *c, uint64_t obj,
                                           uint32_t guard_got, uint32_t ti_got,
                                           uint64_t ti_val, uint32_t ok_flag_va,
                                           uint64_t lr_acq, uint64_t lr_rel,
                                           uint64_t lr_vfn) {
    uint8_t *m = c->mem;
    if (obj == 0ull) return;
    uint32_t g_ptr = m_ldp32(m, guard_got);
    if ((t34_ldarb(m, g_ptr) & 1u) == 0u) {
        c->x[0] = (uint64_t)g_ptr;
        t34_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, ti_got), ti_val);
            c->x[0] = (uint64_t)g_ptr;
            t34_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
    uint64_t fn20 = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x20u);
    c->x[0]       = obj;
    c->x[1]       = m_ld64(m, ti_got);
    t34_call(c, fn20, lr_vfn);
    if ((c->x[0] & 1ull) == 0ull) {
        m_st8(m, ok_flag_va, 0u);
    }
}

static inline uint32_t t34_01dc63d0_read_param_u32(Cpu *c, uint32_t off,
                                                   uint64_t lr_get, uint64_t lr_vfn) {
    const uint8_t *m = c->mem;
    t34_call(c, 0x01e6fb50ull, lr_get);
    uint64_t obj = c->x[0] + (uint64_t)off;
    uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0xf0u);
    c->x[0]      = obj;
    t34_call(c, fn, lr_vfn);
    return m_ld32(m, (uint32_t)c->x[0]);
}

ACNH_HOT void hle_game_01dc63d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x190ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];

    t34_call_hle(c, hle_game_017bfcd0, 0x017bfcd0ull, 0x01dc6408ull);
    uint32_t w20 = (uint32_t)c->x[0];

    // x29 - 0xa8 = sp + 0xd8; x29 - 0xb8 = sp + 0xc8
    c->x[8] = sp + 0xd8ull;
    t34_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x01dc6414ull);
#ifndef GAME_HOT_HLE_STANDALONE
    m_st8(m, sp32 + 0xc8u, 0xffu);
    m_st32(m, sp32 + 0xccu, 7u);
    m_st8(m, sp32 + 0xd0u, 1u);
#else
    c->x[8] = sp + 0xc8ull;
    t34_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x01dc641cull);
#endif

    m_st32(m, sp32 + 0x40u, m_ld32(m, x19 + 0x230u));
    c->x[0] = sp + 0xb8ull;
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = sp + 0x40ull;
    c->x[3] = 0ull;
    t34_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dc643cull);

    t34_01dc63d0_rtti_check(c, m_ld64(m, sp32 + 0xb8u),
                            0x042d1d70u, 0x042d1d78u,
                            m_ld64(m, 0x042d1620u) + 0x10ull,
                            sp32 + 0xc2u,
                            0x01dc6898ull, 0x01dc68c0ull, 0x01dc646cull);

    uint32_t w22 = t34_01dc63d0_read_param_u32(c, 0x2230u, 0x01dc6478ull, 0x01dc6490ull);

    uint32_t w23;
    if ((w20 & 1u) != 0u) {
        w23 = 1u;
    } else {
        m_st32(m, sp32 + 0x40u, 0x13u);
        c->x[0] = sp + 0x40ull;
        t34_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01dc6730ull);
        w23 = (uint32_t)c->x[0];
    }

    int      did_active = 0;
    uint64_t lock_b8    = m_ld64(m, sp32 + 0xb8u);
    if (lock_b8 != 0ull && m_ld8(m, sp32 + 0xc0u) != 0u && m_ld8(m, sp32 + 0xc2u) != 0u) {
        c->x[0] = lock_b8;
        t34_call(c, 0x01133b10ull, 0x01dc64b8ull);
        m_st32(m, sp32 + 0xb0u, (uint32_t)c->x[0]);

        m_st32(m, sp32 + 0x40u, m_ld32(m, x19 + 0x230u));
        c->x[0] = sp + 0xa0ull;
        c->x[1] = sp + 0xb0ull;
        c->x[2] = sp + 0x40ull;
        c->x[3] = 0ull;
        t34_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x01dc64d8ull);

        t34_01dc63d0_rtti_check(c, m_ld64(m, sp32 + 0xa0u),
                                0x042d1dd8u, 0x042d1de0u,
                                m_ld64(m, 0x042d1620u) + 0x10ull,
                                sp32 + 0xaau,
                                0x01dc6c74ull, 0x01dc6c9cull, 0x01dc6508ull);

        uint64_t lock_a0 = m_ld64(m, sp32 + 0xa0u);
        if (lock_a0 != 0ull && m_ld8(m, sp32 + 0xa8u) != 0u && m_ld8(m, sp32 + 0xaau) != 0u) {
            uint32_t a0_32 = (uint32_t)lock_a0;
            m_st32(m, sp32 + 0x1cu, w22);
            m_st64(m, sp32 + 0x90u, m_ld64(m, a0_32 + 0x2a8u));
            m_st32(m, sp32 + 0x98u, m_ld32(m, a0_32 + 0x2b0u));
            c->x[0] = sp + 0x90ull;
            c->x[1] = 0ull;
            c->x[2] = 0ull;
            v_set_u32_zero_hi(c, 0u, 0u);
            t34_call_hle(c, hle_game_017bccf0, 0x017bccf0ull, 0x01dc6554ull);
            m_st32(m, sp32 + 0x94u, v_get_u32(c, 0u));

            float s10 = u32_to_f32(t34_01dc63d0_read_param_u32(c, 0x21a0u, 0x01dc655cull, 0x01dc6574ull));
            float s9c = u32_to_f32(t34_01dc63d0_read_param_u32(c, 0x21d0u, 0x01dc657cull, 0x01dc6594ull));

            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
            c->x[1] = 0ull;
            t34_call(c, 0x01795640ull, 0x01dc65acull);
            uint64_t x21_cam = c->x[0];

            // Scan players for bit 0x18 flag
            c->x[8] = sp + 0x40ull;
            t34_call(c, 0x01e66a20ull, 0x01dc65b8ull);
            c->x[8] = sp + 0x80ull;
            t34_call(c, 0x01e66a40ull, 0x01dc65c0ull);

            t34_player_id_copy(m, sp32 + 0x58u, sp32 + 0x40u);
            m_st8(m, sp32 + 0x60u, m_ld8(m, sp32 + 0x48u));
            m_st32(m, sp32 + 0x5cu, m_ld32(m, sp32 + 0x44u));

            c->x[0] = sp + 0x58ull;
            c->x[1] = sp + 0x80ull;
            t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc65e8ull);
            uint32_t w24 = 0u;
            while ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x58ull;
                t34_call(c, 0x01e70590ull, 0x01dc6600ull);
                m_st32(m, sp32 + 0x30u, 0x18u);
                if ((m_ld32(m, (uint32_t)c->x[0]) & (1u << 0x18)) != 0u) {
                    w24 = 1u;
                    break;
                }
                c->x[0] = sp + 0x58ull;
                t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x01dc6630ull);
                c->x[0] = sp + 0x58ull;
                c->x[1] = sp + 0x80ull;
                t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc663cull);
            }

            if (x21_cam != 0ull) {
                did_active = 1;
                float s11 = u32_to_f32(t34_01dc63d0_read_param_u32(c, 0x2140u, 0x01dc664cull, 0x01dc6664ull));
                float s12 = u32_to_f32(t34_01dc63d0_read_param_u32(c, 0x2170u, 0x01dc666cull, 0x01dc6684ull));

                c->x[0] = m_ld64(m, 0x042d1c88u);
                t34_call(c, 0x017c97b0ull, 0x01dc6694ull);
                m_st32(m, sp32 + 0x14u, (uint32_t)c->x[0]);

                uint32_t zvec = m_ldp32(m, 0x042d06b0u);
                m_st64(m, sp32 + 0x80u, m_ld64(m, zvec));
                m_st32(m, sp32 + 0x88u, m_ld32(m, zvec + 8u));
                m_stf32(m, sp32 + 0x8cu, s11);

                t34_player_id_copy(m, sp32 + 0x70u, sp32 + 0xd8u);
                m_st8(m, sp32 + 0x78u, m_ld8(m, sp32 + 0xe0u));
                m_st32(m, sp32 + 0x74u, m_ld32(m, sp32 + 0xdcu));

                c->x[0] = sp + 0x70ull;
                c->x[1] = sp + 0xc8ull;
                t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc66dcull);

                if ((c->x[0] & 1ull) != 0ull) {
                    m_st32(m, sp32 + 0x2cu, w23 | w24);
                    m_st32(m, sp32 + 0x10u, w24 ^ 1u);
                    m_st32(m, sp32 + 0x18u, 0u);
                    const float    s12_top = s11 + s12;
                    const float    s13_dif = s9c - s10;
                    const float    s14_20  = 20.0f;
                    const uint64_t ti_plr  = m_ld64(m, 0x042d2610u) + 0x10ull;
                    m_st64(m, sp32 + 8u, ti_plr);

                    // 0x01dc68f4..0x01dc6c58 loop body
                    for (;;) {
                        t34_player_id_copy(m, sp32 + 0x68u, sp32 + 0x70u);
                        c->x[0] = sp + 0x68ull;
                        t34_call_hle(c, hle_game_01e6f120, 0x01e6f120ull, 0x01dc6908ull);
                        m_st32(m, sp32 + 0x40u, (uint32_t)c->x[0]);

                        c->x[0] = sp + 0x58ull;
                        c->x[1] = sp + 0x40ull;
                        c->x[2] = 0ull;
                        t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dc691cull);

                        t34_01dc63d0_rtti_check(c, m_ld64(m, sp32 + 0x58u),
                                                0x042d25f0u, 0x042d25f8u,
                                                ti_plr, sp32 + 0x61u,
                                                0x01dc68d0ull, 0x01dc68f0ull, 0x01dc694cull);

                        uint64_t p_act = m_ld64(m, sp32 + 0x58u);
                        if (p_act == 0ull || m_ld8(m, sp32 + 0x60u) == 0u || m_ld8(m, sp32 + 0x61u) == 0u) {
                            v_set_u32_zero_hi(c, 0u, 0u);
                            c->x[0] = sp + 0x68ull;
                            c->x[1] = 0ull;
                            t34_call(c, 0x01e70cb0ull, 0x01dc69acull);
                        } else {
                            uint32_t xf0  = m_ldp32(m, (uint32_t)p_act + 0x68u);
                            float    s15  = m_ldf32(m, xf0 + 0x27cu);
                            float    s9_z = m_ldf32(m, xf0 + 0x280u);

                            uint32_t w26 = 0u;
                            t34_call(c, 0x011d8d80ull, 0x01dc697cull);
                            if ((uint32_t)c->x[0] == 1u) {
                                t34_call_hle(c, hle_game_017bfcd0, 0x017bfcd0ull, 0x01dc6988ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    c->x[0] = m_ld64(m, sp32 + 0x58u);
                                    t34_call(c, 0x01dd5b30ull, 0x01dc6994ull);
                                    w26 = (uint32_t)c->x[0];
                                }
                            }

                            m_st32(m, sp32 + 0x40u, 0u);
                            m_stf32(m, sp32 + 0x44u, s11);
                            m_st64(m, sp32 + 0x48u, 0ull);
                            m_stf32(m, sp32 + 0x50u, s12_top);
                            m_st32(m, sp32 + 0x54u, 0u);

                            uint32_t w27 = 1u;
                            for (uint32_t pt = 0u; pt < 2u; pt++) {
                                float    ox  = 0.0f;
                                float    oy  = (pt == 0u) ? s11 : s12_top;
                                float    oz  = 0.0f;
                                uint32_t xfi = m_ldp32(m, m_ldp32(m, sp32 + 0x58u) + 0x68u);
                                m_stf32(m, sp32 + 0x80u, m_ldf32(m, xfi + 0x278u) + ox);
                                m_stf32(m, sp32 + 0x84u, m_ldf32(m, xfi + 0x27cu) + oy);
                                m_stf32(m, sp32 + 0x88u, m_ldf32(m, xfi + 0x280u) + oz);
                                m_st64(m, sp32 + 0x30u, m_ld64(m, sp32 + 0x80u));
                                m_st64(m, sp32 + 0x38u, m_ld64(m, sp32 + 0x88u));

                                c->x[0] = sp + 0x80ull;
                                t34_call_hle(c, hle_game_0173ca90, 0x0173ca90ull, 0x01dc6a28ull);
                                m_st32(m, sp32 + 0x30u, v_get_u32(c, 0u));
                                m_st32(m, sp32 + 0x34u, v_get_u32(c, 1u));
                                m_st32(m, sp32 + 0x38u, v_get_u32(c, 2u));

                                v_set_u32_zero_hi(c, 0u, m_ld32(m, sp32 + 0x3cu));
                                c->x[0] = x21_cam;
                                c->x[1] = sp + 0x30ull;
                                t34_call_hle(c, hle_game_01047660, 0x01047660ull, 0x01dc6a40ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    w27 &= ~1u;
                                    break;
                                }
                            }

                            if ((w20 & 1u) != 0u) {
                                float cam_y = m_ldf32(m, sp32 + 0x94u);
                                float cam_z = m_ldf32(m, sp32 + 0x98u);
                                float dz    = cam_z - s9_z;
                                float lim   = s10;
                                if (!(s15 < cam_y)) {
                                    lim = s10 + (s13_dif * ((s15 - cam_y) / s14_20));
                                }
                                if (dz > lim) {
                                    float    adj_z = cam_z - lim;
                                    uint32_t old27 = w27;
                                    w27 |= 2u;
                                    if (old27 == 0u) {
                                        s9_z = adj_z;
                                    }
                                }
                            }

                            uint64_t p_act2 = m_ld64(m, sp32 + 0x58u);
                            uint32_t w23_fl = m_ld32(m, (uint32_t)p_act2 + 0xefcu);
                            m_st32(m, sp32 + 0x40u, 0u);
                            c->x[0] = p_act2;
                            t34_call_hle(c, hle_game_01dd5bf0, 0x01dd5bf0ull, 0x01dc6aa8ull);
                            uint32_t w25   = (uint32_t)c->x[0];
                            m_st32(m, sp32 + 0x30u, w25);
                            uint32_t w22_z = m_ld32(m, sp32 + 0x40u);

                            c->x[8] = sp + 0x30ull;
                            t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01dc6abcull);
                            c->x[0] = sp + 0x30ull;
                            t34_call(c, 0x011f2800ull, 0x01dc6ac4ull);
                            uint32_t st40 = (uint32_t)c->x[0];
                            m_st32(m, sp32 + 0x40u, st40);

                            uint32_t w28;
                            if (st40 != 0x11u) {
                                c->x[0] = sp + 0x30ull;
                                c->x[1] = 0ull;
                                t34_call(c, 0x011f1ef0ull, 0x01dc6ae0ull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    w28 = 1u;
                                } else {
                                    t34_call(c, 0x01e810f0ull, 0x01dc6af0ull);
                                    w28 = (uint32_t)c->x[0];
                                }
                            } else {
                                t34_call(c, 0x01e810f0ull, 0x01dc6af0ull);
                                w28 = (uint32_t)c->x[0];
                            }

                            v_setf32_zero_hi(c, 0u, s9_z);
                            c->x[0] = sp + 0x68ull;
                            c->x[1] = (uint64_t)w27;
                            t34_call(c, 0x01e70cb0ull, 0x01dc6b04ull);

                            if ((m_ld32(m, sp32 + 0x2cu) & 1u) != 0u) {
                                uint32_t any = w24 | w26 | ((w27 != 0u) ? 1u : 0u);
                                if ((any & 1u) == 0u) {
                                    m_st32(m, m_ldp32(m, sp32 + 0x58u) + 0x1630u, 0u);
                                } else {
                                    uint32_t no_b27 = ((w23_fl & 0x08000000u) == 0u) ? 1u : 0u;
                                    uint32_t cur_cnt;
                                    if ((w26 & 1u) != 0u && no_b27 == 0u) {
                                        cur_cnt = m_ld32(m, sp32 + 0x1cu);
                                        m_st32(m, m_ldp32(m, sp32 + 0x58u) + 0x1630u, cur_cnt);
                                    } else {
                                        uint32_t cond  = ((w25 == w22_z) ? 1u : 0u) | (~w28) | no_b27;
                                        uint32_t p58_b = m_ldp32(m, sp32 + 0x58u);
                                        if ((cond & 1u) == 0u) {
                                            cur_cnt = 0u;
                                            m_st32(m, p58_b + 0x1630u, 0u);
                                        } else {
                                            cur_cnt          = m_ld32(m, p58_b + 0x1630u);
                                            uint32_t lim_cnt = m_ld32(m, sp32 + 0x1cu);
                                            if (cur_cnt < lim_cnt) {
                                                cur_cnt = ((w23_fl & 0x08000000u) != 0u) ? (cur_cnt + 1u) : lim_cnt;
                                                m_st32(m, p58_b + 0x1630u, cur_cnt);
                                            } else if (((w28 | m_ld32(m, sp32 + 0x10u)) & 1u) == 0u) {
                                                cur_cnt++;
                                                m_st32(m, p58_b + 0x1630u, cur_cnt);
                                            }
                                        }
                                    }

                                    if (((m_ld32(m, sp32 + 0x14u) | m_ld32(m, sp32 + 0x18u)) & 1u) == 0u) {
                                        if (cur_cnt >= m_ld32(m, sp32 + 0x1cu)) {
                                            c->x[0] = (uint64_t)x19;
                                            c->x[1] = sp + 0x68ull;
                                            c->x[2] = (uint64_t)m_ld32(m, sp32 + 0x10u);
                                            t34_call(c, 0x01dc6d00ull, 0x01dc6be4ull);
                                            if ((c->x[0] & 1ull) != 0ull) {
                                                c->x[0] = sp + 0x68ull;
                                                t34_call(c, 0x01e70590ull, 0x01dc6bf0ull);
                                                uint32_t bm = (uint32_t)c->x[0];
                                                m_st32(m, sp32 + 0x40u, 0x18u);
                                                m_st32(m, bm, m_ld32(m, bm) & ~(1u << 0x18));
                                                m_st32(m, sp32 + 0x18u, 1u);
                                            } else {
                                                m_st32(m, sp32 + 0x18u, 0u);
                                            }
                                        } else {
                                            m_st32(m, sp32 + 0x18u, 0u);
                                        }
                                    }
                                }
                            }
                        }

#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = sp + 0x58ull;
                        t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dc6c44ull);
#endif
                        c->x[0] = sp + 0x70ull;
                        t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x01dc6c4cull);
                        c->x[0] = sp + 0x70ull;
                        c->x[1] = sp + 0xc8ull;
                        t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc6c58ull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            break;
                        }
                    }
                }
            }
        }
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 0xa0ull;
        t34_call(c, 0x01040040ull, did_active ? 0x01dc6c64ull : 0x01dc6748ull);
#endif
    }

    // Fallback clear path when camera handle/frustum unavailable
    if (!did_active) {
        t34_player_id_copy(m, sp32 + 0xa0u, sp32 + 0xd8u);
        m_st8(m, sp32 + 0xa8u, m_ld8(m, sp32 + 0xe0u));
        m_st32(m, sp32 + 0xa4u, m_ld32(m, sp32 + 0xdcu));

        c->x[0] = sp + 0xa0ull;
        c->x[1] = sp + 0xc8ull;
        t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc6770ull);
        if ((c->x[0] & 1ull) != 0ull) {
            const uint64_t ti_plr = m_ld64(m, 0x042d2610u) + 0x10ull;
            for (;;) {
                t34_player_id_copy(m, sp32 + 0x58u, sp32 + 0xa0u);
                v_set_u32_zero_hi(c, 0u, 0u);
                c->x[0] = sp + 0x58ull;
                c->x[1] = 0ull;
                t34_call(c, 0x01e70cb0ull, 0x01dc67d0ull);

                c->x[0] = sp + 0x58ull;
                t34_call_hle(c, hle_game_01e6f120, 0x01e6f120ull, 0x01dc67d8ull);
                m_st32(m, sp32 + 0x80u, (uint32_t)c->x[0]);

                c->x[0] = sp + 0x40ull;
                c->x[1] = sp + 0x80ull;
                c->x[2] = 0ull;
                t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dc67ecull);

                t34_01dc63d0_rtti_check(c, m_ld64(m, sp32 + 0x40u),
                                        0x042d25f0u, 0x042d25f8u,
                                        ti_plr, sp32 + 0x49u,
                                        0x01dc67a0ull, 0x01dc67b0ull, 0x01dc6810ull);

                uint64_t p40 = m_ld64(m, sp32 + 0x40u);
                if (p40 != 0ull && m_ld8(m, sp32 + 0x48u) != 0u && m_ld8(m, sp32 + 0x49u) != 0u) {
                    m_st32(m, (uint32_t)p40 + 0x1630u, 0u);
                }

#ifdef GAME_HOT_HLE_STANDALONE
                c->x[0] = sp + 0x40ull;
                t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dc683cull);
#endif
                c->x[0] = sp + 0xa0ull;
                t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x01dc6844ull);
                c->x[0] = sp + 0xa0ull;
                c->x[1] = sp + 0xc8ull;
                t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x01dc6850ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    break;
                }
            }
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 0xb8ull;
    t34_call(c, 0x01040040ull, 0x01dc685cull);
#endif
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave G (G5) — Fish P1 COLD Monster Pack (7 PCs)
//   0x015866e0, 0x01587610, 0x01586bd0, 0x01585800, 0x01587980, 0x01585970, 0x01585630
// ============================================================================

// Shared helper for the Fish RTTI guard at 0x042e4cb8 / 0x042e4cc0 -> 0x042d1620+0x10
static inline void t34_fish_rtti_check(Cpu *c, uint64_t obj, uint32_t ok_flag_va,
                                       uint64_t lr_acq, uint64_t lr_rel, uint64_t lr_vfn) {
    t34_01dc63d0_rtti_check(c, obj, 0x042e4cb8u, 0x042e4cc0u,
                            m_ld64(c->mem, 0x042d1620u) + 0x10ull,
                            ok_flag_va, lr_acq, lr_rel, lr_vfn);
}

// 9. 0x015866e0: Fish param / RTTI getter (69 insns COLD)
ACNH_HOT void hle_game_015866e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t p48 = m_ldp32(m, (uint32_t)c->x[0] + 0x48u);
    uint64_t x19 = m_ld64(m, p48 + 0x258u);

    uint32_t g1 = m_ldp32(m, 0x042e4e10u);
    if (__builtin_expect((t34_ldarb(m, g1) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)g1;
        t34_call(c, 0x0320e3e0ull, 0x01586760ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x042e4e18u), m_ld64(m, 0x042d23f8u) + 0x10ull);
            c->x[0] = (uint64_t)g1;
            t34_call(c, 0x0320e3f0ull, 0x01586788ull);
        }
    }

    int ok = 0;
    if (x19 != 0ull) {
        uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x10u);
        c->x[0]       = x19;
        c->x[1]       = m_ld64(m, 0x042e4e18u);
        t34_call(c, fn10, 0x01586724ull);
        ok = ((c->x[0] & 1ull) != 0ull);
    }

    if (!ok) {
        x19 = 0x044625d0ull;
        if (__builtin_expect((t34_ldarb(m, 0x04463480u) & 1u) == 0u, 0)) {
            c->x[0] = 0x04463480ull;
            t34_call(c, 0x0320e3e0ull, 0x0158679cull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, sp32 + 0u, m_ld64(m, 0x042d0668u) + 0x10ull);
                m_st64(m, sp32 + 8u, 0x039ba4b5ull);
                c->x[0] = x19;
                c->x[1] = sp;
                t34_call(c, 0x015ad4e0ull, 0x015867ccull);
                c->x[0] = m_ld64(m, 0x042e4e20u);
                c->x[1] = x19;
                c->x[2] = 0x0401c000ull;
                t34_call(c, 0x010001c0ull, 0x015867e4ull);
                c->x[0] = 0x04463480ull;
                t34_call(c, 0x0320e3f0ull, 0x015867f0ull);
            }
        }
    }

    c->x[0]  = x19;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 10. 0x01587610: Fish remote/local status query (65 insns COLD)
ACNH_HOT void hle_game_01587610(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x0_in = (uint32_t)c->x[0];
    uint32_t x20   = (uint32_t)c->x[1];
    uint32_t x19   = (uint32_t)c->x[2];
    uint32_t retv  = 0u;

    c->x[0] = sp + 0x10ull;
    c->x[1] = (uint64_t)(x0_in + 0x464u);
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01587638ull);

    uint64_t obj = m_ld64(m, sp32 + 0x10u);
    if (obj != 0ull) {
        t34_fish_rtti_check(c, obj, sp32 + 0x19u, 0x015876dcull, 0x0158770cull, 0x01587664ull);
        uint64_t p = m_ld64(m, sp32 + 0x10u);
        if (p != 0ull && m_ld8(m, sp32 + 0x18u) != 0u && m_ld8(m, sp32 + 0x19u) != 0u) {
            c->x[0] = p;
            t34_call(c, 0x015aaef0ull, 0x01587688ull);
            m_st8(m, x20, (uint8_t)(c->x[0] & 1ull));

            c->x[0] = m_ld64(m, sp32 + 0x10u);
            t34_call(c, 0x015ab6e0ull, 0x01587698ull);
            m_st8(m, x19, (uint8_t)(c->x[0] & 1ull));
            retv = 1u;
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 0x10ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x015876b4ull);
#endif

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 11. 0x01586bd0: Fish bobber detection loop across 8 players (315 insns COLD)
ACNH_HOT void hle_game_01586bd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t retv = 0u;

    c->x[0] = sp + 0x40ull;
    c->x[1] = (uint64_t)(x19 + 0x464u);
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01586c08ull);

    uint64_t obj = m_ld64(m, sp32 + 0x40u);
    if (obj != 0ull) {
        t34_fish_rtti_check(c, obj, sp32 + 0x49u, 0x01587084ull, 0x015870acull, 0x01586c38ull);
        uint64_t p = m_ld64(m, sp32 + 0x40u);
        if (p != 0ull && m_ld8(m, sp32 + 0x48u) != 0u && m_ld8(m, sp32 + 0x49u) != 0u) {
            c->x[0] = p;
            t34_call(c, 0x015ab6f0ull, 0x01586c5cull);
            if ((c->x[0] & 1ull) == 0ull) {
                uint64_t x21 = m_ld64(m, m_ldp32(m, 0x042d3d20u));
                if (x21 != 0ull) {
                    c->x[0] = m_ld64(m, sp32 + 0x40u);
                    t34_call(c, 0x015ab670ull, 0x01586c78ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        uint32_t x26      = m_ldp32(m, 0x042e4e28u);
                        uint64_t str_vt   = m_ld64(m, 0x042d0668u) + 0x10ull;
                        float    s9       = m_ldf32(m, 0x039d5e24u);
                        uint32_t hit_x20  = 0u;
                        int      found    = 0;

                        m_st64(m, sp32, str_vt);
                        for (uint32_t w25 = 0u; w25 < 8u; w25++) {
                            uint32_t x20 = x26 + w25;
                            t34_player_id_copy(m, sp32 + 0x38u, x20);

                            c->x[0] = x21;
                            c->x[1] = sp + 0x38ull;
                            t34_call(c, 0x010ab1b0ull, 0x01586cc8ull);
                            uint64_t x24 = c->x[0];

                            t34_call(c, 0x010aab90ull, 0x01586cd0ull);
                            if ((c->x[0] & 1ull) == 0ull) {
                                continue;
                            }

                            c->x[0] = x24;
                            t34_call(c, 0x010aaf00ull, 0x01586cdcull);
                            uint32_t pos = (uint32_t)c->x[0];
                            m_st32(m, x19 + 0x3f0u, m_ld32(m, pos + 0u));
                            m_st32(m, x19 + 0x3f4u, m_ld32(m, pos + 4u));
                            m_st32(m, x19 + 0x3f8u, m_ld32(m, pos + 8u));

                            c->x[0] = (uint64_t)x19;
                            t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, 0x01586cfcull);
                            int64_t  idx   = (int64_t)(int32_t)m_ld32(m, x19 + 0x304u);
                            uint64_t arr   = m_ld64(m, (uint32_t)c->x[0] + 0x6e0u);
                            uint64_t p_sub = m_ld64(m, (uint32_t)(arr + (uint64_t)(idx << 3)));
                            uint64_t fn_f0 = m_ld64(m, m_ldp32(m, (uint32_t)p_sub) + 0xf0u);
                            c->x[0]        = p_sub;
                            t34_call(c, fn_f0, 0x01586d14ull);
                            float y_off = m_ldf32(m, (uint32_t)c->x[0]);
                            float y_adj = m_ldf32(m, x19 + 0x3f4u) - y_off;
                            m_stf32(m, x19 + 0x3f4u, y_adj);

                            v_setf32_zero_hi(c, 0u, m_ldf32(m, x19 + 0x3f0u));
                            v_setf32_zero_hi(c, 1u, y_adj);
                            v_setf32_zero_hi(c, 2u, m_ldf32(m, x19 + 0x3f8u));
                            c->x[0] = 2ull;
                            t34_call(c, 0x015e3190ull, 0x01586d34ull);
                            if ((c->x[0] & 1ull) == 0ull) {
                                continue;
                            }

                            float dx = m_ldf32(m, x19 + 0x38cu) - m_ldf32(m, x19 + 0x3f0u);
                            float dz = m_ldf32(m, x19 + 0x394u) - m_ldf32(m, x19 + 0x3f8u);
                            float d2 = (dx * dx) + (dz * dz);
                            float s8 = sqrtf(d2);
                            if (__builtin_expect(isnan(s8), 0)) {
                                v_setf32_zero_hi(c, 0u, d2);
                                t34_call(c, 0x0320e570ull, 0x01586d6cull);
                                s8 = v_get_f32(c, 0u);
                            }

                            c->x[8] = sp + 0x30ull;
                            c->x[0] = (uint64_t)(x19 + 0x38cu);
                            c->x[1] = (uint64_t)(x19 + 0x3f0u);
                            t34_call(c, 0x0101c780ull, 0x01586d80ull);

                            m_st32(m, sp32 + 0x2cu, m_ld32(m, x19 + 0x418u));
                            float ang0 = (float)m_ld32(m, sp32 + 0x30u) * s9;
                            float ang1 = (float)m_ld32(m, x19 + 0x39cu) * s9;
                            v_setf32_zero_hi(c, 0u, ang0);
                            v_setf32_zero_hi(c, 1u, ang1);
                            c->x[0] = sp + 0x2cull;
                            t34_call(c, 0x0101c6a0ull, 0x01586da8ull);

                            if (!(s8 <= m_ldf32(m, x19 + 0x414u))) {
                                continue;
                            }
                            float ad   = m_ldf32(m, sp32 + 0x2cu);
                            float aabs = (ad < 0.0f) ? -ad : ad;
                            if (!(aabs <= m_ldf32(m, x19 + 0x418u))) {
                                continue;
                            }

                            uint64_t p40 = m_ld64(m, sp32 + 0x40u);
                            if (p40 == 0ull || m_ld8(m, sp32 + 0x48u) == 0u || m_ld8(m, sp32 + 0x49u) == 0u) {
                                continue;
                            }

                            m_st32(m, sp32 + 0x18u, 0u);
                            if ((m_ld8(m, (uint32_t)p40 + 0x274u) & 1u) != 0u && t34_player_id_valid(m, x20) != 0u) {
                                c->x[8] = sp + 0x18ull;
                                t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01586e24ull);
                                uint8_t b20 = t34_player_id_valid(m, x20) ? m_ld8(m, x20) : 0xffu;
                                uint8_t b18 = t34_player_id_valid(m, sp32 + 0x18u) ? m_ld8(m, sp32 + 0x18u) : 0xffu;
                                if (b20 != b18) {
                                    c->x[0] = m_ld64(m, sp32 + 0x40u);
                                    t34_call(c, 0x015aba30ull, 0x01586f0cull);
                                } else {
                                    m_st64(m, sp32 + 0x18u, str_vt);
                                    m_st64(m, sp32 + 0x20u, 0x039915c8ull);
                                    c->x[0] = sp + 0x18ull;
                                    t34_call(c, 0x01f46be0ull, 0x01586e74ull);
                                    if ((c->x[0] & 1ull) != 0ull) {
                                        c->x[0] = m_ld64(m, sp32 + 0x40u);
                                        t34_call(c, 0x015aba30ull, 0x01586e84ull);
                                    }

                                    m_st64(m, sp32 + 0x18u, str_vt);
                                    m_st64(m, sp32 + 0x20u, 0x039b5a9bull);
                                    c->x[0] = (uint64_t)x20;
                                    c->x[1] = sp + 0x18ull;
                                    t34_call(c, 0x01f4a8d0ull, 0x01586ea0ull);
                                    if ((c->x[0] & 1ull) != 0ull) {
                                        m_st64(m, sp32 + 0x08u, str_vt);
                                        m_st64(m, sp32 + 0x10u, 0x0395f91aull);
                                        c->x[0] = (uint64_t)x20;
                                        c->x[1] = sp + 0x08ull;
                                        t34_call(c, 0x01f4a8d0ull, 0x01586ebcull);
                                        if ((c->x[0] & 1ull) == 0ull) {
                                            c->x[0] = m_ld64(m, sp32 + 0x40u);
                                            t34_call(c, 0x015aba30ull, 0x01586ec8ull);
                                        }
                                    }

                                    c->x[0] = (uint64_t)x20;
                                    t34_call(c, 0x014c18c0ull, 0x01586ed0ull);
                                    if ((c->x[0] & 1ull) == 0ull) {
                                        c->x[0] = (uint64_t)x20;
                                        t34_call(c, 0x01efa9a0ull, 0x01586ee4ull);
                                        if ((c->x[0] & 1ull) == 0ull) {
                                            c->x[0] = m_ld64(m, sp32 + 0x40u);
                                            t34_call(c, 0x015aba30ull, 0x01586ef0ull);
                                            c->x[0] = x24;
                                            t34_call(c, 0x010aaa00ull, 0x01586ef8ull);
                                            t34_call(c, 0x015b0870ull, 0x01586efcull);
                                            if ((c->x[0] & 1ull) == 0ull) {
                                                hit_x20 = x20;
                                                found   = 1;
                                                break;
                                            }
                                            continue;
                                        }
                                    }
                                }
                            }

                            c->x[0] = x24;
                            t34_call(c, 0x010aaa00ull, 0x01586f1cull);
                            t34_call(c, 0x015b0870ull, 0x01586f20ull);
                            if ((c->x[0] & 1ull) == 0ull) {
                                hit_x20 = x20;
                                found   = 1;
                                break;
                            }
                        }

                        if (found) {
                            t34_call(c, 0x01e5abc0ull, 0x01586f94ull);
                            m_st8(m, x19 + 0x301u, (uint8_t)(m_ld8(m, x19 + 0x301u) | 1u));
                            c->x[0] = m_ld64(m, sp32 + 0x40u);
                            t34_call(c, 0x015ab6e0ull, 0x01586ff4ull);
                            if ((c->x[0] & 1ull) != 0ull) {
                                c->x[0] = m_ld64(m, sp32 + 0x40u);
                                c->x[1] = (uint64_t)hit_x20;
                                t34_call(c, 0x015ab740ull, 0x01587004ull);
                            } else {
                                m_st8(m, x19 + 0x468u,
                                      t34_player_id_valid(m, hit_x20) ? m_ld8(m, hit_x20) : 0xffu);
                                c->x[0] = m_ld64(m, sp32 + 0x40u);
                                c->x[1] = (uint64_t)hit_x20;
                                t34_call(c, 0x015abb60ull, 0x01587030ull);
                                m_st8(m, sp32 + 0x18u, 0u);
                                m_st8(m, sp32 + 0x08u, 0u);
                                c->x[0] = (uint64_t)x19;
                                c->x[1] = sp + 0x18ull;
                                c->x[2] = sp + 0x08ull;
                                t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x01587048ull);
                                int do_chg = 1;
                                if (m_ld8(m, sp32 + 0x08u) != 0u) {
                                    c->x[0] = (uint64_t)x19;
                                    t34_call(c, 0x01587720ull, 0x01587058ull);
                                    if ((c->x[0] & 1ull) == 0ull) {
                                        do_chg = 0;
                                    } else {
                                        c->x[0] = (uint64_t)x19;
                                        t34_call(c, 0x01587810ull, 0x01587064ull);
                                    }
                                }
                                if (do_chg) {
                                    c->x[0] = (uint64_t)(x19 + 0x278u);
                                    c->x[1] = 6ull;
                                    t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01587070ull);
                                }
                            }
                            retv = 1u;
                        } else {
                            uint32_t d60 = m_ldp32(m, 0x042d1d60u);
                            m_st8(m, x19 + 0x468u,
                                  t34_player_id_valid(m, d60) ? m_ld8(m, d60) : 0xffu);
                            retv = 0u;
                        }
                    }
                }
            }
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 0x40ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01586f68ull);
#endif

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 12. 0x01585800: Fish bobber/action update (89 insns COLD)
ACNH_HOT void hle_game_01585800(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w20      = (uint32_t)c->x[1];
    uint32_t w2       = (uint32_t)c->x[2];

    if ((w20 & 1u) != 0u && (w2 & 1u) == 0u) {
        return;
    }

    uint64_t sp   = saved_sp - 0x40ull;
    uint32_t sp32 = (uint32_t)sp;
    c->sp         = sp;

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01586bd0, 0x01586bd0ull, 0x0158582cull);
    uint32_t w21 = (uint32_t)c->x[0];

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01587120, 0x01587120ull, 0x01585838ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x01589720ull, 0x01585844ull);
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01589920, 0x01589920ull, 0x0158584cull);

    if ((w21 & 1u) == 0u) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01586a90, 0x01586a90ull, 0x01585858ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 1ull;
            t34_call(c, 0x015870b0ull, 0x01585868ull);
        }
    }

    if ((w20 & 1u) != 0u) {
        c->x[0] = sp;
        c->x[1] = (uint64_t)(x19 + 0x464u);
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x0158587cull);

        uint64_t obj = m_ld64(m, sp32);
        if (obj != 0ull) {
            t34_fish_rtti_check(c, obj, sp32 + 9u, 0x01585938ull, 0x01585960ull, 0x015858acull);
            uint64_t p = m_ld64(m, sp32);
            if (p != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 9u) != 0u) {
                uint32_t tbl  = m_ldp32(m, m_ldp32(m, 0x042d3e80u));
                int32_t  idx  = (int32_t)m_ld32(m, (uint32_t)p + 0x2a0u);
                uint64_t base = m_ld64(m, tbl + 0x10u);
                uint32_t cnt  = m_ld32(m, tbl + 8u);
                uint64_t el   = (cnt > (uint32_t)idx) ? (base + (uint64_t)((int64_t)idx * 0xe)) : base;
                if ((m_ld8(m, (uint32_t)el + 6u) & 0xfu) == 5u) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = 5ull;
                    t34_call(c, 0x015870b0ull, 0x01585910ull);
                }
            }
        }
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp;
        t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01585918ull);
#endif
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 13. 0x01587980: Fish remote state sync + 12-case switch (120 insns COLD)
ACNH_HOT void hle_game_01587980(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];

    c->x[0] = sp + 0x10ull;
    c->x[1] = (uint64_t)(x19 + 0x464u);
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x015879a4ull);

    uint64_t obj = m_ld64(m, sp32 + 0x10u);
    if (obj != 0ull) {
        t34_fish_rtti_check(c, obj, sp32 + 0x19u, 0x01587b34ull, 0x01587b5cull, 0x015879d4ull);
        uint64_t p = m_ld64(m, sp32 + 0x10u);
        if (p != 0ull && m_ld8(m, sp32 + 0x18u) != 0u && m_ld8(m, sp32 + 0x19u) != 0u) {
            c->x[0] = p;
            t34_call(c, 0x015ab5d0ull, 0x015879f8ull);
            c->x[0] = m_ld64(m, sp32 + 0x10u);
            t34_call(c, 0x015ab080ull, 0x01587a00ull);
            uint32_t dat = (uint32_t)c->x[0];

            uint8_t  b0  = m_ld8(m, dat + 0u);
            uint8_t  b1  = m_ld8(m, dat + 1u);
            uint8_t  b2  = m_ld8(m, dat + 2u);
            uint8_t  b6  = m_ld8(m, dat + 6u);
            uint32_t u9  = (uint32_t)b0 | (((uint32_t)b1 & 0xfu) << 8);
            int32_t  s_x = ((b1 & 8u) != 0u) ? (int32_t)(u9 | 0xfffff000u) : (int32_t)u9;
            uint32_t u8  = ((uint32_t)b1 >> 4) | ((uint32_t)b2 << 4);
            int32_t  s_z = ((b2 & 0x80u) != 0u) ? (int32_t)(u8 | 0xfffff000u) : (int32_t)u8;
            uint32_t w20 = (uint32_t)(b6 & 0xfu);

            if (m_ld32(m, x19 + 0x280u) == w20) {
                if (w20 == 7u) {
                    t34_player_id_copy(m, sp32 + 8u, dat + 0xau);
                    if (t34_player_id_valid(m, sp32 + 8u) == 0u) {
                        c->x[0] = (uint64_t)(x19 + 0x278u);
                        c->x[1] = 5ull;
                        t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01587ac4ull);
                    }
                }
            } else if (w20 <= 0xbu) {
                float    fx = (float)s_x;
                float    fz = (float)s_z;
                uint32_t fy = m_ld32(m, x19 + 0x3c8u);
                if (w20 == 0u) {
                    m_stf32(m, x19 + 0x330u, fx);
                    m_st32(m, x19 + 0x334u, fy);
                    m_stf32(m, x19 + 0x338u, fz);
                    float dx   = fx - m_ldf32(m, x19 + 0x38cu);
                    float dz   = fz - m_ldf32(m, x19 + 0x394u);
                    float d2   = (dx * dx) + (dz * dz);
                    float dist = sqrtf(d2);
                    if (__builtin_expect(isnan(dist), 0)) {
                        v_setf32_zero_hi(c, 0u, d2);
                        t34_call(c, 0x0320e570ull, 0x01587b18ull);
                        dist = v_get_f32(c, 0u);
                    }
                    if (dist < 2.5f) {
                        c->x[0] = (uint64_t)(x19 + 0x278u);
                        c->x[1] = 0ull;
                        t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01587ac4ull);
                    }
                } else if (w20 != 1u) {
                    if (w20 == 2u || w20 == 3u || w20 == 4u || w20 == 6u) {
                        m_stf32(m, x19 + 0x330u, fx);
                        m_st32(m, x19 + 0x334u, fy);
                        m_stf32(m, x19 + 0x338u, fz);
                    }
                    c->x[0] = (uint64_t)(x19 + 0x278u);
                    c->x[1] = (uint64_t)w20;
                    t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01587ac4ull);
                }
            }
        }
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 0x10ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01587accull);
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 14. 0x01585970: Fish swim movement & transform update (124 insns COLD)
ACNH_HOT void hle_game_01585970(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x38cu;
    m_st64(m, sp32 + 0x08u, m_ld64(m, x20));
    m_st32(m, sp32 + 0x10u, m_ld32(m, x19 + 0x394u));

    uint32_t w460 = m_ld32(m, x19 + 0x460u);
    if (w460 == 0u) {
        if ((m_ld8(m, x19 + 0x300u) & 1u) == 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01587b60, 0x01587b60ull, 0x01585a04ull);
        }
    } else if (w460 == 1u) {
        if ((m_ld8(m, x19 + 0x300u) & 1u) == 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_015883f0, 0x015883f0ull, 0x01585a64ull);
        }
    }

    m_st8(m, sp32 + 0x1cu, 0u);
    m_st8(m, sp32 + 0x18u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 0x18ull;
    c->x[2] = sp + 0x1cull;
    t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x01585a7cull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 0x08ull;
    t34_call_hle(c, hle_game_01588d40, 0x01588d40ull, 0x01585a88ull);
    float s0 = v_get_f32(c, 0u);
    float s1 = v_get_f32(c, 1u);
    float s2 = v_get_f32(c, 2u);
    m_stf32(m, sp32 + 0x08u, s0);
    m_stf32(m, sp32 + 0x0cu, s1);
    m_stf32(m, sp32 + 0x10u, s2);

    int do_set_pos = 0;
    if (m_ld8(m, sp32 + 0x1cu) != 0u && m_ld8(m, sp32 + 0x18u) == 0u) {
        float dx   = s0 - m_ldf32(m, x19 + 0x318u);
        float dz   = s2 - m_ldf32(m, x19 + 0x320u);
        float d2   = (dx * dx) + (dz * dz);
        float dist = sqrtf(d2);
        if (__builtin_expect(isnan(dist), 0)) {
            v_setf32_zero_hi(c, 0u, d2);
            t34_call(c, 0x0320e570ull, 0x01585b4cull);
            dist = v_get_f32(c, 0u);
        }
        if (dist < m_ldf32(m, 0x039d6148u)) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = sp + 0x08ull;
            t34_call(c, 0x01588230ull, 0x01585ae4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                m_st32(m, x19 + 0x38cu, m_ld32(m, sp32 + 0x08u));
                m_st32(m, x19 + 0x390u, m_ld32(m, sp32 + 0x0cu));
                m_st32(m, x19 + 0x394u, m_ld32(m, sp32 + 0x10u));
                do_set_pos = 1;
            }
        }
    } else {
        m_stf32(m, x19 + 0x38cu, s0);
        m_stf32(m, x19 + 0x390u, s1);
        m_stf32(m, x19 + 0x394u, s2);
        do_set_pos = 1;
    }

    if (do_set_pos) {
        uint32_t xf   = m_ldp32(m, m_ldp32(m, x19 + 0x48u) + 0x68u);
        uint64_t v100 = m_ld64(m, m_ldp32(m, xf) + 0x100u);
        c->x[0]       = (uint64_t)xf;
        c->x[1]       = (uint64_t)x20;
        t34_call(c, v100, 0x01585b28ull);
    }

    c->x[0] = (uint64_t)x19;
    c->x[1] = 0ull;
    t34_call_hle(c, hle_game_01588db0, 0x01588db0ull, 0x01585b34ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 15. 0x01585630: Fish main P1 state handler (114 insns COLD, 1.10% incl!)
ACNH_HOT void hle_game_01585630(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    float    t   = m_ldf32(m, x19 + 0x30cu) + 1.0f;
    m_stf32(m, x19 + 0x30cu, t);

    if (t == 5.0f) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, 0x0158566cull);
        uint32_t p360 = (uint32_t)c->x[0] + 0x360u;
        c->x[0]       = (uint64_t)p360;
        t34_call(c, m_ld64(m, m_ldp32(m, p360) + 0xf0u), 0x01585680ull);
        float s8 = m_ldf32(m, (uint32_t)c->x[0]);

        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, 0x0158568cull);
        uint32_t p330 = (uint32_t)c->x[0] + 0x330u;
        c->x[0]       = (uint64_t)p330;
        t34_call(c, m_ld64(m, m_ldp32(m, p330) + 0xf0u), 0x015856a0ull);
        float s0 = m_ldf32(m, (uint32_t)c->x[0]);

        if (s8 < s0) {
            uint64_t x20 = t34_get_tls_value(c, m_ld32(m, m_ldp32(m, 0x042d2b68u)), 0x015856bcull);

            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, 0x015856c8ull);
            uint32_t q360 = (uint32_t)c->x[0] + 0x360u;
            c->x[0]       = (uint64_t)q360;
            t34_call(c, m_ld64(m, m_ldp32(m, q360) + 0xf0u), 0x015856dcull);
            s8 = m_ldf32(m, (uint32_t)c->x[0]);

            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, 0x015856e8ull);
            uint32_t q330 = (uint32_t)c->x[0] + 0x330u;
            c->x[0]       = (uint64_t)q330;
            t34_call(c, m_ld64(m, m_ldp32(m, q330) + 0xf0u), 0x015856fcull);
            s0 = m_ldf32(m, (uint32_t)c->x[0]);

            float s9 = s0 - s8;
            c->x[0]  = x20;
            t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x0158570cull);
            uint32_t rbits = 0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu);
            float    rf    = u32_to_f32(rbits) + (-1.0f);
            float    s3    = (s8 + (s9 * rf)) * 30.0f;
            m_stf32(m, x19 + 0x308u, s3);
        }
    }

    m_st8(m, sp32 + 0x0cu, 0u);
    m_st8(m, sp32 + 0x08u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 0x08ull;
    c->x[2] = sp + 0x0cull;
    t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x0158574cull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)m_ld8(m, sp32 + 0x0cu);
    c->x[2] = (uint64_t)m_ld8(m, sp32 + 0x08u);
    t34_call_hle(c, hle_game_01585800, 0x01585800ull, 0x0158575cull);

    if (m_ld8(m, sp32 + 0x0cu) != 0u && m_ld8(m, sp32 + 0x08u) == 0u) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01587980, 0x01587980ull, 0x01585774ull);

        float dx   = m_ldf32(m, x19 + 0x330u) - m_ldf32(m, x19 + 0x38cu);
        float dz   = m_ldf32(m, x19 + 0x338u) - m_ldf32(m, x19 + 0x394u);
        float d2   = (dx * dx) + (dz * dz);
        float dist = sqrtf(d2);
        int   chg;
        if (__builtin_expect(isnan(dist), 0)) {
            v_setf32_zero_hi(c, 0u, d2);
            t34_call(c, 0x0320e570ull, 0x015857e4ull);
            dist = v_get_f32(c, 0u);
            chg  = (dist >= m_ldf32(m, 0x039d6148u));
        } else {
            chg = !(dist < m_ldf32(m, 0x039d6148u));
        }
        if (chg) {
            c->x[0] = (uint64_t)(x19 + 0x278u);
            c->x[1] = 4ull;
            t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x015857c0ull);
        }
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01585970, 0x01585970ull, 0x015857c8ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave G (G5) — FtrActor P1 #1 + StateMachine Pack (7 PCs)
//   0x02f06750, 0x02f068d0, 0x015e6ec0, 0x015ed170, 0x015e4b80, 0x015e4130, 0x015e6020
// ============================================================================

// 16. 0x02f06750: StateMachine::changeStateInner (21 insns COLD)
ACNH_HOT void hle_game_02f06750(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t w8  = m_ld32(m, x0 + 0x08u);
    uint32_t w9  = m_ld32(m, x0 + 0x0cu);
    int32_t  nst = (int32_t)m_ld32(m, x0 + 0x18u);

    m_st32(m, x0 + 0x0cu, 0u);
    m_st32(m, x0 + 0x10u, w8);
    m_st32(m, x0 + 0x14u, w9);
    m_st8(m, x0 + 0x21u, 1u);
    m_st32(m, x0 + 0x08u, (uint32_t)nst);

    if (nst == -1) {
        return;
    }
    uint64_t tbl   = m_ld64(m, x0 + 0x30u);
    uint32_t count = m_ld32(m, x0 + 0x28u);
    uint64_t entry = (count > (uint32_t)nst) ? (tbl + ((uint64_t)(int64_t)nst << 6)) : tbl;
    uint64_t vt    = m_ld64(m, (uint32_t)entry);
    if (vt != 0ull && entry != 0ull) {
        uint64_t fn0 = m_ld64(m, (uint32_t)vt);
        c->x[0]      = entry;
        t34_tail_call(c, fn0);
    }
}

// 17. 0x02f068d0: StateMachine::requestChangeState (12 insns COLD)
ACNH_HOT void hle_game_02f068d0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       x0 = (uint32_t)c->x[0];
    uint32_t       w1 = (uint32_t)c->x[1];
    if (m_ld32(m, x0 + 0x08u) == w1) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    t34_call(c, 0x02f067b0ull, 0x02f068f0ull);
    c->x[0]  = 1ull;
    c->x[30] = saved_lr;
}

// 18 & 19. 0x015e6ec0 & 0x015ed170: FtrActor stateInitByFlag (identical 8 insns COLD)
ACNH_HOT void hle_game_015e6ec0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t st = (m_ld8(m, x0 + 0x2f8u) == 0u) ? 3u : 2u;
    m_st32(m, x0 + 0x290u, st);
    c->x[0] = (uint64_t)(x0 + 0x278u);
    t34_tail_hle(c, hle_game_02f06750, 0x02f06750ull);
}

// 20. 0x015e4b80: FtrActor stateInitConst2 (5 insns COLD)
ACNH_HOT void hle_game_015e4b80(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st32(m, x0 + 0x290u, 2u);
    c->x[0] = (uint64_t)(x0 + 0x278u);
    t34_tail_hle(c, hle_game_02f06750, 0x02f06750ull);
}

// 21. 0x015e4130: FtrActor stateInitByMgr (17 insns COLD)
ACNH_HOT void hle_game_015e4130(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    t34_call(c, 0x020704e0ull, 0x015e4144ull);
    uint64_t res = c->x[0];
    uint32_t st  = (res != 0ull && (int16_t)m_ld16(m, (uint32_t)res + 0x32u) > 0) ? 2u : 3u;
    m_st32(m, x19 + 0x290u, st);

    c->x[0]  = (uint64_t)(x19 + 0x278u);
    c->x[30] = saved_lr;
    t34_tail_hle(c, hle_game_02f06750, 0x02f06750ull);
}

// 22. 0x015e6020: FtrActor::calcPhase1 (13 insns COLD, 3600/600f = 6/f)
//     Wave H Bug #1 Fix: real vt+0x180 across all 32 FtrActor vtables is 0x015e6eb0
//     (add x0, x0, #0x278; b 0x02f06900), and real vt+0x240 is 0x015e4e70 (ret),
//     0x015ef710 (ret), or 0x015edfd0 (add x0, x0, #0x350; b 0x02f06900)!
ACNH_HOT void hle_game_015e6020(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];
    uint32_t       x19      = (uint32_t)c->x[0];

    uint64_t fn180 = m_ld64(m, m_ldp32(m, x19) + 0x180u);
    if (__builtin_expect(fn180 == 0x015e6eb0ull, 1)) {
        t34_call_hle(c, hle_game_015e6eb0, 0x015e6eb0ull, 0x015e603cull);
    } else if (fn180 == 0x015e6ec0ull || fn180 == 0x015ed170ull) {
        t34_call_hle(c, hle_game_015e6ec0, fn180, 0x015e603cull);
    } else if (fn180 == 0x015e4b80ull) {
        t34_call_hle(c, hle_game_015e4b80, 0x015e4b80ull, 0x015e603cull);
    } else if (fn180 == 0x015e4130ull) {
        t34_call_hle(c, hle_game_015e4130, 0x015e4130ull, 0x015e603cull);
    } else if (fn180 != 0x015e4e70ull && fn180 != 0x015ef710ull &&
               fn180 != 0x015e3bf0ull && fn180 != 0x015e4e80ull && fn180 != 0x010019c0ull) {
        t34_call(c, fn180, 0x015e603cull);
    }

    uint64_t fn240 = m_ld64(m, m_ldp32(m, x19) + 0x240u);
    c->x[0]        = (uint64_t)x19;
    c->x[30]       = saved_lr;
    if (fn240 == 0x015e4e70ull || fn240 == 0x015ef710ull ||
        fn240 == 0x015e3bf0ull || fn240 == 0x015e4e80ull || fn240 == 0x010019c0ull) {
        return;
    }
    if (fn240 == 0x015edfd0ull) {
        c->x[0] = (uint64_t)(x19 + 0x350u);
        t34_tail_hle(c, hle_game_02f06900, 0x02f06900ull);
        return;
    }
    t34_tail_call(c, fn240);
}

// ============================================================================
// Wave G (G5) — [p1-sm-top] COLD StateMachine Handlers (7 PCs)
//   0x01892410, 0x018ba980, 0x018b12a0, 0x01899e70, 0x0103eb60, 0x0106bc10, 0x0106e160
// ============================================================================

// Helper for Insect timer vtable dispatch: [base+0x14] ? [base][8](base) : [base][0](base)
static inline uint32_t t34_insect_timer_tick(Cpu *c, uint32_t base_va, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint32_t       vt  = m_ldp32(m, base_va);
    uint64_t       vfn = m_ld64(m, vt + ((m_ld8(m, base_va + 0x14u) != 0u) ? 8u : 0u));
    c->x[0]            = (uint64_t)base_va;
    t34_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// 23. 0x01892410: Insect idle/walk SM handler (149 insns COLD)
ACNH_HOT void hle_game_01892410(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t34_call_hle(c, hle_game_01954e20, 0x01954e20ull, 0x01892428ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01884e20, 0x01884e20ull, 0x01892440ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = (uint64_t)(x19 + 0x278u);
        c->x[1]  = 0ull;
        c->x[30] = saved_lr;
        t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
        return;
    }

    uint32_t t0 = t34_insect_timer_tick(c, x19 + 0x4c8u, 0x01892478ull);
    m_st32(m, x19 + 0x4d0u, t0);
    if (t0 == m_ld32(m, x19 + 0x4d8u)) {
        uint32_t id = m_ld32(m, x19 + 0x3a8u);
        if (id == 0xd97u || id == 0x27cu) {
            uint32_t t1 = t34_insect_timer_tick(c, x19 + 0x538u, 0x018924bcull);
            m_st32(m, x19 + 0x540u, t1);
            if (t1 == m_ld32(m, x19 + 0x548u)) {
                m_st8(m, x19 + 0x550u, (uint8_t)(m_ld8(m, x19 + 0x550u) ^ 1u));
                m_st32(m, x19 + 0x540u, m_ld32(m, x19 + 0x544u));
            }
        }

        if (m_ld8(m, x19 + 0x550u) == 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01893d00, 0x01893d00ull, 0x01892510ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0]  = (uint64_t)(x19 + 0x278u);
                c->x[1]  = 5ull;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
                return;
            }
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01893f90, 0x01893f90ull, 0x0189251cull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0]  = (uint64_t)(x19 + 0x278u);
                c->x[1]  = 5ull;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
                return;
            }
        }
        if (m_ld8(m, x19 + 0x550u) != 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x01894490ull, 0x018924f0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0]  = (uint64_t)(x19 + 0x278u);
                c->x[1]  = 8ull;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
                return;
            }
        }

        uint32_t t2 = t34_insect_timer_tick(c, x19 + 0x4f8u, 0x0189255cull);
        m_st32(m, x19 + 0x500u, t2);
        if (t2 == m_ld32(m, x19 + 0x508u)) {
            m_st32(m, x19 + 0x4d0u, m_ld32(m, x19 + 0x4d4u));
            m_st32(m, x19 + 0x500u, m_ld32(m, x19 + 0x504u));
        }
    }

    uint32_t t3 = t34_insect_timer_tick(c, x19 + 0x4a8u, 0x0189259cull);
    m_st32(m, x19 + 0x4b0u, t3);

    uint32_t p300 = m_ldp32(m, x19 + 0x300u);
    float    dx   = m_ldf32(m, p300 + 0x278u) - m_ldf32(m, x19 + 0x328u);
    float    dz   = m_ldf32(m, p300 + 0x280u) - m_ldf32(m, x19 + 0x330u);
    float    d2   = (dx * dx) + (dz * dz);
    float    rad  = m_ldf32(m, x19 + 0x4a0u);
    if ((d2 <= (rad * rad)) || (t3 == m_ld32(m, x19 + 0x4b8u))) {
        m_st64(m, x19 + 0x5a8u, (uint64_t)x19);
        m_st64(m, x19 + 0x5b0u, m_ld64(m, 0x042eb060u));
        uint32_t st = m_ld32(m, x19 + 0x3e4u);
        m_st64(m, x19 + 0x5b8u, 0ull);
        if (st == 0u) {
            m_st32(m, x19 + 0x3e4u, 1u);
        } else if ((st | 1u) == 3u) {
            m_st32(m, x19 + 0x4b0u, m_ld32(m, x19 + 0x4b4u));
            if (st == 3u) {
                c->x[0]  = (uint64_t)(x19 + 0x278u);
                c->x[1]  = 1ull;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
                return;
            }
            if (st == 2u) {
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x01893870ull, 0x0189262cull);
                m_st32(m, x19 + 0x3e4u, 0u);
            }
        }
    }

    c->x[30] = saved_lr;
}

// 24. 0x018ba980: Insect ground-wait SM handler (24 insns COLD)
ACNH_HOT void hle_game_018ba980(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    t34_call_hle(c, hle_game_01885de0, 0x01885de0ull, 0x018ba994ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_018bb130, 0x018bb130ull, 0x018ba9a0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x018b9fc0ull, 0x018ba9acull);
            c->x[30] = saved_lr;
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(x19 + 0x278u);
                c->x[1] = 4ull;
                t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
            } else {
                c->x[0] = (uint64_t)x19;
                t34_tail_call(c, 0x01884d20ull);
            }
            return;
        }
    }
    c->x[30] = saved_lr;
}

// 25. 0x018b12a0: Insect tile-check SM handler (24 insns COLD)
ACNH_HOT void hle_game_018b12a0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    t34_call_hle(c, hle_game_01885de0, 0x01885de0ull, 0x018b12b4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_018b1910, 0x018b1910ull, 0x018b12c0ull);
        uint32_t w0 = (uint32_t)c->x[0];
        if (w0 == 2u) {
            c->x[0]  = (uint64_t)x19;
            c->x[30] = saved_lr;
            t34_tail_call(c, 0x01884d20ull);
            return;
        }
        if (w0 == 1u) {
            c->x[0]  = (uint64_t)(x19 + 0x278u);
            c->x[1]  = 4ull;
            c->x[30] = saved_lr;
            t34_tail_hle(c, hle_game_02f068d0, 0x02f068d0ull);
            return;
        }
    }
    c->x[30] = saved_lr;
}

// 26. 0x01899e70: Insect fly-cycle SM handler (162 insns COLD)
ACNH_HOT void hle_game_01899e70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];

    t34_call_hle(c, hle_game_0189af60, 0x0189af60ull, 0x01899e8cull);

    if (m_ld8(m, x19 + 0x3b4u) == 0u) {
        uint32_t p4d8 = m_ldp32(m, x19 + 0x4d8u);
        uint32_t obj  = p4d8 + 0x188u;
        uint32_t w21  = m_ld32(m, x19 + 0x4a0u);
        c->x[0]       = (uint64_t)obj;
        t34_call(c, m_ld64(m, m_ldp32(m, obj) + 0xf0u), 0x01899f48ull);
        float s0 = m_ldf32(m, (uint32_t)c->x[0]) * m_ldf32(m, 0x039d6388u);
        c->x[0]  = (uint64_t)(x19 + 0x320u);
        c->x[1]  = (uint64_t)w21;
        c->x[2]  = (uint64_t)arm_fcvtzs_i64(s0);
        t34_call_hle(c, hle_game_0101caa0, 0x0101caa0ull, 0x01899f68ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_0189a7c0, 0x0189a7c0ull, 0x01899f74ull);
            m_st8(m, x19 + 0x550u, 0u);
            m_st8(m, x19 + 0x3b4u, 1u);
            m_st64(m, sp32 + 0u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 8u, 0x039566a6ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = sp;
            t34_call_hle(c, hle_game_01886ec0, 0x01886ec0ull, 0x01899fa4ull);
        }
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01197f00, 0x01197f00ull, 0x01899e9cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01197f10, 0x01197f10ull, 0x01899ea8ull);
    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01197f20, 0x01197f20ull, 0x01899eb0ull);

    if (m_ldf32(m, x19 + 0x40cu) == 0.0f && m_ld8(m, x19 + 0x550u) == 0u) {
        m_st8(m, x19 + 0x550u, 1u);
        m_st32(m, x19 + 0x548u, m_ld32(m, m_ldp32(m, 0x042d73f0u)));
    }

    m_st64(m, sp32 + 0u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 8u, 0x039baa0eull);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp;
    t34_call_hle(c, hle_game_01886ec0, 0x01886ec0ull, 0x01899f00ull);

    c->x[0] = m_ld64(m, x19 + 0x3d0u);
    t34_call_hle(c, hle_game_01954e20, 0x01954e20ull, 0x01899f08ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld8(m, x19 + 0x4b0u) == 0u) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01886ee0, 0x01886ee0ull, 0x01899fb0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_0189ac50, 0x0189ac50ull, 0x01899fbcull);
        } else {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01885de0, 0x01885de0ull, 0x01899fd8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                t34_call_hle(c, hle_game_0189aa50, 0x0189aa50ull, 0x01899fe4ull);
            }
        }
        if (m_ld32(m, x19 + 0x490u) == m_ld32(m, x19 + 0x498u)) {
            c->x[0] = (uint64_t)(x19 + 0x278u);
            c->x[1] = 1ull;
            t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x0189a008ull);
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        m_st8(m, x19 + 0x3fau, 0u);
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_018d8c70, 0x018d8c70ull, 0x0189a018ull);
        c->x[1] = (uint64_t)(uint32_t)c->x[0];
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_018857a0, 0x018857a0ull, 0x0189a024ull);
    }

    uint32_t t0 = t34_insect_timer_tick(c, x19 + 0x4e8u, 0x0189a03cull);
    m_st32(m, x19 + 0x4f0u, t0);
    if (t0 == m_ld32(m, x19 + 0x4f8u)) {
        if (m_ld32(m, x19 + 0x508u) == m_ld32(m, x19 + 0x510u)) {
            uint32_t t1 = t34_insect_timer_tick(c, x19 + 0x530u, 0x0189a0c4ull);
            m_st32(m, x19 + 0x538u, t1);
            if (t1 == m_ld32(m, x19 + 0x540u)) {
                m_st32(m, x19 + 0x508u, m_ld32(m, x19 + 0x50cu));
                m_st32(m, x19 + 0x538u, m_ld32(m, x19 + 0x53cu));
            }
        } else if (m_ld8(m, x19 + 0x4b0u) != 0u) {
            m_st8(m, x19 + 0x3b4u, 0u);
            m_st8(m, x19 + 0x3fau, 1u);
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_018d8c70, 0x018d8c70ull, 0x0189a090ull);
            c->x[1] = (uint64_t)(uint32_t)c->x[0];
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_018857a0, 0x018857a0ull, 0x0189a09cull);
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01886ee0, 0x01886ee0ull, 0x0189a0a4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)(x19 + 0x278u);
                c->x[1] = 0ull;
                t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x0189a0b8ull);
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 27. 0x0103eb60: GrowUp SM handler (99 insns COLD)
ACNH_HOT void hle_game_0103eb60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x80ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];

    c->x[8] = sp;
    t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0103eb80ull);

    m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x20u, 0x039aa81full);
    c->x[0] = sp;
    c->x[1] = sp + 0x18ull;
    t34_call(c, 0x01f4a810ull, 0x0103eba4ull);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[0] = (uint64_t)(x19 + 0x274u);
        t34_call(c, 0x011fc000ull, 0x0103ebb0ull);
        if ((int32_t)c->x[0] >= 0) {
            t34_call(c, 0x02070bf0ull, 0x0103ebb8ull);
            if ((c->x[0] & 1ull) == 0ull) {
                t34_call(c, 0x0257a6a0ull, 0x0103ebc0ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    t34_call(c, 0x011f5f70ull, 0x0103ebc8ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0670u) + 0x10ull);
                        m_st64(m, sp32 + 0x20u, sp + 0x2cull);
                        m_st32(m, sp32 + 0x28u, 0x20u);
                        c->x[0] = sp + 0x18ull;
                        t34_call(c, 0x02990780ull, 0x0103ebf4ull);

                        uint64_t dst = m_ld64(m, sp32 + 0x20u);
                        m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0678u) + 0x10ull);
                        if (dst != 0x03979e08ull) {
                            uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
                            uint32_t len = 0u;
                            while (len < 0x80000u && m_ld8(m, 0x03979e08u + len) != nul) {
                                len++;
                            }
                            if (len >= 0x80000u) len = 0u;
                            int32_t cap = (int32_t)m_ld32(m, sp32 + 0x28u);
                            int32_t cpy = ((int32_t)len < cap) ? (int32_t)len : (cap - 1);
                            int64_t x20 = (int64_t)cpy;
                            c->x[0]     = dst;
                            c->x[1]     = 0x03979e08ull;
                            c->x[2]     = (uint64_t)x20;
                            t34_call(c, 0x0320e430ull, 0x0103ec94ull);
                            m_st8(m, (uint32_t)(dst + (uint64_t)x20), nul);
                        }

                        m_st64(m, sp32 + 0x18u, m_ld64(m, 0x042d0680u) + 0x10ull);
                        c->x[8] = sp + 0x58ull; // x29 - 0x18
                        t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0103ecb0ull);

                        m_st64(m, sp32 + 0x00u, 0x0000000100000000ull);
                        m_st32(m, sp32 + 0x08u, 0u);
                        m_st64(m, sp32 + 0x0cu, 0x3f8000003f800000ull);
                        m_st8(m, sp32 + 0x14u, 0u);
                        c->x[0] = sp + 0x18ull;
                        c->x[1] = sp + 0x58ull;
                        c->x[2] = sp;
                        t34_call(c, 0x01fefda0ull, 0x0103ecd8ull);
                    }
                }
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 28. 0x0106bc10: EventTrigger SM handler (39 insns COLD)
ACNH_HOT void hle_game_0106bc10(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_sp = c->sp;
    uint64_t       saved_lr = c->x[30];
    uint64_t       sp       = saved_sp - 0x30ull;
    c->sp                   = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x20 = x19 + 0x288u;
    int      run = 0;

    c->x[0] = (uint64_t)x20;
    t34_call(c, m_ld64(m, m_ldp32(m, x20) + 0x10u), 0x0106bc38ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x20;
        t34_call(c, m_ld64(m, m_ldp32(m, x20)), 0x0106bc4cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[8] = sp + 8ull;
            t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0106bc58ull);
            c->x[0] = sp + 8ull;
            c->x[1] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
            t34_call_hle(c, hle_game_01e887f0, 0x01e887f0ull, 0x0106bc6cull);
            run = ((c->x[0] & 1ull) != 0ull);
        }
    } else {
        c->x[8] = sp;
        t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0106bc7cull);
        c->x[0] = sp;
        c->x[1] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d1c88u));
        t34_call_hle(c, hle_game_01e887f0, 0x01e887f0ull, 0x0106bc90ull);
        run = ((c->x[0] & 1ull) != 0ull);
    }

    if (run) {
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x011ef6c0ull, 0x0106bc9cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 29. 0x0106e160: TownNews reserve SM handler (34 insns COLD)
ACNH_HOT void hle_game_0106e160(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    c->x[8] = sp + 0x18ull; // x29 - 8
    t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0106e178ull);

    uint64_t str_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
    m_st64(m, sp32 + 0u, str_vt);
    m_st64(m, sp32 + 8u, 0x039aa81full);
    c->x[0] = sp + 0x18ull;
    c->x[1] = sp;
    t34_call(c, 0x01f4a810ull, 0x0106e19cull);
    if ((uint32_t)c->x[0] != 0u) {
        c->x[8] = sp + 0x18ull;
        t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x0106e1a8ull);
        m_st64(m, sp32 + 0u, str_vt);
        m_st64(m, sp32 + 8u, 0x0397fa1cull);
        c->x[0] = sp + 0x18ull;
        c->x[1] = sp;
        t34_call(c, 0x01f4a8d0ull, 0x0106e1c0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            t34_call(c, 0x0257a6a0ull, 0x0106e1c8ull);
            if ((c->x[0] & 1ull) != 0ull) {
                t34_call(c, 0x011f63d0ull, 0x0106e1d0ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    t34_call(c, 0x0106e200ull, 0x0106e1d8ull);
                }
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave G (G5) — Field/Actor Helpers (5 PCs)
//   0x01493070, 0x014bd270, 0x014937b0, 0x01885a70, 0x0149f6e0
// ============================================================================

// 30. 0x01493070: FieldObjMgr::syncModel (94 insns)
ACNH_HOT void hle_game_01493070(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t id  = m_ld32(m, x19 + 0x234u);
    if (id == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    m_st32(m, sp32 + 8u, id);
    m_st32(m, sp32 + 0u, m_ld32(m, x19 + 0x230u));
    c->x[0] = sp + 0x10ull;
    c->x[1] = sp + 0x08ull;
    c->x[2] = sp;
    c->x[3] = 0ull;
    t34_call_hle(c, hle_game_0103fb30, 0x0103fb30ull, 0x014930acull);

    uint64_t obj = m_ld64(m, sp32 + 0x10u);
    if (obj != 0ull) {
        t34_01dc63d0_rtti_check(c, obj, 0x042e2248u, 0x042e2250u,
                                m_ld64(m, 0x042d1620u) + 0x10ull,
                                sp32 + 0x19u,
                                0x01493180ull, 0x014931a8ull, 0x014930dcull);
        if (m_ld64(m, sp32 + 0x10u) != 0ull && m_ld8(m, sp32 + 0x18u) != 0u &&
            m_ld8(m, sp32 + 0x19u) != 0u && m_ld8(m, sp32 + 0x1au) != 0u &&
            m_ld32(m, x19 + 0x174u) == 0u) {
            uint64_t p60 = m_ld64(m, x19 + 0x60u);
            uint32_t g2  = m_ldp32(m, 0x042d2578u);
            if (__builtin_expect((t34_ldarb(m, g2) & 1u) == 0u, 0)) {
                c->x[0] = (uint64_t)g2;
                t34_call(c, 0x0320e3e0ull, 0x014931b8ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042d2580u), m_ld64(m, 0x042d2588u) + 0x10ull);
                    c->x[0] = (uint64_t)g2;
                    t34_call(c, 0x0320e3f0ull, 0x014931e0ull);
                }
            }
            if (p60 != 0ull) {
                uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)p60) + 0x10u);
                c->x[0]       = p60;
                c->x[1]       = m_ld64(m, 0x042d2580u);
                t34_call(c, fn10, 0x01493160ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = m_ld64(m, sp32 + 0x10u);
                    c->x[1] = p60;
                    t34_call(c, 0x0149d950ull, 0x01493170ull);
                }
            }
        }
    }

    m_st32(m, 0x044342f0u, m_ld32(m, x19 + 0x230u));
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 0x10ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01493120ull);
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 31. 0x014bd270: FieldObjMgr::isWinterAnim (24 insns)
ACNH_HOT void hle_game_014bd270(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d1cd0u));
    t34_call(c, 0x011fd800ull, 0x014bd288ull);
    uint32_t raw = (uint32_t)c->x[0];
    uint32_t mon = (raw >> 16) & 0xffu;
    int32_t  day = (int32_t)raw >> 24;
    uint32_t out = 0u;
    if (mon == 1u) {
        out = (day < 7) ? 1u : 0u;
    } else if (mon == 0xcu) {
        out = (day > 0xe) ? 1u : 0u;
    }
    c->x[0]  = (uint64_t)out;
    c->x[30] = saved_lr;
}

// 32. 0x014937b0: FieldObjEntry::calcPhase1Secondary (107 insns)
ACNH_HOT void hle_game_014937b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];

    // Fast path when bit 26 ([+0xd3] & 4) is clear: 0 calls, 0 stack frame
    if (__builtin_expect((m_ld8(m, x19 + 0xd3u) & 4u) == 0u, 1)) {
        m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) & ~0x04000000ull);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t34_call(c, 0x01bc82d0ull, 0x014937e0ull);
    if ((uint32_t)c->x[0] <= 1u) {
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x01f58f20ull, 0x014937f0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0x28ull;
            c->x[1] = (uint64_t)x19;
            t34_call(c, 0x014d4a90ull, 0x01493800ull);
            c->x[0] = sp + 0x28ull;
            t34_call(c, 0x014d66d0ull, 0x01493808ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x28ull;
                t34_call(c, 0x014d7040ull, 0x01493814ull);
                uint32_t w20 = (uint32_t)c->x[0];

                uint32_t g = m_ldp32(m, 0x042e22f8u);
                if (__builtin_expect((t34_ldarb(m, g) & 1u) == 0u, 0)) {
                    c->x[0] = (uint64_t)g;
                    t34_call(c, 0x0320e3e0ull, 0x01493930ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        c->x[0] = m_ld64(m, 0x042e2300u);
                        t34_call(c, 0x0149b2b0ull, 0x01493948ull);
                        c->x[0] = (uint64_t)g;
                        t34_call(c, 0x0320e3f0ull, 0x01493954ull);
                    }
                }

                uint32_t tbl  = m_ldp32(m, 0x042e2300u);
                int32_t  idx  = (int32_t)m_ld32(m, x19 + 0xc0u);
                uint32_t cnt  = m_ld32(m, tbl);
                uint64_t arr  = m_ld64(m, tbl + 8u);
                uint64_t slot = (cnt > (uint32_t)idx) ? (uint64_t)(int64_t)idx : 0ull;
                uint32_t kind = m_ld32(m, (uint32_t)(arr + (slot << 2)));
                if (kind <= 7u) {
                    uint32_t bit = 1u << kind;
                    int      ok  = 0;
                    uint32_t w21 = 0u;
                    if ((bit & 0x54u) != 0u) {
                        if ((w20 & 1u) == 0u) {
                            ok  = 1;
                            w21 = 1u;
                        }
                    } else if ((bit & 0xa8u) != 0u) {
                        if ((w20 & 1u) != 0u) {
                            ok  = 1;
                            w21 = 0u;
                        }
                    }
                    if (ok) {
                        c->x[0] = sp + 0x10ull;
                        t34_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x01493888ull);
                        m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042e2230u) + 0x10ull);
                        c->x[0] = sp + 0x10ull;
                        c->x[1] = 0ull;
                        c->x[2] = (uint64_t)(x19 + 0x70u);
                        c->x[3] = 0ull;
                        c->x[8] = sp + 0x08ull;
                        t34_call(c, 0x01a13fe0ull, 0x014938b4ull);
                        c->x[0] = sp + 0x08ull;
                        c->x[1] = (uint64_t)x19;
                        t34_call(c, 0x01f58af0ull, 0x014938c0ull);
                        if ((c->x[0] & 1ull) != 0ull) {
                            c->x[0] = sp + 0x28ull;
                            c->x[1] = (uint64_t)w21;
                            t34_call(c, 0x014d70a0ull, 0x014938d4ull);
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = sp + 0x30ull;
                            t34_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x014938e0ull);
                            c->x[0] = sp + 0x10ull;
                            c->x[1] = 0ull;
                            c->x[2] = (uint64_t)x19;
                            c->x[3] = (uint64_t)(x19 + 0x70u);
                            t34_call(c, 0x014ad1f0ull, 0x014938f4ull);
                        }
                        c->x[0] = sp + 0x10ull;
                        t34_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x014938fcull);
                    }
                }
            }
        }
    }

    m_st64(m, x19 + 0xd0u, m_ld64(m, x19 + 0xd0u) & ~0x04000000ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 33. 0x01885a70: Insect calcPhase2 position/shadow update (56 insns COLD)
ACNH_HOT void hle_game_01885a70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M M4: Insect P2 cadence — offscreen > 14u -> 6 Hz, distant perched/stationary > 18u -> 15 Hz;
    // foreground flying / close insects ALWAYS 30 Hz! Never skip initial state (x19+0x3e4 == 1).
    if (t34_va_ok((uint64_t)x19, 0x3e8u) && m_ld32(m, x19 + 0x3e4u) != 1u) {
        uint64_t act64 = m_ld64(m, x19 + 0x48u);
        if (t34_va_ok(act64, 0x70u)) {
            uint64_t mc64 = m_ld64(m, (uint32_t)act64 + 0x60u);
            uint64_t xf64 = m_ld64(m, x19 + 0x300u);
            if (t34_va_ok(mc64, 0x900u)) {
                uint32_t mc_flags = m_ld32(m, (uint32_t)mc64 + 0x8f8u);
                bool stationary = t34_va_ok(xf64, 0x2d0u) &&
                                  m_ldf32(m, (uint32_t)xf64 + 0x290u) == 0.0f &&
                                  m_ld32(m, (uint32_t)xf64 + 0x2c8u) == 0u &&
                                  m_ld32(m, (uint32_t)xf64 + 0x278u) == m_ld32(m, (uint32_t)xf64 + 0x284u) &&
                                  m_ld32(m, (uint32_t)xf64 + 0x27cu) == m_ld32(m, (uint32_t)xf64 + 0x288u) &&
                                  m_ld32(m, (uint32_t)xf64 + 0x280u) == m_ld32(m, (uint32_t)xf64 + 0x28cu);
                if (acnh_perf_should_throttle_insect_p2(m, (uint32_t)act64, mc_flags, stationary)) {
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                // Wave Q16 + Wave W: Distant non-catchable flying/moving Insects (> 22u 15 Hz, off-screen > 36u 7.5 Hz;
                // > 35u from BOTH cam.at and Player during outdoor dialogue!) under dense_island && gov >= 3 && !cam_cut && single_player.
                uint32_t a32    = (uint32_t)act64;
                uint32_t f32    = acnh_perf_get_frame_count32();
                int      ins_ev = t34_ev_active(m);
                int      ins_od = (ins_ev != 0 && acnh_perf_outdoor_dialogue_ev_active()) ? 1 : 0;
                if (((f32 + (a32 >> 4)) & 3u) != 0u &&
                    acnh_perf_dense_island_active() &&
                    acnh_perf_cpu_gov_level() >= 3u &&
                    !acnh_perf_is_cam_cut_cooldown() &&
                    (ins_ev == 0 || ins_od != 0) &&
                    t34_is_single_player(m) &&
                    t34_va_ok(act64, 0x300u) &&
                    m_ld32(m, a32 + 0x150u) == 1u &&
                    (m_ld32(m, a32 + 0x248u) & 0x3882u) == 0u &&
                    m_ld32(m, a32 + 0x2d0u) == 0u &&
                    m_ld8(m, a32 + 0x2ecu) == 0u &&
                    m_ld8(m, a32 + 0x2fcu) == 0u) {
                    uint64_t axf = m_ld64(m, a32 + 0x68u);
                    float    tx = 0.0f, ty = 0.0f, tz = 0.0f;
                    if (t34_va_ok(axf, 0x284u) && t34_read_cam_at_xyz(m, &tx, &ty, &tz)) {
                        float ax = m_ldf32(m, (uint32_t)axf + 0x278u);
                        float ay = m_ldf32(m, (uint32_t)axf + 0x27cu);
                        float az = m_ldf32(m, (uint32_t)axf + 0x280u);
                        if (isfinite(ax) && isfinite(ay) && isfinite(az)) {
                            const float min_dist_sq = ins_od ? 1225.0f : 484.0f;
                            float dx = ax - tx;
                            float dy = ay - ty;
                            float dz = az - tz;
                            float dsq = dx * dx + dy * dy + dz * dz;
                            int   plr_far_ok = 1;
                            float pdsq       = dsq;
                            if (ins_od && t34_va_ok(0x042d2b50ull, 8ull)) {
                                uint64_t ppos = m_ld64(m, 0x042d2b50u);
                                if (t34_va_ok(ppos, 12ull)) {
                                    float pdx = ax - m_ldf32(m, (uint32_t)ppos + 0u);
                                    float pdy = ay - m_ldf32(m, (uint32_t)ppos + 4u);
                                    float pdz = az - m_ldf32(m, (uint32_t)ppos + 8u);
                                    pdsq      = pdx * pdx + pdy * pdy + pdz * pdz;
                                    if (!isfinite(pdsq) || pdsq <= min_dist_sq) {
                                        plr_far_ok = 0;
                                    }
                                }
                            }
                            if (plr_far_ok && isfinite(dsq) && dsq > min_dist_sq) {
                                int skip_q16 = ((mc_flags & 0x600u) == 0u && dsq > 1296.0f && pdsq > 1296.0f)
                                                   ? 1
                                                   : ((((f32 + (a32 >> 4)) & 1u) != 0u) ? 1 : 0);
                                if (skip_q16) {
                                    c->sp    = saved_sp;
                                    c->x[30] = saved_lr;
                                    return;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
#endif
    if (m_ld32(m, x19 + 0x3e4u) == 1u) {
        c->x[0] = (uint64_t)x19;
        t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0x210u), 0x01885aa0ull);
        m_st32(m, x19 + 0x3e4u, ((c->x[0] & 1ull) != 0ull) ? 2u : 3u);
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_018d9080, 0x018d9080ull, 0x01885ab8ull);

    uint64_t p3d0 = m_ld64(m, x19 + 0x3d0u);
    if (p3d0 != 0ull) {
        c->x[0] = p3d0;
        t34_call_hle(c, hle_game_01953bd0, 0x01953bd0ull, 0x01885ac4ull);
        uint64_t x20 = c->x[0];
        if (x20 != 0ull) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x01885ad4ull);
            uint32_t pos = (uint32_t)c->x[0];
            m_st64(m, sp32 + 0u, m_ld64(m, pos));
            m_st32(m, sp32 + 8u, m_ld32(m, pos + 8u));

            c->x[0] = (uint64_t)x19;
            t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0x1f0u), 0x01885af4ull);
            m_stf32(m, sp32 + 4u, v_get_f32(c, 0u) + m_ldf32(m, sp32 + 4u));

            c->x[0] = (uint64_t)x19;
            t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0x1f8u), 0x01885b10ull);
            m_stf32(m, sp32 + 8u, v_get_f32(c, 0u) + m_ldf32(m, sp32 + 8u));

            uint64_t q3d0 = m_ld64(m, x19 + 0x3d0u);
            if (q3d0 != 0ull) {
                c->x[0] = q3d0;
                t34_call_hle(c, hle_game_01953bc0, 0x01953bc0ull, 0x01885b28ull);
            } else {
                v_set_u32_zero_hi(c, 0u, 0u);
            }
            c->v[1] = c->v[0];
            c->x[0] = x20;
            c->x[1] = sp;
            t34_call(c, 0x01155b60ull, 0x01885b40ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 34. 0x0149f6e0: FieldObjSubMgr::calcP3 (261 insns COLD)
#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q13 + Wave Q14 Rank 3: Track active-entry status across FieldObjSubMgr sub-passes and apply
// a matching 14.0u spatial-hysteresis cache (instant wake on any edit/drop/ring/timer/cam_cut/scene_epoch,
// 30-frame 1 Hz full refresh).
static uint8_t s_t34_fe30_saw_active  = 1u;
static uint8_t s_t34_a1f70_saw_active = 1u;
static uint8_t s_t34_ff60_saw_active  = 1u;
static uint8_t s_t34_fb00_saw_bit2    = 1u;

// Wave Q16: Verify all 80 FieldObjEventBuf pending flags (0x014c0b70) and all 10 FieldObjSubMgr
// spawn-retry slots ([x19+0x18e28 + k*0x18 + 8]) are strictly clean before 15 Hz steady-walk trim!
static inline bool t34_fsub_pending_clean(const uint8_t *m, uint32_t x19, uint32_t mgr0) {
    if (!t34_va_ok((uint64_t)mgr0, 0x2080ull) || !t34_va_ok((uint64_t)x19, 0x18f20ull)) {
        return false;
    }
    uint32_t p_addr = mgr0 + 0x2b0u;
    for (uint32_t w = 0u; w < 0x50u; w++, p_addr += 0x60u) {
        if (__builtin_expect((m_ld8(m, p_addr) & 2u) != 0u, 0)) {
            return false;
        }
    }
    uint32_t r_addr = x19 + 0x18e28u + 8u;
    for (uint32_t k = 0u; k < 10u; k++, r_addr += 0x18u) {
        if (__builtin_expect(m_ld8(m, r_addr) != 0u, 0)) {
            return false;
        }
    }
    return true;
}

typedef struct T34FieldObjSubHystCache {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       x19;
    uint32_t       scene_epoch;
    uint32_t       last_n8;
    float          ref_px, ref_pz, ref_tx, ref_tz;
    uint32_t       streak;
    uint8_t        valid;
} T34FieldObjSubHystCache;

static T34FieldObjSubHystCache s_t34_fsub_hyst;
#endif
static inline void t34_0149f6e0_drain_ring_vcall(Cpu *c, uint32_t ring_va, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    int32_t        cnt = (int32_t)m_ld32(m, ring_va + 0x10u);
    for (int32_t w20 = 0; w20 < cnt; w20++) {
        int32_t  cap  = (int32_t)m_ld32(m, ring_va + 0x08u);
        int32_t  head = (int32_t)m_ld32(m, ring_va + 0x0cu);
        uint64_t buf  = m_ld64(m, ring_va);
        int32_t  sum  = (int32_t)((uint32_t)w20 + (uint32_t)head);
        int32_t  wrap = (sum < cap) ? 0 : cap;
        int32_t  idx  = (int32_t)((uint32_t)w20 + (uint32_t)(head - wrap));
        uint64_t el   = (uint64_t)((int64_t)buf + ((int64_t)idx << 4));
        uint64_t fn0  = m_ld64(m, m_ldp32(m, (uint32_t)el));
        c->x[0]       = el;
        t34_call(c, fn0, ret_lr);
        cnt = (int32_t)m_ld32(m, ring_va + 0x10u);
    }
}

ACNH_HOT void hle_game_0149f6e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19   = (uint32_t)c->x[0];
    uint32_t g_e60 = m_ldp32(m, 0x042d3e60u);
    uint32_t x21   = x19 + 0x143c8u;

    c->x[0] = m_ld64(m, g_e60);
    t34_call_hle(c, hle_game_014be1c0, 0x014be1c0ull, 0x0149f71cull);

    uint32_t mgr0 = m_ldp32(m, g_e60);
    int32_t  w23  = (int32_t)m_ld32(m, mgr0 + 0x9150u);
    if (w23 >= 1) {
        uint32_t x20 = x19 + 0x14498u;
        uint32_t x25 = mgr0 + 0x87f0u;
        for (int32_t k = 0; k < w23; k++, x25 += 0xcu) {
            c->x[0] = (uint64_t)x20;
            t34_call_hle(c, hle_game_02650090, 0x02650090ull, 0x0149f760ull);
            m_st64(m, sp32 + 0x10u, 0x0000000b00000006ull);
            m_st64(m, sp32 + 0x18u, 0ull);
            m_st64(m, sp32 + 0x20u, m_ld64(m, x25));
            m_st32(m, sp32 + 0x28u, m_ld32(m, x25 + 8u));
            m_st16(m, sp32 + 0x2cu, 0xff00u);
            c->x[1] = sp + 0x10ull;
            t34_call(c, 0x02636200ull, 0x0149f780ull);
        }
        mgr0 = m_ldp32(m, g_e60);
    }
    m_st32(m, mgr0 + 0x9150u, 0u);

    uint32_t x22   = m_ldp32(m, 0x042e23d0u);
    uint16_t fl_22 = m_ld16(m, x22);
    uint32_t w20   = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t cur_heap_ep = t34_heap_epoch();
    __atomic_store_n(&s_t34_fsub_last_x19_pub, x19, __ATOMIC_RELAXED);
    __atomic_store_n(&s_t34_fsub_last_x19_ep, cur_heap_ep, __ATOMIC_RELEASE);
    float    cam_px = 0.0f, cam_pz = 0.0f, cam_tx = 0.0f, cam_tz = 0.0f;
    int      cam_ok    = t34_read_cam_pos(m, &cam_px, &cam_pz, &cam_tx, &cam_tz);
    uint32_t cur_epoch = acnh_perf_get_scene_epoch();
    uint32_t pre_n8    = m_ld32(m, x19 + 0x18e08u);
    bool     drop_pend = (t34_va_ok((uint64_t)mgr0, 0x2078ull) &&
                          (m_ld8(m, mgr0 + 0x2074u) & 1u) != 0u);
    bool     rings_empty =
        (m_ld32(m, x21 + 0x10u) == 0u) &&
        (m_ld32(m, x21 + 0x28u) == 0u) &&
        (m_ld32(m, x21 + 0x40u) == 0u) &&
        (m_ld32(m, x21 + 0x58u) == 0u);
    bool     queues_clean =
        (w23 <= 0) &&
        ((fl_22 & 9u) == 0u) &&
        rings_empty &&
        !drop_pend;
    bool     fsub_dense   = acnh_perf_dense_island_active();
    bool     fsub_cam_cut = acnh_perf_is_cam_cut_cooldown();
    bool     hyst_hit     = false;
    if (queues_clean && cam_ok && fsub_dense && !fsub_cam_cut &&
        s_t34_fsub_hyst.valid != 0u &&
        s_t34_fsub_hyst.heap_epoch == cur_heap_ep &&
        s_t34_fsub_hyst.mem == m &&
        s_t34_fsub_hyst.x19 == x19 &&
        s_t34_fsub_hyst.scene_epoch == cur_epoch &&
        s_t34_fsub_hyst.last_n8 == pre_n8 &&
        s_t34_a1f70_saw_active == 0u &&
        s_t34_fe30_saw_active == 0u &&
        s_t34_ff60_saw_active == 0u &&
        s_t34_fb00_saw_bit2 == 0u &&
        t34_fsub_pending_clean(m, x19, mgr0) &&
        (fabsf(cam_px - s_t34_fsub_hyst.ref_px) + fabsf(cam_pz - s_t34_fsub_hyst.ref_pz) < 14.0f) &&
        (fabsf(cam_tx - s_t34_fsub_hyst.ref_tx) + fabsf(cam_tz - s_t34_fsub_hyst.ref_tz) < 14.0f) &&
        s_t34_fsub_hyst.streak < 30u) {
        hyst_hit = true;
    }
    bool     fsub_15hz_odd = false;
    if (!hyst_hit && queues_clean && fsub_dense && !fsub_cam_cut &&
        acnh_perf_cpu_gov_level() >= 3u &&
        t34_ev_active(m) == 0 &&
        (acnh_perf_get_frame_count32() & 1u) != 0u &&
        s_t34_a1f70_saw_active == 0u &&
        s_t34_fe30_saw_active == 0u &&
        s_t34_ff60_saw_active == 0u &&
        s_t34_fb00_saw_bit2 == 0u &&
        t34_fsub_pending_clean(m, x19, mgr0)) {
        // Wave Q16: Steady walking dense outdoor FieldObjSubMgr::calcP3 15 Hz trim when all
        // edit/drop/ring/pending/retry queues are empty and no entry timers/syncs are active!
        fsub_15hz_odd = true;
    }
    uint32_t did_compact = 0u;
    if (!hyst_hit && !fsub_15hz_odd) {
        if ((fl_22 & 9u) != 0u) {
            w20     = fl_22 & 1u;
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_014a1d90, 0x014a1d90ull, 0x0149f7c0ull);
            w20 |= (uint32_t)c->x[0];
        }
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_014a1f70, 0x014a1f70ull, 0x0149f7ccull);
        did_compact = (w20 | (uint32_t)c->x[0]) & 1u;
    }
#else
    if ((fl_22 & 9u) != 0u) {
        w20     = fl_22 & 1u;
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_014a1d90, 0x014a1d90ull, 0x0149f7c0ull);
        w20 |= (uint32_t)c->x[0];
    }
    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_014a1f70, 0x014a1f70ull, 0x0149f7ccull);
    uint32_t did_compact = (w20 | (uint32_t)c->x[0]) & 1u;
#endif
    if (did_compact != 0u) {
        uint32_t x23 = x19 + 0x18e08u;
        int32_t  n8  = (int32_t)m_ld32(m, x23);
        int32_t  w24 = 0;
        if (n8 >= 1) {
            uint32_t base26 = x19 + 0x278u;
            uint32_t cur20  = base26;
            for (int32_t w25 = 0; w25 < n8; w25++, cur20 += 0x50u) {
                if ((m_ld8(m, cur20 + 0x44u) & 8u) != 0u) {
                    if (w25 != w24) {
                        uint32_t dst = ((uint32_t)w24 > 0x3e7u)
                                           ? base26
                                           : (uint32_t)((int64_t)x19 + (int64_t)w24 * 0x50 + 0x278);
                        c->x[0] = (uint64_t)dst;
                        c->x[1] = (uint64_t)cur20;
                        t34_call_hle(c, hle_game_014d9d60, 0x014d9d60ull, 0x0149f83cull);
                        c->x[0] = (uint64_t)cur20;
                        t34_call_hle(c, hle_game_014d9e20, 0x014d9e20ull, 0x0149f844ull);
                        n8 = (int32_t)m_ld32(m, x23);
                    }
                    w24++;
                }
            }
        }
        m_st32(m, x23, (uint32_t)w24);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M M4 + Wave Q5 + Wave Q13 + Wave Q14 Rank 3: Skip redundant idle sub-loops
    // (0x014a1f70 / 0x0149fb00 / 0x0149fcd0 / 0x0149fe30 / 0x0149ff60) on dense Island while
    // camera moved < 14.0u & all 4 rings empty & drop queue empty & did_compact == 0 & unchanged
    // count & no active entry timers (instant 0-latency wake on any edit/drop/timer/cam_cut,
    // 1 Hz full refresh at streak == 30). Falls back to 15 Hz idle throttle if camera unavailable.
    bool skip_fsub_xlink = false;
    bool skip_fsub_fb00  = false;
    {
        static uint32_t s_fsub_idle_streak  = 0u;
        static uint32_t s_fsub_fb00_phase   = 0u;
        static uint32_t s_fsub_last_x19     = 0u;
        static uint32_t s_fsub_last_heap_ep = 0u;
        static uint32_t s_fsub_last_n8      = 0xffffffffu;
        uint32_t cur_n8 = m_ld32(m, x19 + 0x18e08u);
        bool queues_idle =
            (x19 == s_fsub_last_x19) &&
            (cur_heap_ep == s_fsub_last_heap_ep) &&
            (cur_n8 == s_fsub_last_n8) &&
            (did_compact == 0u) &&
            queues_clean &&
            fsub_dense;
        if (queues_idle) {
            if (hyst_hit) {
                skip_fsub_fb00 = true;
                s_t34_fsub_hyst.streak++;
            } else if (fsub_15hz_odd) {
                skip_fsub_fb00 = true;
            } else if (!cam_ok) {
                skip_fsub_fb00 = ((s_fsub_fb00_phase++ & 1u) != 0u);
            }
            if (s_fsub_idle_streak < 30u) {
                s_fsub_idle_streak++;
            } else {
                skip_fsub_xlink = true;
            }
        } else {
            s_fsub_idle_streak    = 0u;
            s_fsub_fb00_phase     = 0u;
            s_fsub_last_x19       = x19;
            s_fsub_last_heap_ep   = cur_heap_ep;
            s_fsub_last_n8        = cur_n8;
            s_t34_fe30_saw_active = 1u;
            s_t34_a1f70_saw_active = 1u;
            s_t34_ff60_saw_active = 1u;
            s_t34_fb00_saw_bit2   = 1u;
            s_t34_fsub_hyst.valid = 0u;
            __atomic_store_n(&s_t34_fsub_dirty_seq,
                             __atomic_load_n(&s_t34_fsub_dirty_seq, __ATOMIC_RELAXED) + 1u,
                             __ATOMIC_RELAXED);
        }
    }
    if (!skip_fsub_fb00)
#endif
    {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_0149fb00, 0x0149fb00ull, 0x0149f870ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (!skip_fsub_xlink)
#endif
    {
        static const uint32_t k_gots[4] = { 0x042e23e8u, 0x042e23f0u, 0x042e23f8u, 0x042e2400u };
        static const uint32_t k_offs[4] = { 0x14428u,    0x14498u,    0x144d0u,    0x14460u    };
        static const uint64_t k_lrs[4]  = { 0x0149f8acull, 0x0149f8e0ull, 0x0149f914ull, 0x0149f948ull };
        for (uint32_t k = 0u; k < 4u; k++) {
            m_st64(m, sp32 + 0x00u, 0ull);
            m_st64(m, sp32 + 0x08u, sp + 0x10ull);
            m_st64(m, sp32 + 0x10u, m_ld64(m, k_gots[k]) + 0x10ull);
            m_st8(m, sp32 + 0x18u, 0u);
            m_st64(m, sp32 + 0x20u, 0ull);
            m_st8(m, sp32 + 0x28u, 1u);
            c->x[0] = (uint64_t)(x19 + k_offs[k]);
            c->x[1] = sp;
            t34_call_hle(c, hle_game_026500d0, 0x026500d0ull, k_lrs[k]);
        }
    }

    m_st16(m, x22, (uint16_t)(m_ld16(m, x22) & 0xfffeu));
#ifndef GAME_HOT_HLE_STANDALONE
    if (!skip_fsub_fb00)
#endif
    {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_0149fcd0, 0x0149fcd0ull, 0x0149f95cull);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (!skip_fsub_fb00 || s_t34_fe30_saw_active != 0u)
#endif
    {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_0149fe30, 0x0149fe30ull, 0x0149f964ull);
    }

    t34_0149f6e0_drain_ring_vcall(c, x21 + 0x00u, 0x0149f9a0ull);
    m_st32(m, x19 + 0x143d4u, 0u);
    m_st32(m, x21 + 0x10u, 0u);

    t34_0149f6e0_drain_ring_vcall(c, x21 + 0x18u, 0x0149f9fcull);
    m_st32(m, x19 + 0x143ecu, 0u);
    m_st32(m, x21 + 0x28u, 0u);

    {
        int32_t cnt = (int32_t)m_ld32(m, x21 + 0x40u);
        for (int32_t i = 0; i < cnt; i++) {
            int32_t  cap  = (int32_t)m_ld32(m, x21 + 0x38u);
            int32_t  head = (int32_t)m_ld32(m, x21 + 0x3cu);
            uint64_t buf  = m_ld64(m, x21 + 0x30u);
            int32_t  sum  = (int32_t)((uint32_t)i + (uint32_t)head);
            int32_t  wrap = (sum < cap) ? 0 : cap;
            int32_t  idx  = (int32_t)((uint32_t)i + (uint32_t)(head - wrap));
            c->x[0]       = (uint64_t)((int64_t)buf + (int64_t)idx * 0x18);
            t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149fa54ull);
            cnt = (int32_t)m_ld32(m, x21 + 0x40u);
        }
        m_st32(m, x19 + 0x14404u, 0u);
        m_st32(m, x21 + 0x40u, 0u);
    }

    t34_0149f6e0_drain_ring_vcall(c, x21 + 0x48u, 0x0149fab0ull);
    m_st32(m, x19 + 0x1441cu, 0u);
    m_st32(m, x21 + 0x58u, 0u);

#ifndef GAME_HOT_HLE_STANDALONE
    if (!skip_fsub_fb00)
#endif
    {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_0149ff60, 0x0149ff60ull, 0x0149fad8ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    if (!hyst_hit && !fsub_15hz_odd) {
        uint32_t post_n8 = m_ld32(m, x19 + 0x18e08u);
        if (cam_ok && fsub_dense && !fsub_cam_cut && queues_clean && did_compact == 0u &&
            post_n8 == pre_n8 &&
            t34_heap_epoch() == cur_heap_ep &&
            s_t34_a1f70_saw_active == 0u && s_t34_fe30_saw_active == 0u &&
            s_t34_ff60_saw_active == 0u && s_t34_fb00_saw_bit2 == 0u) {
            s_t34_fsub_hyst.mem         = m;
            s_t34_fsub_hyst.heap_epoch  = cur_heap_ep;
            s_t34_fsub_hyst.x19         = x19;
            s_t34_fsub_hyst.scene_epoch = cur_epoch;
            s_t34_fsub_hyst.last_n8     = post_n8;
            s_t34_fsub_hyst.ref_px      = cam_px;
            s_t34_fsub_hyst.ref_pz      = cam_pz;
            s_t34_fsub_hyst.ref_tx      = cam_tx;
            s_t34_fsub_hyst.ref_tz      = cam_tz;
            s_t34_fsub_hyst.streak      = 0u;
            s_t34_fsub_hyst.valid       = 1u;
        } else {
            s_t34_fsub_hyst.valid = 0u;
            if (post_n8 != pre_n8 || s_t34_fe30_saw_active != 0u ||
                s_t34_a1f70_saw_active != 0u || s_t34_ff60_saw_active != 0u) {
                __atomic_store_n(&s_t34_fsub_dirty_seq,
                                 __atomic_load_n(&s_t34_fsub_dirty_seq, __ATOMIC_RELAXED) + 1u,
                                 __ATOMIC_RELAXED);
            }
        }
    }
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave G (G5) — P0 Fast-Path Pack (5 PCs)
//   0x0102e370, 0x010262b0, 0x01dbab20, 0x010d45c0, 0x010c2a10
// ============================================================================

// 35. 0x0102e370: Actor vfn +0x168 virtual thunk (3 insns COLD)
ACNH_HOT void hle_game_0102e370(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       fn = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0x168u);
    c->x[1]           = fn;
    t34_tail_call(c, fn);
}

// 36. 0x010262b0: Actor setUniformScale (4 insns COLD)
ACNH_HOT void hle_game_010262b0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t s  = v_get_u32(c, 0u);
    m_st32(m, x0 + 0x2a0u, s);
    m_st32(m, x0 + 0x2a4u, s);
    m_st32(m, x0 + 0x2a8u, s);
}

// 37. 0x01dbab20: 1-insn thunk -> hle_game_01043e50 (COLD)
ACNH_HOT void hle_game_01dbab20(Cpu *c) {
    t34_tail_hle(c, hle_game_01043e50, 0x01043e50ull);
}

// 38. 0x010d45c0: JobQueue::submitTask (49 insns HOT, 0.72% self!)
//     Inlines 0x029904f0 (3-insn SafeString copy) and direct-calls hle_game_03201820.
ACNH_HOT void hle_game_010d45c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint64_t q20 = m_ld64(m, x19 + 0x20u);
    if (q20 == 0ull) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xa0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x20 = (uint32_t)c->x[1];
    m_st64(m, sp32 + 0x20u, m_ld64(m, 0x042d5158u) + 0x10ull);
    m_st64(m, sp32 + 0x60u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp32 + 0x68u, m_ld64(m, 0x042d0660u));

    uint64_t dep = m_ld64(m, x20 + 0x18u);
    m_st8(m, sp32 + 0x29u, 0u);
    m_st8(m, sp32 + 0x28u, (dep != 0ull) ? 1u : 0u);
    m_st8(m, sp32 + 0x2au, (uint8_t)m_ld32(m, x20));

    m_st64(m, sp32 + 0x30u, 0ull);
    m_st64(m, sp32 + 0x38u, m_ld64(m, x19 + 0x08u));
    m_st64(m, sp32 + 0x40u, m_ld64(m, x20 + 0x08u));
    m_st64(m, sp32 + 0x48u, m_ld64(m, x20 + 0x10u));
    m_st64(m, sp32 + 0x50u, 0ull);
    m_st64(m, sp32 + 0x58u, m_ld64(m, x20 + 0x20u));
    // Inlined 0x029904f0(sp+0x60, x20+0x28): [sp+0x68] = [x20+0x30]
    m_st64(m, sp32 + 0x68u, m_ld64(m, x20 + 0x30u));

    m_st64(m, sp32 + 0x08u, 0ull);
    m_st64(m, sp32 + 0x10u, sp + 0x20ull);
    m_st64(m, sp32 + 0x18u, m_ld64(m, x20 + 0x18u));

    c->x[0] = m_ld64(m, x19 + 0x20u);
    c->x[1] = sp + 0x08ull;
    t34_call_hle(c, hle_game_03201820, 0x03201820ull, 0x010d4670ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 39. 0x010c2a10: AsysParalellExecutor::submit (31 insns COLD)
//     Inlines 0x029904f0 and direct-calls intra-TU hle_game_010d45c0.
ACNH_HOT void hle_game_010c2a10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x20 = (uint32_t)c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t vt  = m_ld64(m, 0x042d0668u) + 0x10ull;

    m_st64(m, sp32 + 0x20u, x19);
    m_st64(m, sp32 + 0x28u, 0ull);
    m_st64(m, sp32 + 0x30u, 0ull);
    m_st64(m, sp32 + 0x38u, 0ull);
    m_st32(m, sp32 + 0x18u, 1u);
    m_st64(m, sp32 + 0x08u, vt);
    m_st64(m, sp32 + 0x10u, 0x039c0c57ull);
    m_st64(m, sp32 + 0x40u, vt);
    // Inlined 0x029904f0(sp+0x40, sp+0x08): [sp+0x48] = 0x039c0c57
    m_st64(m, sp32 + 0x48u, 0x039c0c57ull);

    c->x[0] = (uint64_t)(x20 + 0x18u);
    c->x[1] = sp + 0x18ull;
    t34_call_hle(c, hle_game_010d45c0, 0x010d45c0ull, 0x010c2a7cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave H — FtrActor vt+0x180 & General P1 COLD Pack (7 PCs)
//   0x015e6eb0, 0x01e5a550, 0x01047130, 0x01e712f0, 0x01e887f0, 0x0149d960, 0x01dbb050
// ============================================================================

// Shared helper: Walk Actor component intrusive list at [actor+0xa8] matching RTTI check vfn+0x10.
static uint64_t t34_find_comp_rtti(Cpu *c, uint64_t actor_va,
                                   uint32_t guard_got, uint32_t rtti_got, uint32_t vtbl_got,
                                   uint64_t lr_acq, uint64_t lr_rel, uint64_t lr_vcall) {
    uint8_t *m    = c->mem;
    uint32_t a32  = (uint32_t)actor_va;
    uint64_t head = m_ld64(m, a32 + 0xb0u);
    uint64_t sent = actor_va + 0xa8ull;
    if (head == sent) {
        return 0ull;
    }
    uint32_t guard_va  = m_ldp32(m, guard_got);
    uint64_t rtti_va   = m_ld64(m, rtti_got);
    uint64_t rtti_vtbl = m_ld64(m, vtbl_got) + 0x10ull;
    int64_t  off       = (int64_t)(int32_t)m_ld32(m, a32 + 0xbcu);
    uint64_t neg_off   = 0ull - (uint64_t)off;
    uint64_t end_comp  = sent - (uint64_t)off;
    uint64_t comp      = head - (uint64_t)off;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8: Hoist one-time C++ guard_va check out of the component linked-list loop.
    if (__builtin_expect((t34_ldarb(m, guard_va) & 1u) == 0u, 0)) {
        c->x[0] = (uint64_t)guard_va;
        t34_call(c, 0x0320e3e0ull, lr_acq);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, (uint32_t)rtti_va, rtti_vtbl);
            c->x[0] = (uint64_t)guard_va;
            t34_call(c, 0x0320e3f0ull, lr_rel);
        }
    }
#endif

    do {
#ifdef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect((t34_ldarb(m, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t34_call(c, 0x0320e3e0ull, lr_acq);
            if ((uint32_t)c->x[0] != 0u) {
                m_st64(m, (uint32_t)rtti_va, rtti_vtbl);
                c->x[0] = (uint64_t)guard_va;
                t34_call(c, 0x0320e3f0ull, lr_rel);
            }
        }
#endif
        uint64_t fn10 = m_ld64(m, m_ldp32(m, (uint32_t)comp) + 0x10u);
        c->x[0]       = comp;
        c->x[1]       = rtti_va;
        t34_call(c, fn10, lr_vcall);
        if (comp != 0ull && (c->x[0] & 1ull) != 0ull) {
            return comp;
        }
        uint64_t next_node = m_ld64(m, (uint32_t)(comp + (uint64_t)off) + 8u);
        comp = next_node + neg_off;
    } while (comp != end_comp);

    return 0ull;
}

// Shared helper: Exact 3-byte unrolled SafeString length loop matching 0x01dbbb00..0x01dbbb40.
static uint32_t t34_safestr_len_0x80000(const uint8_t *m, uint32_t ptr, uint8_t nul) {
    uint32_t i = 0u;
    for (;;) {
        if (m_ld8(m, ptr + i) == nul) return i;
        if (m_ld8(m, ptr + i + 1u) == nul) return i + 1u;
        if (m_ld8(m, ptr + i + 2u) == nul) return i + 2u;
        uint32_t chk = i + 2u;
        i += 3u;
        if ((chk >> 19) != 0u) {
            return 0u;
        }
    }
}

// Wave Q8: Fast inline SafeString::assureTerminationImpl for vtbl+0x18 == 0x010019c0 (1-insn ret)
// and 0x02990780 (BufferedSafeString null-term). Eliminates 15-25 virtual dispatches/f in Player P1.
static inline void t34_assure_termination(Cpu *c, uint64_t str_obj, uint64_t lr) {
    uint8_t *m   = c->mem;
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)str_obj) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x010019c0ull, 1)) {
        return;
    }
    if (__builtin_expect(vfn == 0x02990780ull, 1)) {
        uint32_t o32 = (uint32_t)str_obj;
        uint32_t buf = m_ldp32(m, o32 + 8u);
        int32_t  cap = (int32_t)m_ld32(m, o32 + 0x10u);
        m_st8(m, (uint32_t)((int64_t)buf + (int64_t)cap - 1ll), 0u);
        return;
    }
#endif
    c->x[0] = str_obj;
    t34_call(c, vfn, lr);
}

// 43. 0x015e6eb0: FtrActor vt+0x180 -> StateMachine::exec(self + 0x278) (2 insns COLD)
ACNH_HOT void hle_game_015e6eb0(Cpu *c) {
    c->x[0] += 0x278ull;
    t34_tail_hle(c, hle_game_02f06900, 0x02f06900ull);
}

// 44. 0x01e5a550: PlayerBase::calcPhase1 thunk -> 0x017bde90 (1 insn COLD)
ACNH_HOT void hle_game_01e5a550(Cpu *c) {
    t34_tail_hle(c, hle_game_017bde90, 0x017bde90ull);
}

// 45. 0x01047130: ModelComponent anim-ready flag leaf (12 insns COLD)
ACNH_HOT void hle_game_01047130(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       x8 = m_ld64(m, (uint32_t)c->x[0] + 0x890u);
    if (x8 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t p32 = (uint32_t)x8;
    if (m_ld8(m, p32 + 0xa6u) == 0u) {
        c->x[0] = 1ull;
        return;
    }
    c->x[0] = (m_ld8(m, p32 + 0xacu) != 0u) ? 1ull : 0ull;
}

// 46. 0x01e712f0: GetActivePlayerId (41 insns COLD, sret in x8)
ACNH_HOT void hle_game_01e712f0(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];
    uint64_t       x19      = c->x[8];

    t34_call(c, 0x01e25d30ull, 0x01e71304ull);
    uint64_t x20 = c->x[0];
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e7130cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = x19;
        c->x[1]  = x20;
        c->x[30] = saved_lr;
        t34_tail_hle(c, hle_game_01da3fc0, 0x01da3fc0ull);
        return;
    }

    t34_call(c, 0x01e25d00ull, 0x01e71328ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t x8 = m_ld64(m, m_ldp32(m, 0x042d3e00u));
        if (x8 != 0ull) {
            x20     = x8 + 0xd2dull;
            c->x[0] = x20;
            t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e71348ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0]  = x19;
                c->x[1]  = x20;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_01da3fc0, 0x01da3fc0ull);
                return;
            }
        }
    }

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    if (mgr != 0ull) {
        c->x[0] = mgr;
        c->x[8] = x19;
        t34_call_hle(c, hle_game_01bc8610, 0x01bc8610ull, 0x01e71364ull);
        c->x[0] = x19;
        t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e7136cull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0]  = x19;
    c->x[1]  = m_ld64(m, 0x042e4e28u);
    c->x[30] = saved_lr;
    t34_tail_hle(c, hle_game_01da3fc0, 0x01da3fc0ull);
}

// 47. 0x01e887f0: CheckPlayerEventFlag (23 insns COLD)
ACNH_HOT void hle_game_01e887f0(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_sp = c->sp;
    uint64_t       saved_lr = c->x[30];
    uint32_t       w19      = (uint32_t)c->x[1];
    uint64_t       sp       = saved_sp - 0x20ull;
    c->sp                   = sp;

    t34_call(c, 0x01e25d00ull, 0x01e88804ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = m_ld64(m, 0x042d1d60u);
        c->x[1]  = (uint64_t)w19;
        c->x[2]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        t34_tail_call(c, 0x01e88850ull);
        return;
    }

    c->x[8] = sp + 8ull;
    t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01e8882cull);
    c->x[0] = sp + 8ull;
    c->x[1] = (uint64_t)w19;
    c->x[2] = 1ull;
    t34_call(c, 0x01e88850ull, 0x01e8883cull);
    c->x[0]  = c->x[0] & 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 48. 0x0149d960: FieldObjSubMgr::calcPhase1Main (264 insns COLD)
ACNH_HOT void hle_game_0149d960(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xa0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x22 = x19 + 0x18e08u;

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t34_call_hle(c, hle_game_01bc82d0, 0x01bc82d0ull, 0x0149d9a0ull);
    if ((uint32_t)c->x[0] >= 2u) {
        c->x[0] = sp + 0x28ull;
        c->x[1] = 0xeull;
        t34_call(c, 0x01da23c0ull, 0x0149d9b4ull);
        c->x[0] = sp + 0x28ull;
        t34_call(c, 0x01da2400ull, 0x0149d9bcull);
        c->x[0] = sp + 0x28ull;
        t34_call(c, 0x01571be0ull, 0x0149d9c4ull);
        c->x[0] = sp + 0x28ull;
        t34_call(c, 0x01571af0ull, 0x0149d9ccull);
    }

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e60u));
    t34_call(c, 0x014bfa50ull, 0x0149d9dcull);

    if ((int32_t)m_ld32(m, x22 + 8u) >= 1) {
        uint32_t x24 = x19 + 0x13e58u;
        uint32_t x25 = x19 + 0x13f18u;
        uint64_t x23 = 0ull;
        uint32_t x27 = x24;
        uint32_t x26 = x25;
        do {
            uint32_t x1_arg = (x23 < 0x18ull) ? x27 : x24;
            uint32_t x21    = (x23 < 0x18ull) ? x26 : x25;
            c->x[0] = sp + 0x28ull;
            c->x[1] = (uint64_t)x1_arg;
            t34_call(c, 0x014d4a90ull, 0x0149da28ull);
            c->x[0] = sp + 0x28ull;
            c->x[1] = 0ull;
            t34_call(c, 0x014d5b30ull, 0x0149da34ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x28ull;
                t34_call(c, 0x014d5db0ull, 0x0149da40ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = sp + 0x28ull;
                    c->x[1] = 1ull;
                    c->x[2] = 0ull;
                    c->x[3] = 0ull;
                    t34_call(c, 0x014d5ca0ull, 0x0149da58ull);
                    c->x[0] = sp + 0x10ull;
                    c->x[1] = 0xeull;
                    t34_call(c, 0x01da23c0ull, 0x0149da64ull);
                    c->x[0] = sp + 0x10ull;
                    t34_call(c, 0x01da2400ull, 0x0149da6cull);
                    c->x[0] = sp + 0x10ull;
                    c->x[1] = sp + 0x30ull;
                    c->x[2] = (uint64_t)x21;
                    c->x[3] = 1ull;
                    t34_call(c, 0x01da27b0ull, 0x0149da80ull);
                    c->x[0] = sp + 0x10ull;
                    t34_call(c, 0x01571af0ull, 0x0149da88ull);
                }
            }
            x23++;
            x27 += 8u;
            x26 += 0x10u;
        } while ((int64_t)x23 < (int64_t)(int32_t)m_ld32(m, x22 + 8u));
    }

    int32_t n0 = (int32_t)m_ld32(m, x22);
    m_st32(m, x22 + 8u, 0u);
    if (n0 >= 1) {
        int32_t  w20 = 0;
        uint32_t x21 = x19 + 0x278u;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q11 (Cut #8b): Hoist n0 & walk native pointer ep so skipped entries avoid lwbrx!
        const uint8_t *ep = m + x21;
        do {
            if (__builtin_expect((ep[0x44u] & 8u) != 0u, 0)) {
                c->x[0] = (uint64_t)x21;
                t34_call(c, 0x014da400ull, 0x0149dac8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    if ((int16_t)m_ld16(m, x21) == -2) {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(uint32_t)w20;
                        c->x[2] = 0ull;
                        t34_call(c, 0x014a1a70ull, 0x0149dae8ull);
                    } else {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)x21;
                        t34_call(c, 0x014a1b60ull, 0x0149daf4ull);
                    }
                }
                n0 = (int32_t)m_ld32(m, x22);
            }
            w20++;
            x21 += 0x50u;
            ep  += 0x50u;
        } while (w20 < n0);
#else
        do {
            if ((m_ld8(m, x21 + 0x44u) & 8u) != 0u) {
                c->x[0] = (uint64_t)x21;
                t34_call(c, 0x014da400ull, 0x0149dac8ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    if ((int16_t)m_ld16(m, x21) == -2) {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)(uint32_t)w20;
                        c->x[2] = 0ull;
                        t34_call(c, 0x014a1a70ull, 0x0149dae8ull);
                    } else {
                        c->x[0] = (uint64_t)x19;
                        c->x[1] = (uint64_t)x21;
                        t34_call(c, 0x014a1b60ull, 0x0149daf4ull);
                    }
                }
            }
            w20++;
            x21 += 0x50u;
        } while (w20 < (int32_t)m_ld32(m, x22));
#endif
    }

    uint32_t x20_fl = m_ldp32(m, 0x042e23d0u);
    int      chk_ev = ((m_ld8(m, x20_fl) & 0x10u) != 0u);
    if (!chk_ev) {
        m_st64(m, sp32 + 0x28u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x30u, 0x0397fad6ull); // "ValidateVillageSave"
        c->x[0] = sp + 0x28ull;
        t34_call(c, 0x01f44ad0ull, 0x0149db38ull);
        chk_ev = ((uint32_t)c->x[0] == 1u);
    }
    if (chk_ev) {
        c->x[0] = 0x526b4f86ull;
        t34_call(c, 0x01fed4e0ull, 0x0149db4cull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x0149dd80ull, 0x0149db58ull);
            m_st16(m, x20_fl, (uint16_t)(m_ld16(m, x20_fl) | 0x10u));
        }
    }

    t34_call(c, 0x0149de60ull, 0x0149db68ull);

    for (uint32_t off = 0x28u; off <= 0x100u; off += 0x18u) {
        uint8_t b = m_ld8(m, x22 + off);
        if (b != 0u) {
            m_st8(m, x22 + off, (uint8_t)(b - 1u));
        }
    }

    {
        int32_t n1 = (int32_t)m_ld32(m, x22);
        if (n1 > 0) {
            int32_t  w21 = 0;
            uint32_t x20 = x19 + 0x278u;
            do {
                if ((m_ld8(m, x20 + 0x44u) & 8u) != 0u) {
                    c->x[0] = (uint64_t)x20;
                    t34_call(c, 0x014da490ull, 0x0149dc2cull);
                    n1 = (int32_t)m_ld32(m, x22);
                }
                w21++;
                x20 += 0x50u;
            } while (w21 < n1);
        }
    }

    t34_call(c, 0x014c2960ull, 0x0149dc44ull);

    {
        uint32_t flag_va = m_ldp32(m, 0x042e23a0u);
        uint32_t arr_va  = m_ldp32(m, 0x042e2398u);
        m_st8(m, flag_va, 0u);
        for (uint32_t k = 0u; k < 16u; k++) {
            uint32_t entry = arr_va + k * 0x18u;
            if (m_ld32(m, entry + 8u) != 0xffffff85u) {
                float s2 = m_ldf32(m, entry + 0x10u);
                if (s2 >= 5.0f) {
                    m_st32(m, entry + 0x10u, 0x3f800000u);
                    m_st32(m, entry + 8u, 0xffffff85u);
                    m_st32(m, entry + 0xcu, 0xffffff85u);
                } else {
                    m_stf32(m, entry + 0x10u, s2 + 0.25f);
                    m_st8(m, flag_va, 1u);
                }
            }
        }
    }

    for (uint32_t k = 0u; k < 24u; k++) {
        uint32_t x21 = x19 + 0x14098u + (k << 4);
        if (m_ld32(m, x21 + 8u) != 0xffffffffu) {
            c->x[0] = sp;
            c->x[1] = (uint64_t)x21;
            t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x0149dd14ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = sp;
            c->x[2] = 0ull;
            t34_call(c, 0x0149e070ull, 0x0149dd24ull);
            c->x[0] = sp;
            t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149dd2cull);
        }
#ifndef GAME_HOT_HLE_STANDALONE
        else {
            // Wave E6: Empty slot ([x21+8] == 0xffffffff) — skip redundant GridPos ctor/copy/dtor
            // (0x0152b340 / 0x0152b400 / 0x0152b3e0); preserve exact [x21+0xc] == 0xffffffff!
            if (m_ld32(m, x21 + 0xcu) != 0xffffffffu) {
                m_st32(m, x21 + 0xcu, 0xffffffffu);
            }
            continue;
        }
#endif
        c->x[0] = sp + 0x28ull;
        c->x[1] = 0xffffffffull;
        c->x[2] = 0xffffffffull;
        t34_call_hle(c, hle_game_0152b340, 0x0152b340ull, 0x0149dd3cull);
        c->x[0] = (uint64_t)x21;
        c->x[1] = sp + 0x28ull;
        t34_call(c, 0x0152b400ull, 0x0149dd48ull);
        c->x[0] = sp + 0x28ull;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0149dd50ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 49. 0x01dbb050: PlayerSub::calcPhase1 (972 insns COLD, 0.40 ms/f!)
static inline uint32_t t34_01dbb050_get_motion_kind(Cpu *c, uint32_t x19, uint8_t nul_ch, uint64_t lr) {
    const uint8_t *m = c->mem;
    if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) != nul_ch) {
        return 0x15u;
    }
    if (m_ld8(m, x19 + 0xabf8u) != 0u) {
        return 0x1eu;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    (void)lr;
    return (uint32_t)m_ld8(m, x19 + 0xab98u);
#else
    c->x[0] = (uint64_t)(x19 + 0xab98u);
    t34_call(c, 0x01150650ull, lr);
    return (uint32_t)c->x[0];
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct {
    const uint8_t *mem;
    uint32_t       heap_epoch;
    uint32_t       x19;
    // Unarmed 0x01dbbf80 + 0x01ea28f0 cache
    uint32_t       unarmed_mdl8a8;
    uint32_t       unarmed_id1;
    uint64_t       unarmed_hg_item;
    uint64_t       unarmed_gl_item;
    uint32_t       unarmed_fcnt;
    uint8_t        unarmed_valid;
    // Steady facial/headgear appearance cache (0x01dbc380 + 0x01dbc570)
    uint32_t       app_mdl8a8;
    uint64_t       app_w0;
    uint64_t       app_w1;
    uint64_t       app_hg_item;
    uint64_t       app_gl_item;
    uint32_t       app_fcnt;
    uint8_t        app_valid;
    // 0-ULP 30 Hz Coat substring cache
    uint32_t       coat_a_top;
    uint32_t       coat_mc;
    uint32_t       coat_str_va;
    uint64_t       coat_str_hash;
    uint8_t        coat_has;
    uint8_t        coat_valid;
    // 0-ULP 30 Hz ClothComp RTTI lookup caches (top & bottom)
    uint32_t       top_actor;
    uint32_t       top_vt;
    uint32_t       top_prev;
    uint32_t       top_head;
    uint32_t       top_cnt;
    uint64_t       top_comp;
    uint64_t       top_comp_vt;
    uint8_t        top_valid;
    uint32_t       bot_actor;
    uint32_t       bot_vt;
    uint32_t       bot_prev;
    uint32_t       bot_head;
    uint32_t       bot_cnt;
    uint64_t       bot_comp;
    uint64_t       bot_comp_vt;
    uint8_t        bot_valid;
} T34PlayerSubCache;

typedef struct __attribute__((aligned(32))) {
    T34PlayerSubCache slots[4];
} T34PlayerSubCoreBank;

static T34PlayerSubCoreBank s_t34_psub_cache[3] __attribute__((aligned(32)));

static inline T34PlayerSubCache *t34_psub_cache_get(const uint8_t *m, uint32_t x19) {
    uint32_t core  = t34_core_idx3();
    uint32_t slot  = (x19 >> 6) & 3u;
    uint32_t epoch = t34_heap_epoch();
    T34PlayerSubCache *e = &s_t34_psub_cache[core].slots[slot];
    if (e->mem != m || e->x19 != x19 || e->heap_epoch != epoch) {
        memset(e, 0, sizeof(*e));
        e->mem        = m;
        e->x19        = x19;
        e->heap_epoch = epoch;
    }
    return e;
}

static inline uint64_t t34_psub_active_item8(const uint8_t *m, uint32_t slot_ptr_va) {
    uint32_t p = m_ldp32(m, slot_ptr_va);
    if (p == 0u || !t34_va_ok((uint64_t)p, 0x40ull)) {
        return 0ull;
    }
    uint32_t idx = m_ld32(m, p + 0x10u) & 1u;
    return m_ld64(m, p + (idx << 5) + 0x14u);
}

static inline int t34_psub_hash_cstr(const uint8_t *m, uint32_t va, uint8_t nul_ch,
                                     uint64_t *out_hash) {
    if (va == 0u || !t34_va_ok((uint64_t)va, 64ull)) {
        return 0;
    }
    uint64_t h = 14695981039346656037ull;
    for (uint32_t i = 0u; i < 64u; i++) {
        uint8_t b = m_ld8(m, va + i);
        h ^= (uint64_t)b;
        h *= 1099511628211ull;
        if (b == nul_ch) {
            *out_hash = h ^ ((uint64_t)i << 56);
            return 1;
        }
    }
    return 0;
}
#endif

ACNH_HOT void hle_game_01dbb050(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x1e0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t x24 = x19 + 0xa7c0u;
#ifndef GAME_HOT_HLE_STANDALONE
    T34PlayerSubCache *psub_c   = t34_psub_cache_get(m, x19);
    const int          q9_steady = (acnh_perf_dense_island_active() &&
                                    !acnh_perf_is_cam_cut_cooldown()) ? 1 : 0;
    const uint32_t     q9_fcnt   = acnh_perf_get_frame_count32();
    const uint32_t     q9_mdl8a8 = m_ldp32(m, x19 + 0x8a8u);
#endif

    t34_call_hle(c, hle_game_017d1e80, 0x017d1e80ull, 0x01dbb080ull);
    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01032310, 0x01032310ull, 0x01dbb088ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t p21 = m_ldp32(m, x24);
        c->x[0]      = (uint64_t)(p21 + 0xccu);
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb09cull);
        uint32_t item_va = ((c->x[0] & 1ull) != 0ull) ? (p21 + 0xccu) : (p21 + 0xd4u);

#ifndef GAME_HOT_HLE_STANDALONE
        const uint32_t p800_pre = m_ldp32(m, x19 + 0xa800u);
        const uint32_t id1_pre  = (p800_pre != 0u && t34_va_ok((uint64_t)p800_pre, 0x38ull))
                                      ? m_ld32(m, p800_pre + (m_ld32(m, p800_pre + 0x10u) & 1u) * 0x14u + 0x1cu)
                                      : 0u;
        const uint32_t id2_pre  = (p21 != 0u && t34_va_ok((uint64_t)p21, 0x50ull))
                                      ? m_ld32(m, p21 + ((m_ld32(m, p21 + 0x10u) & 1u) << 5) + 0x28u)
                                      : 0u;
        const uint16_t tool_id  = m_ld16(m, item_va);
        const int      unarmed  = (tool_id == 0xfffeu && id2_pre == 0u &&
                                   m_ld8(m, x19 + 0xabf5u) == 0u && q9_mdl8a8 != 0u);
        const uint64_t hg_now   = t34_psub_active_item8(m, x19 + 0xa7d0u);
        const uint64_t gl_now   = t34_psub_active_item8(m, x19 + 0xa7c8u);
        int skip_unarmed = 0;
        if (q9_steady && unarmed &&
            psub_c->unarmed_valid != 0u &&
            psub_c->unarmed_mdl8a8 == q9_mdl8a8 &&
            psub_c->unarmed_id1 == id1_pre &&
            psub_c->unarmed_hg_item == hg_now &&
            psub_c->unarmed_gl_item == gl_now &&
            (uint32_t)(q9_fcnt - psub_c->unarmed_fcnt) < 15u) {
            skip_unarmed = 1;
            m_st32(m, sp32 + 0x138u, id1_pre);
        }
        if (!unarmed) {
            // Player equipped a tool or flag changed -> force immediate refresh on return to unarmed.
            psub_c->unarmed_valid = 0u;
        }
        if (!skip_unarmed)
#endif
        {
            c->x[1] = (uint64_t)item_va;
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x01dbbf80ull, 0x01dbb0b0ull);

            m_st32(m, sp32 + 0x138u, 0u);
            uint32_t p800 = m_ldp32(m, x19 + 0xa800u);
            uint32_t id1  = m_ld32(m, p800 + (m_ld32(m, p800 + 0x10u) & 1u) * 0x14u + 0x1cu);
            m_st32(m, sp32 + 0x138u, id1);
#ifndef GAME_HOT_HLE_STANDALONE
            int hair_ready = (id1 == 0u);
#endif
            if (id1 != 0u) {
                c->x[0] = sp + 0x38ull;
                c->x[1] = sp + 0x138ull;
                c->x[2] = 0ull;
                t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dbb0e8ull);
                uint64_t obj = m_ld64(m, sp32 + 0x38u);
                if (obj != 0ull) {
                    t34_01dc63d0_rtti_check(c, obj, 0x042fbd08u, 0x042fbd10u,
                                            m_ld64(m, 0x042e8f60u) + 0x10ull,
                                            sp32 + 0x41u,
                                            0x01dbbf1cull, 0x01dbbf44ull, 0x01dbb118ull);
                    uint64_t p20 = m_ld64(m, sp32 + 0x38u);
                    if (p20 != 0ull && m_ld8(m, sp32 + 0x40u) != 0u && m_ld8(m, sp32 + 0x41u) != 0u) {
                        uint32_t q22 = m_ldp32(m, x24);
                        c->x[0]      = (uint64_t)(q22 + 0xccu);
                        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb148ull);
                        c->x[1] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(q22 + 0xccu) : (uint64_t)(q22 + 0xd4u);
                        c->x[0] = p20;
                        t34_call(c, 0x01ea28f0ull, 0x01dbb15cull);
#ifndef GAME_HOT_HLE_STANDALONE
                        uint32_t h_mc = m_ldp32(m, (uint32_t)p20 + 0x60u);
                        if (h_mc != 0u && m_ldp32(m, h_mc + 0x8a8u) != 0u) {
                            hair_ready = 1;
                        }
#endif
                        if (m_ld8(m, x19 + 0xabf5u) != 0u) {
                            c->x[0] = (uint64_t)x19;
                            c->x[1] = 1ull;
                            t34_call(c, 0x01dbc140ull, 0x01dbb174ull);
                        }
                    }
                }
                c->x[0] = sp + 0x38ull;
                t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dbb17cull);
            }
#ifndef GAME_HOT_HLE_STANDALONE
            if (unarmed && hair_ready) {
                psub_c->unarmed_mdl8a8  = q9_mdl8a8;
                psub_c->unarmed_id1     = id1;
                psub_c->unarmed_hg_item = hg_now;
                psub_c->unarmed_gl_item = gl_now;
                psub_c->unarmed_fcnt    = q9_fcnt;
                psub_c->unarmed_valid   = 1u;
            }
#endif
        }

        uint32_t x20_ab = x19 + 0xab98u;
#ifndef GAME_HOT_HLE_STANDALONE
        {
            const uint64_t app_w0 = m_ld64(m, x20_ab);
            const uint64_t app_w1 = m_ld64(m, x20_ab + 8u);
            int skip_app = 0;
            if (q9_steady && q9_mdl8a8 != 0u &&
                psub_c->app_valid != 0u &&
                psub_c->app_mdl8a8 == q9_mdl8a8 &&
                psub_c->app_w0 == app_w0 &&
                psub_c->app_w1 == app_w1 &&
                psub_c->app_hg_item == hg_now &&
                psub_c->app_gl_item == gl_now &&
                (uint32_t)(q9_fcnt - psub_c->app_fcnt) < 10u) {
                skip_app = 1;
            }
            if (!skip_app) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)x20_ab;
                t34_call(c, 0x01dbc380ull, 0x01dbb190ull);
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x01dbc570ull, 0x01dbb198ull);
                if (q9_mdl8a8 != 0u) {
                    psub_c->app_mdl8a8  = q9_mdl8a8;
                    psub_c->app_w0      = app_w0;
                    psub_c->app_w1      = app_w1;
                    psub_c->app_hg_item = hg_now;
                    psub_c->app_gl_item = gl_now;
                    psub_c->app_fcnt    = q9_fcnt;
                    psub_c->app_valid   = 1u;
                } else {
                    psub_c->app_valid = 0u;
                }
            }
        }
#else
        c->x[0] = (uint64_t)x19;
        c->x[1] = (uint64_t)x20_ab;
        t34_call(c, 0x01dbc380ull, 0x01dbb190ull);
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x01dbc570ull, 0x01dbb198ull);
#endif

        uint32_t p24 = m_ldp32(m, x24);
        uint32_t id2 = m_ld32(m, p24 + ((m_ld32(m, p24 + 0x10u) & 1u) << 5) + 0x28u);
        m_st32(m, sp32 + 0x138u, id2);
        if (id2 != 0u) {
            c->x[0] = sp + 0x38ull;
            c->x[1] = sp + 0x138ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dbb1c4ull);
            uint64_t obj = m_ld64(m, sp32 + 0x38u);
            if (obj != 0ull) {
                t34_01dc63d0_rtti_check(c, obj, 0x042fbd18u, 0x042fbd20u,
                                        m_ld64(m, 0x042e8f60u) + 0x10ull,
                                        sp32 + 0x41u,
                                        0x01dbbf54ull, 0x01dbbf7cull, 0x01dbb1f4ull);
                uint64_t p21_b = m_ld64(m, sp32 + 0x38u);
                if (p21_b != 0ull && m_ld8(m, sp32 + 0x40u) != 0u && m_ld8(m, sp32 + 0x41u) != 0u) {
                    uint8_t  nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
                    uint32_t mk  = t34_01dbb050_get_motion_kind(c, x19, nul, 0x01dbb254ull);
                    c->x[0]      = p21_b;
                    c->x[1]      = (uint64_t)mk;
                    t34_call(c, 0x01ea1870ull, 0x01dbb260ull);
                }
            }
            c->x[0] = sp + 0x38ull;
            t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dbb268ull);
        }

        if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) != m_ld8(m, m_ldp32(m, 0x042d0660u))) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = 0ull;
            t34_call(c, 0x01dbc710ull, 0x01dbb290ull);
        }
    }

    // Half-asleep demo flag check
    {
        uint64_t a60 = m_ld64(m, m_ldp32(m, 0x042d2a60u));
        int      do_flag = 1;
        if (a60 != 0ull && m_ld32(m, (uint32_t)a60 + 0x15cu) != 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01db6da0, 0x01db6da0ull, 0x01dbb2b0ull);
            uint64_t x20 = c->x[0];
            c->x[8] = sp + 0x38ull;
            t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01dbb2bcull);
            c->x[0] = x20;
            t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01dbb2c4ull);
            uint8_t b20 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, (uint32_t)x20) : 0xffu;
            c->x[0] = sp + 0x38ull;
            t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01dbb2dcull);
            uint8_t b38 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, sp32 + 0x38u) : 0xffu;
            if (b20 != b38) {
                do_flag = 0;
            } else {
                t34_call_hle(c, hle_game_01e76d70, 0x01e76d70ull, 0x01dbb2f4ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    do_flag = 0;
                }
            }
        }
        if (do_flag) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01db6da0, 0x01db6da0ull, 0x01dbb300ull);
            m_st64(m, sp32 + 0x38u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 0x40u, 0x03976425ull); // "PlayerHalfAsleepDemoFlag"
            c->x[1] = sp + 0x38ull;
            t34_call_hle(c, hle_game_01f4a810, 0x01f4a810ull, 0x01dbb320ull);
            m_st8(m, x19 + 0xabf8u, ((uint32_t)c->x[0] == 1u) ? 1u : 0u);
        }
    }

    m_st32(m, sp32 + 0x38u, 0x15u);
    c->x[0] = sp + 0x38ull;
    t34_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x01dbb340ull);
    if ((c->x[0] & 1ull) != 0ull) {
        m_st32(m, sp32 + 0x38u, 1u);
        if ((m_ld32(m, x19 + 0xd1cu) & 2u) == 0u) {
            m_st8(m, x19 + 0xabf8u, 0u);
        }
    }

    c->x[0] = sp + 0x38ull;
    t34_call_hle(c, hle_game_01034ad0, 0x01034ad0ull, 0x01dbb384ull);
    uint32_t owner = m_ldp32(m, x19 + 0x48u);
    m_st8(m, sp32 + 0x104u, m_ld8(m, owner + 0x224u));
    if (m_ld8(m, x19 + 0xabe8u) != 0u) {
        c->x[0] = (uint64_t)x19;
        c->x[1] = sp + 0x38ull;
        t34_call_hle(c, hle_game_01dbab30, 0x01dbab30ull, 0x01dbb3a8ull);
        owner = m_ldp32(m, x19 + 0x48u);
    }
    uint32_t w21_flags = m_ld32(m, owner + 0x248u);

    c->x[0] = (uint64_t)x19;
    c->x[8] = sp + 0x30ull;
    t34_call_hle(c, hle_game_01dbcd60, 0x01dbcd60ull, 0x01dbb3bcull);

    c->x[0] = (uint64_t)(m_ldp32(m, x24) + 0xccu);
    c->x[1] = sp + 0x30ull;
    t34_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x01dbb3ccull);

    {
        uint32_t q22 = m_ldp32(m, x24);
        c->x[0]      = (uint64_t)(q22 + 0xccu);
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb3dcull);
        c->x[1] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(q22 + 0xccu) : (uint64_t)(q22 + 0xd4u);
        c->x[0] = sp + 0x28ull;
        t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbb3f0ull);
    }

    uint8_t  w25_nul = m_ld8(m, m_ldp32(m, 0x042d0660u));
    uint32_t w20_mk  = t34_01dbb050_get_motion_kind(c, x19, w25_nul, 0x01dbb434ull);
    m_st32(m, sp32 + 0x118u, w20_mk);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t w1_mk   = w20_mk; // Motion kind is pure read; cached across lines 3779..3781
#else
    uint32_t w1_mk   = t34_01dbb050_get_motion_kind(c, x19, w25_nul, 0x01dbb490ull);
#endif
    uint32_t cached_tool_kind = 0u;
    int      have_tool_kind   = 0;
    {
        uint8_t b24 = 0u;
        if ((int16_t)m_ld16(m, sp32 + 0x28u) != -2) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3f18u));
            c->x[1] = (uint64_t)w1_mk;
            c->x[8] = sp + 0x138ull;
            t34_call_hle(c, hle_game_0113c440, 0x0113c440ull, 0x01dbb4b4ull);
            if (m_ld8(m, m_ldp32(m, sp32 + 0x168u)) != w25_nul) {
                c->x[0] = sp + 0x120ull;
                c->x[1] = sp + 0x28ull;
                t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbb4d8ull);
                c->x[0] = sp + 0x120ull;
                t34_call_hle(c, hle_game_01a9d000, 0x01a9d000ull, 0x01dbb4e0ull);
                uint32_t v       = (uint32_t)c->x[0];
                cached_tool_kind = v;
                have_tool_kind   = 1;
                m_st32(m, sp32 + 0x10u, v);
                uint32_t sub7 = v - 7u;
                uint32_t hi   = (sub7 > 0xau) ? 1u : 0u;
                b24           = (uint8_t)(((0x1eu >> (sub7 & 31u)) & 1u) | hi);
            }
        }
        m_st8(m, sp32 + 0x24u, b24);
    }

    m_st32(m, sp32 + 0x20u, w20_mk);
    if ((int16_t)m_ld16(m, sp32 + 0x28u) != -2) {
        uint32_t v;
#ifndef GAME_HOT_HLE_STANDALONE
        if (have_tool_kind) {
            // Wave Q8: Reuse pure immutable ROM tool_kind for the identical ItemParam at sp+0x28.
            v = cached_tool_kind;
        } else
#else
        (void)cached_tool_kind;
        (void)have_tool_kind;
#endif
        {
            c->x[0] = sp + 0x138ull;
            c->x[1] = sp + 0x28ull;
            t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbb524ull);
            c->x[0] = sp + 0x138ull;
            t34_call_hle(c, hle_game_01a9d000, 0x01a9d000ull, 0x01dbb52cull);
            v = (uint32_t)c->x[0];
        }
        m_st32(m, sp32 + 0x120u, v);
        if (v <= 0x12u && (((1u << v) & 0x00040e00u) != 0u)) {
            m_st32(m, sp32 + 0x20u, m_ld32(m, 0x045bdd88u));
            m_st8(m, sp32 + 0x24u, m_ld8(m, 0x045bdd8cu));
        }
    }

    if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) == w25_nul) {
        uint32_t p800 = m_ldp32(m, x19 + 0xa800u);
        m_st32(m, sp32 + 0x138u, m_ld32(m, p800 + 0xa4u));
        c->x[0] = (uint64_t)p800;
        c->x[1] = sp + 0x20ull;
        c->x[2] = sp + 0x138ull;
        c->x[3] = sp + 0x38ull;
        t34_call_hle(c, hle_game_01dbce10, 0x01dbce10ull, 0x01dbb59cull);
    }

    uint32_t p800_s = m_ldp32(m, x19 + 0xa800u);
    uint32_t sp_0c  = (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) == w25_nul)
                          ? m_ld32(m, p800_s + 0xa4u)
                          : 0u;
    m_st32(m, sp32 + 0x0cu, sp_0c);

    uint32_t p0_va = m_ldp32(m, x24 + 0x00u);
    uint32_t p1_va = m_ldp32(m, x24 + 0x08u);
    uint32_t p2_va = m_ldp32(m, x24 + 0x10u);
    uint32_t w27_e = m_ld32(m, p0_va + 0xe8u);
    uint32_t w23_e = m_ld32(m, p1_va + 0xe8u);
    uint32_t w26_e = m_ld32(m, p2_va + 0xe8u);

    m_st32(m, p800_s + 0xa4u, 1u);
    m_st32(m, p0_va + 0xe8u, 1u);
    m_st32(m, p1_va + 0xe8u, 1u);
    m_st32(m, p2_va + 0xe8u, 1u);

    uint32_t w20_bit = (w21_flags >> 1) & 1u;
    uint32_t w28_ok  = 1u;
    if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) == w25_nul) {
        c->x[0] = m_ld64(m, x24 + 0x40u);
        c->x[1] = (uint64_t)w20_bit;
        t34_call_hle(c, hle_game_01dbcfd0, 0x01dbcfd0ull, 0x01dbb614ull);
        w28_ok = (m_ld8(m, m_ldp32(m, x24 + 0x40u) + 0x181u) != 0u) ? 1u : 0u;
    }

    c->x[0] = m_ld64(m, x24 + 0x00u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb634ull);
    uint8_t b21_ef = m_ld8(m, m_ldp32(m, x24 + 0x00u) + 0xefu);

    c->x[0] = m_ld64(m, x24 + 0x08u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb644ull);
    uint8_t b22_ef = m_ld8(m, m_ldp32(m, x24 + 0x08u) + 0xefu);

    c->x[0] = m_ld64(m, x24 + 0x10u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb654ull);

    if ((w27_e | sp_0c | w23_e | w26_e) == 0u &&
        w28_ok != 0u && b21_ef != 0u && b22_ef != 0u &&
        m_ld8(m, m_ldp32(m, x24 + 0x10u) + 0xefu) != 0u) {
        m_st32(m, m_ldp32(m, x24 + 0x40u) + 0xa4u, 0u);
        if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) == w25_nul) {
            c->x[0] = m_ld64(m, x24 + 0x40u);
            c->x[1] = (uint64_t)w20_bit;
            t34_call_hle(c, hle_game_01dbcfd0, 0x01dbcfd0ull, 0x01dbb6a4ull);
        }
        for (uint32_t off = 0u; off <= 0x10u; off += 8u) {
            uint64_t p = m_ld64(m, x24 + off);
            m_st32(m, (uint32_t)p + 0xe8u, 0u);
            c->x[0] = p;
            c->x[1] = (uint64_t)w20_bit;
            t34_call_hle(c, hle_game_017f4180, 0x017f4180ull,
                         (off == 0u) ? 0x01dbb6b8ull : (off == 8u) ? 0x01dbb6ccull : 0x01dbb6e0ull);
        }
    }

    m_st32(m, m_ldp32(m, x24 + 0x40u) + 0xa4u, sp_0c);
    m_st32(m, m_ldp32(m, x24 + 0x00u) + 0xe8u, w27_e);
    m_st32(m, m_ldp32(m, x24 + 0x08u) + 0xe8u, w23_e);
    m_st32(m, m_ldp32(m, x24 + 0x10u) + 0xe8u, w26_e);

    // Equip slots +0x18 (tops) & +0x20 (bottoms)
    uint32_t p18_va = m_ldp32(m, x24 + 0x18u);
    uint32_t p20_va = m_ldp32(m, x24 + 0x20u);
    uint32_t w27_18 = m_ld32(m, p18_va + 0xe8u);
    uint32_t w26_20 = m_ld32(m, p20_va + 0xe8u);

    c->x[0] = (uint64_t)(p18_va + 0xccu);
    t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb71cull);
    c->x[1] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(p18_va + 0xccu) : (uint64_t)(p18_va + 0xd4u);
    c->x[0] = sp + 0x120ull;
    t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbb730ull);

    uint32_t p38_va = m_ldp32(m, x24 + 0x38u);
    c->x[0]         = (uint64_t)(p38_va + 0xccu);
    t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb740ull);
    uint64_t arg1_38 = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(p38_va + 0xccu) : (uint64_t)(p38_va + 0xd4u);

    uint32_t pbb0_va = m_ldp32(m, x19 + 0xbb0u);
    c->x[0]          = (uint64_t)(pbb0_va + 0xccu);
    t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb75cull);
    uint64_t arg2_bb = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(pbb0_va + 0xccu) : (uint64_t)(pbb0_va + 0xd4u);

    c->x[0] = sp + 0x120ull;
    c->x[1] = arg1_38;
    c->x[2] = arg2_bb;
    t34_call_hle(c, hle_game_01db89c0, 0x01db89c0ull, 0x01dbb774ull);
    uint32_t w21_arg4 = ((c->x[0] & 1ull) != 0ull) ? 1u : 0xffffffffu;

    c->x[0] = sp + 0x120ull;
    t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb788ull);
    uint32_t w21_has = 0u;
    if ((c->x[0] & 1ull) != 0ull) {
        if (m_ld8(m, x19 + 0xabfau) != 0u) {
            uint64_t p = m_ld64(m, x24 + 0x18u);
            m_st32(m, sp32 + 0x138u, 1u);
            c->x[0] = p;
            c->x[1] = sp + 0x120ull;
            c->x[2] = sp + 0x138ull;
            c->x[3] = p + 0xf8ull;
            c->x[4] = (uint64_t)w21_arg4;
            t34_call_hle(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb7b8ull);
        }
        c->x[0] = sp + 0x120ull;
        t34_call_hle(c, hle_game_01db8cd0, 0x01db8cd0ull, 0x01dbb7c0ull);
        w21_has = (uint32_t)c->x[0];
    } else if (m_ld8(m, x19 + 0xabfau) != 0u) {
        uint64_t p_eq  = m_ld64(m, x24 + 0x18u);
        uint32_t x23_c = x19 + 0xabc8u;
        m_st32(m, sp32 + 0x118u, 5u);
        c->x[0] = (uint64_t)x23_c;
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb7e8ull);
        uint64_t src_c = m_ld64(m, 0x042d25e0u);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0x138ull;
            c->x[1] = (uint64_t)x23_c;
            t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbb7f8ull);
            c->x[0] = sp + 0x138ull;
            t34_call_hle(c, hle_game_01a9f670, 0x01a9f670ull, 0x01dbb800ull);
            m_st32(m, sp32 + 0x110u, (uint32_t)c->x[0]);
            if ((uint32_t)c->x[0] == 5u) {
                src_c = (uint64_t)x23_c;
            }
        }
        c->x[0] = sp + 0x10ull;
        c->x[1] = src_c;
        t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbb830ull);
        m_st32(m, sp32 + 0x138u, 1u);
        c->x[0] = p_eq;
        c->x[1] = sp + 0x10ull;
        c->x[2] = sp + 0x138ull;
        c->x[3] = m_ld64(m, x24 + 0x18u) + 0xf8ull;
        c->x[4] = (uint64_t)w21_arg4;
        t34_call_hle(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb854ull);
    }

    c->x[0] = m_ld64(m, x24 + 0x18u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb864ull);
    uint8_t b23_18ef = m_ld8(m, m_ldp32(m, x24 + 0x18u) + 0xefu);

    {
        uint32_t p28 = m_ldp32(m, x24 + 0x20u);
        c->x[0]      = (uint64_t)(p28 + 0xccu);
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb878ull);
        c->x[1] = ((c->x[0] & 1ull) != 0ull) ? (uint64_t)(p28 + 0xccu) : (uint64_t)(p28 + 0xd4u);
        c->x[0] = sp + 0x120ull;
        t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbb88cull);
    }

    if ((w21_has & 1u) != 0u) {
        uint64_t p = m_ld64(m, x24 + 0x20u);
        m_st32(m, sp32 + 0x138u, 1u);
        c->x[0] = p;
        c->x[1] = m_ld64(m, 0x042d25e0u);
        c->x[2] = sp + 0x138ull;
        c->x[3] = p + 0xf8ull;
        c->x[4] = 0xffffffffull;
        t34_call_hle(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb960ull);
    } else {
        c->x[0] = sp + 0x120ull;
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb8bcull);
        uint64_t p_eq = m_ld64(m, x24 + 0x20u);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st32(m, sp32 + 0x138u, 1u);
            c->x[0] = p_eq;
            c->x[1] = sp + 0x120ull;
            c->x[2] = sp + 0x138ull;
            c->x[3] = p_eq + 0xf8ull;
            c->x[4] = 0xffffffffull;
            t34_call_hle(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb960ull);
        } else {
            uint32_t x22_c = x19 + 0xabd0u;
            m_st32(m, sp32 + 0x118u, 8u);
            c->x[0] = (uint64_t)x22_c;
            t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01dbb8f4ull);
            uint64_t src_c = m_ld64(m, 0x042d25e0u);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x138ull;
                c->x[1] = (uint64_t)x22_c;
                t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01dbb904ull);
                c->x[0] = sp + 0x138ull;
                t34_call_hle(c, hle_game_01a9f670, 0x01a9f670ull, 0x01dbb90cull);
                m_st32(m, sp32 + 0x110u, (uint32_t)c->x[0]);
                if ((uint32_t)c->x[0] == 8u) {
                    src_c = (uint64_t)x22_c;
                }
            }
            c->x[0] = sp + 0x10ull;
            c->x[1] = src_c;
            t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbb93cull);
            m_st32(m, sp32 + 0x138u, 1u);
            c->x[0] = p_eq;
            c->x[1] = sp + 0x10ull;
            c->x[2] = sp + 0x138ull;
            c->x[3] = m_ld64(m, x24 + 0x20u) + 0xf8ull;
            c->x[4] = 0xffffffffull;
            t34_call_hle(c, hle_game_017f42f0, 0x017f42f0ull, 0x01dbb960ull);
        }
    }

    c->x[0] = m_ld64(m, x24 + 0x20u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb96cull);

    if (w27_18 == 0u && w26_20 == 0u && b23_18ef != 0u &&
        m_ld8(m, m_ldp32(m, x24 + 0x20u) + 0xefu) != 0u) {
        uint64_t pa = m_ld64(m, x24 + 0x18u);
        m_st32(m, (uint32_t)pa + 0xe8u, 0u);
        c->x[0] = pa;
        c->x[1] = (uint64_t)w20_bit;
        t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb99cull);

        uint64_t pb = m_ld64(m, x24 + 0x20u);
        m_st32(m, (uint32_t)pb + 0xe8u, 0u);
        c->x[0] = pb;
        c->x[1] = (uint64_t)w20_bit;
        t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb9b0ull);
    }

    m_st32(m, m_ldp32(m, x24 + 0x18u) + 0xe8u, w27_18);
    m_st32(m, m_ldp32(m, x24 + 0x20u) + 0xe8u, w26_20);

    c->x[0] = m_ld64(m, x19 + 0xa7e8u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb9d0ull);

    c->x[0] = m_ld64(m, x19 + 0xa7f0u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb9e0ull);

    c->x[0] = m_ld64(m, x24 + 0x38u);
    c->x[1] = (uint64_t)w20_bit;
    t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x01dbb9ecull);

    if (m_ld8(m, m_ldp32(m, x19 + 0x49a8u)) == w25_nul) {
        c->x[0] = (uint64_t)(x19 + 0xa808u);
        t34_call_hle(c, hle_game_01064a20, 0x01064a20ull, 0x01dbba08ull);
        int do_978 = (m_ld8(m, x19 + 0xabf5u) != 0u);
        if (!do_978) {
            m_st64(m, sp32 + 0x138u, m_ld64(m, 0x042d0668u) + 0x10ull);
            m_st64(m, sp32 + 0x140u, 0x039b9e02ull); // "PlayerWait"
            c->x[0] = (uint64_t)x19;
            c->x[1] = sp + 0x138ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_017d1e60, 0x017d1e60ull, 0x01dbba3cull);
            do_978 = ((c->x[0] & 1ull) != 0ull);
        }
        if (do_978) {
            c->x[0] = (uint64_t)(x19 + 0xa978u);
            t34_call_hle(c, hle_game_01064a20, 0x01064a20ull, 0x01dbba4cull);
        }
        c->x[0] = (uint64_t)(x19 + 0xaae8u);
        t34_call_hle(c, hle_game_0105ce40, 0x0105ce40ull, 0x01dbba58ull);
    }

    uint32_t x23_flag = x19 + 0x48d1u;
    c->x[0]           = (uint64_t)x19;
    t34_call_hle(c, hle_game_01dbd0f0, 0x01dbd0f0ull, 0x01dbba64ull);

    // Lock tops & bottoms child actors and sync Coat cloth visibility flag
    m_st32(m, sp32 + 0x118u, 0u);
    {
        uint32_t p = m_ldp32(m, x24 + 0x18u);
        m_st32(m, sp32 + 0x118u, m_ld32(m, p + ((m_ld32(m, p + 0x10u) & 1u) << 5) + 0x28u));
        c->x[0] = sp + 0x138ull;
        c->x[1] = sp + 0x118ull;
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dbba90ull);
    }
    m_st32(m, sp32 + 0x110u, 0u);
    {
        uint32_t p = m_ldp32(m, x24 + 0x20u);
        m_st32(m, sp32 + 0x110u, m_ld32(m, p + ((m_ld32(m, p + 0x10u) & 1u) << 5) + 0x28u));
        c->x[0] = sp + 0x120ull;
        c->x[1] = sp + 0x110ull;
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01dbbabcull);
    }

    uint32_t has_coat = 0u;
    if (m_ld8(m, sp32 + 0x141u) != 0u) {
        uint64_t a_top = m_ld64(m, sp32 + 0x138u);
        if (a_top != 0ull) {
            uint64_t mc = m_ld64(m, (uint32_t)a_top + 0x60u);
            if (mc != 0ull) {
                uint32_t mc32 = (uint32_t)mc;
#ifndef GAME_HOT_HLE_STANDALONE
                uint32_t str_va   = m_ldp32(m, mc32 + 0x280u);
                uint64_t str_hash = 0ull;
                int      got_hash = t34_psub_hash_cstr(m, str_va, w25_nul, &str_hash);
                if (got_hash && psub_c->coat_valid != 0u &&
                    psub_c->coat_a_top == (uint32_t)a_top &&
                    psub_c->coat_mc == mc32 &&
                    psub_c->coat_str_va == str_va &&
                    psub_c->coat_str_hash == str_hash) {
                    has_coat = (uint32_t)psub_c->coat_has;
                } else
#endif
                {
                    m_st64(m, sp32 + 0x10u, m_ld64(m, 0x042d0668u) + 0x10ull);
                    m_st64(m, sp32 + 0x18u, 0x039608fbull); // "Coat"
                    t34_assure_termination(c, (uint64_t)(mc32 + 0x278u), 0x01dbbafcull);
                    uint32_t len1 = t34_safestr_len_0x80000(m, m_ldp32(m, mc32 + 0x280u), w25_nul);

                    t34_assure_termination(c, sp + 0x10ull, 0x01dbbce0ull);
                    uint32_t len2 = t34_safestr_len_0x80000(m, m_ldp32(m, sp32 + 0x18u), w25_nul);

                    int32_t diff = (int32_t)len1 - (int32_t)len2;
                    if (diff >= 0) {
                        if ((int32_t)len2 < 1) {
                            t34_assure_termination(c, sp + 0x10ull, 0x01dbbf00ull);
                            has_coat = 1u;
                        } else {
                            int64_t lim = ((int32_t)len2 < 0x80000) ? (int64_t)(int32_t)len2 : 0x80000ll;
                            for (int64_t pos = 0; ; pos++) {
                                uint64_t s1 = m_ld64(m, mc32 + 0x280u) + (uint64_t)pos;
                                t34_assure_termination(c, sp + 0x10ull, 0x01dbbd84ull);
                                uint64_t s2 = m_ld64(m, sp32 + 0x18u);
                                int      eq = 1;
                                if (s1 != s2) {
                                    for (int64_t k = 0; k < lim; k++) {
                                        uint8_t b1 = m_ld8(m, (uint32_t)(s1 + (uint64_t)k));
                                        uint8_t b2 = m_ld8(m, (uint32_t)(s2 + (uint64_t)k));
                                        if (b1 != b2) {
                                            eq = 0;
                                            break;
                                        }
                                        if (b1 == w25_nul) {
                                            break;
                                        }
                                    }
                                }
                                if (eq) {
                                    if ((uint32_t)pos != 0xffffffffu) {
                                        has_coat = 1u;
                                    }
                                    break;
                                }
                                if (pos >= (int64_t)diff) {
                                    break;
                                }
                            }
                        }
                    }
#ifndef GAME_HOT_HLE_STANDALONE
                    if (got_hash) {
                        psub_c->coat_a_top    = (uint32_t)a_top;
                        psub_c->coat_mc       = mc32;
                        psub_c->coat_str_va   = str_va;
                        psub_c->coat_str_hash = str_hash;
                        psub_c->coat_has      = (uint8_t)has_coat;
                        psub_c->coat_valid    = 1u;
                    }
#endif
                }
            }
        }
    }

    uint64_t bot_cloth_comp = 0ull;
    int      have_bot_cloth = 0;
    if (m_ld8(m, sp32 + 0x129u) != 0u) {
        uint64_t a_bot = m_ld64(m, sp32 + 0x120u);
        if (a_bot != 0ull) {
            uint64_t comp;
#ifndef GAME_HOT_HLE_STANDALONE
            uint32_t b_ep = t34_heap_epoch();
            uint32_t b32  = (uint32_t)a_bot;
            uint32_t b_vt = m_ldp32(m, b32);
            uint32_t b_pr = m_ldp32(m, b32 + 0xa8u);
            uint32_t b_hd = m_ldp32(m, b32 + 0xb0u);
            uint32_t b_cn = m_ld32(m, b32 + 0xb8u);
            if (psub_c->heap_epoch == b_ep &&
                psub_c->bot_valid != 0u &&
                psub_c->bot_actor == b32 && psub_c->bot_vt == b_vt &&
                psub_c->bot_prev == b_pr && psub_c->bot_head == b_hd &&
                psub_c->bot_cnt == b_cn &&
                (psub_c->bot_comp == 0ull ||
                 (t34_va_ok(psub_c->bot_comp, 8ull) &&
                  m_ld64(m, (uint32_t)psub_c->bot_comp) == psub_c->bot_comp_vt))) {
                comp = psub_c->bot_comp;
            } else {
                comp = t34_find_comp_rtti(c, a_bot, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                          0x01dbbbd8ull, 0x01dbbbe8ull, 0x01dbbbb0ull);
                if (t34_heap_epoch() == psub_c->heap_epoch) {
                    psub_c->bot_actor   = b32;
                    psub_c->bot_vt      = b_vt;
                    psub_c->bot_prev    = b_pr;
                    psub_c->bot_head    = b_hd;
                    psub_c->bot_cnt     = b_cn;
                    psub_c->bot_comp    = comp;
                    psub_c->bot_comp_vt = (comp != 0ull && t34_va_ok(comp, 8ull))
                                              ? m_ld64(m, (uint32_t)comp)
                                              : 0ull;
                    psub_c->bot_valid   = 1u;
                } else {
                    psub_c->bot_valid   = 0u;
                }
            }
#else
            comp = t34_find_comp_rtti(c, a_bot, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                      0x01dbbbd8ull, 0x01dbbbe8ull, 0x01dbbbb0ull);
#endif
            bot_cloth_comp = comp;
            have_bot_cloth = 1;
            if (comp != 0ull) {
                c->x[0] = comp;
                c->x[1] = (uint64_t)has_coat;
                t34_call_hle(c, hle_game_01031710, 0x01031710ull, 0x01dbbbf8ull);
            }
        }
    }

    m_st8(m, x23_flag, 0u);
    if (m_ld8(m, sp32 + 0x141u) != 0u) {
        uint64_t a_top = m_ld64(m, sp32 + 0x138u);
        if (a_top != 0ull) {
            uint64_t comp;
#ifndef GAME_HOT_HLE_STANDALONE
            uint32_t t_ep = t34_heap_epoch();
            uint32_t t32  = (uint32_t)a_top;
            uint32_t t_vt = m_ldp32(m, t32);
            uint32_t t_pr = m_ldp32(m, t32 + 0xa8u);
            uint32_t t_hd = m_ldp32(m, t32 + 0xb0u);
            uint32_t t_cn = m_ld32(m, t32 + 0xb8u);
            if (psub_c->heap_epoch == t_ep &&
                psub_c->top_valid != 0u &&
                psub_c->top_actor == t32 && psub_c->top_vt == t_vt &&
                psub_c->top_prev == t_pr && psub_c->top_head == t_hd &&
                psub_c->top_cnt == t_cn &&
                (psub_c->top_comp == 0ull ||
                 (t34_va_ok(psub_c->top_comp, 8ull) &&
                  m_ld64(m, (uint32_t)psub_c->top_comp) == psub_c->top_comp_vt))) {
                comp = psub_c->top_comp;
            } else {
                comp = t34_find_comp_rtti(c, a_top, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                          0x01dbbc8cull, 0x01dbbc9cull, 0x01dbbc64ull);
                if (t34_heap_epoch() == psub_c->heap_epoch) {
                    psub_c->top_actor   = t32;
                    psub_c->top_vt      = t_vt;
                    psub_c->top_prev    = t_pr;
                    psub_c->top_head    = t_hd;
                    psub_c->top_cnt     = t_cn;
                    psub_c->top_comp    = comp;
                    psub_c->top_comp_vt = (comp != 0ull && t34_va_ok(comp, 8ull))
                                              ? m_ld64(m, (uint32_t)comp)
                                              : 0ull;
                    psub_c->top_valid   = 1u;
                } else {
                    psub_c->top_valid   = 0u;
                }
            }
#else
            comp = t34_find_comp_rtti(c, a_top, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                      0x01dbbc8cull, 0x01dbbc9cull, 0x01dbbc64ull);
#endif
            if (comp != 0ull) {
                c->x[0] = comp;
                t34_call_hle(c, hle_game_010316f0, 0x010316f0ull, 0x01dbbca8ull);
                m_st8(m, x23_flag, (uint8_t)(m_ld8(m, x23_flag) | ((uint8_t)c->x[0] & 1u)));
            }
        }
    }
    if (m_ld8(m, sp32 + 0x129u) != 0u) {
        uint64_t a_bot = m_ld64(m, sp32 + 0x120u);
        if (a_bot != 0ull) {
            uint64_t comp;
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8: Reuse ClothComp found on identical a_bot 20 lines above.
            comp = have_bot_cloth
                       ? bot_cloth_comp
                       : t34_find_comp_rtti(c, a_bot, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                            0x01dbbe8cull, 0x01dbbe9cull, 0x01dbbe64ull);
#else
            (void)bot_cloth_comp;
            (void)have_bot_cloth;
            comp = t34_find_comp_rtti(c, a_bot, 0x042d1a48u, 0x042d1a50u, 0x042d15f0u,
                                      0x01dbbe8cull, 0x01dbbe9cull, 0x01dbbe64ull);
#endif
            if (comp != 0ull) {
                c->x[0] = comp;
                t34_call_hle(c, hle_game_010316f0, 0x010316f0ull, 0x01dbbea8ull);
                m_st8(m, x23_flag, (uint8_t)(m_ld8(m, x23_flag) | ((uint8_t)c->x[0] & 1u)));
            }
        }
    }

    c->x[0] = sp + 0x120ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dbbec0ull);
    c->x[0] = sp + 0x138ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01dbbec8ull);
    c->x[0] = sp + 0x38ull;
    t34_call_hle(c, hle_game_01034f20, 0x01034f20ull, 0x01dbbed0ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave H — Fish P1 COLD Callees Pack (8 PCs)
//   0x01587120, 0x01589920, 0x01586a90, 0x01587b60,
//   0x015883f0, 0x01588d40, 0x01588db0, 0x01587340
// ============================================================================

static inline uint32_t t34_fish_param_u32(Cpu *c, uint32_t x19, uint32_t off,
                                          uint64_t lr1, uint64_t lr2) {
    const uint8_t *m = c->mem;
    c->x[0]          = (uint64_t)x19;
    t34_call_hle(c, hle_game_015866e0, 0x015866e0ull, lr1);
    uint32_t obj = (uint32_t)c->x[0] + off;
    c->x[0]      = (uint64_t)obj;
    t34_call(c, m_ld64(m, m_ldp32(m, obj) + 0xf0u), lr2);
    return m_ld32(m, (uint32_t)c->x[0]);
}

static inline float t34_fish_param_f32(Cpu *c, uint32_t x19, uint32_t off,
                                       uint64_t lr1, uint64_t lr2) {
    return u32_to_f32(t34_fish_param_u32(c, x19, off, lr1, lr2));
}

static inline float t34_sqrtf_fallback(Cpu *c, float v, uint64_t lr) {
    float r = sqrtf(v);
    if (__builtin_expect(isnan(r), 0)) {
        v_setf32_zero_hi(c, 0u, v);
        t34_call(c, 0x0320e570ull, lr);
        r = v_get_f32(c, 0u);
    }
    return r;
}

static inline float t34_tls_rand_f32(Cpu *c, uint32_t tls_slot_ptr, uint64_t lr_tls, uint64_t lr_rng) {
    const uint8_t *m   = c->mem;
    uint64_t       rng = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), lr_tls);
    c->x[0]            = rng;
    t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, lr_rng);
    uint32_t bits = 0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu);
    return u32_to_f32(bits) + (-1.0f);
}

// 50. 0x01587340: Fish water-dir probe (108 insns COLD)
ACNH_HOT void hle_game_01587340(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xb0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    float    s10 = v_get_f32(c, 0u);
    float    s9  = v_get_f32(c, 1u);
    float    s8  = v_get_f32(c, 2u);
    float    s3  = v_get_f32(c, 3u);
    uint32_t w22 = (uint32_t)arm_fcvtzs_i32(s3 / 5.0f);
    uint64_t x19 = m_ld64(m, m_ldp32(m, 0x042d0de8u)) + 0x28ull;

    m_st32(m, sp32 + 0x68u, 0u); // x29 - 0x38
    uint32_t retv = 0u;
    if (w22 != 0u) {
        float    s0_acc = 0.0f;
        uint32_t w24    = 0u;
        int32_t  w20 = 0, w21 = 0, w23 = 0;
        uint32_t w25 = 0u;
        do {
            float s13 = s0_acc + 5.0f;
            m_stf32(m, sp32 + 0x20u, s10 - s13);
            m_stf32(m, sp32 + 0x24u, s9);
            m_stf32(m, sp32 + 0x28u, s8);
            m_stf32(m, sp32 + 0x10u, s10 + s13);
            m_stf32(m, sp32 + 0x14u, s9);
            m_stf32(m, sp32 + 0x18u, s8);
            m_stf32(m, sp32 + 0x00u, s10);
            m_stf32(m, sp32 + 0x04u, s9);
            m_stf32(m, sp32 + 0x08u, s8 - s13);

            c->x[0] = x19;
            c->x[1] = sp + 0x10ull;
            c->x[2] = sp + 0x68ull;
            t34_call_hle(c, hle_game_01157270, 0x01157270ull, 0x015873ecull);
            m_stf32(m, sp32 + 0x14u, v_get_f32(c, 0u) + (-1.5f));
            {
                int32_t mat = (int32_t)m_ld32(m, sp32 + 0x68u);
                if (mat <= 4 && mat >= 2) { w25++; w23++; }
            }

            c->x[0] = x19;
            c->x[1] = sp + 0x20ull;
            c->x[2] = sp + 0x68ull;
            t34_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01587424ull);
            m_stf32(m, sp32 + 0x24u, v_get_f32(c, 0u) + (-1.5f));
            {
                int32_t mat = (int32_t)m_ld32(m, sp32 + 0x68u);
                if (mat <= 4 && mat >= 2) { w25++; w21++; }
            }

            c->x[0] = x19;
            c->x[1] = sp;
            c->x[2] = sp + 0x68ull;
            t34_call_hle(c, hle_game_01157270, 0x01157270ull, 0x0158745cull);
            m_stf32(m, sp32 + 0x04u, v_get_f32(c, 0u) + (-1.5f));
            {
                int32_t mat = (int32_t)m_ld32(m, sp32 + 0x68u);
                if (mat <= 4 && mat >= 2) { w25++; w20++; }
            }

            s0_acc = s13 + 5.0f;
            w24++;
        } while (w22 > (w24 & 0xffu));

        if (w25 != 0u) {
            int32_t  best_n = (w23 > 0) ? w23 : 0;
            uint32_t best_d = (w23 > 0) ? 1u : 0u;
            if (best_n < w21) { best_n = w21; best_d = 2u; }
            if (best_n < w20) { best_d = 4u; }
            retv = best_d;
        }
    }

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 51. 0x01587120: Fish water-bounds check (53 insns COLD)
ACNH_HOT void hle_game_01587120(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t w460 = m_ld32(m, x19 + 0x460u);
    uint32_t retv = 0u;

    if (w460 == 0u) {
        uint64_t pos_va = (uint64_t)(x19 + 0x38cu);
        m_st32(m, sp32 + 0x14u, 0x40a00000u); // 5.0f
        m_st32(m, sp32 + 0x18u, 1u);
        c->x[1] = pos_va;
        c->x[2] = sp + 0x18ull;
        c->x[3] = sp + 0x14ull;
        t34_call(c, 0x01587200ull, 0x01587164ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st32(m, sp32 + 0x0cu, 0x40a00000u);
            m_st32(m, sp32 + 0x10u, 0xcu);
            c->x[1] = pos_va;
            c->x[2] = sp + 0x10ull;
            c->x[3] = sp + 0x0cull;
            t34_call(c, 0x01587200ull, 0x01587180ull);
            if ((c->x[0] & 1ull) == 0ull) {
                retv = 1u;
            }
        }
    } else if (w460 == 1u) {
        v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x38cu));
        v_set_u32_zero_hi(c, 1u, m_ld32(m, x19 + 0x390u));
        v_set_u32_zero_hi(c, 2u, m_ld32(m, x19 + 0x394u));
        v_setf32_zero_hi(c, 3u, 25.0f);
        t34_call_hle(c, hle_game_01587340, 0x01587340ull, 0x015871acull);
        if ((uint32_t)c->x[0] != 0u) {
            v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x38cu));
            v_set_u32_zero_hi(c, 1u, m_ld32(m, x19 + 0x390u));
            v_set_u32_zero_hi(c, 2u, m_ld32(m, x19 + 0x394u));
            v_setf32_zero_hi(c, 3u, 10.0f);
            c->x[1] = 5ull;
            t34_call(c, 0x015874f0ull, 0x015871c8ull);
            if ((c->x[0] & 1ull) == 0ull) {
                retv = 1u;
            }
        }
    }

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 52. 0x01589920: Fish despawn/scare check (151 insns COLD)
ACNH_HOT void hle_game_01589920(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    c->x[0]      = m_ld64(m, m_ldp32(m, 0x042d0df0u));
    t34_call_hle(c, hle_game_01bc82d0, 0x01bc82d0ull, 0x01589950ull);
    if ((uint32_t)c->x[0] >= 2u) {
        uint32_t id = m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x230u);
        m_st32(m, sp32 + 0x18u, id);
        if (id != 0u) {
            c->x[0] = sp + 8ull;
            c->x[1] = sp + 0x18ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01589978ull);
            uint64_t obj = m_ld64(m, sp32 + 8u);
            int      stop = 0;
            if (obj != 0ull) {
                t34_01dc63d0_rtti_check(c, obj, 0x042e4cb8u, 0x042e4cc0u,
                                        m_ld64(m, 0x042d1620u) + 0x10ull,
                                        sp32 + 0x11u,
                                        0x01589b50ull, 0x01589b78ull, 0x015899a8ull);
                uint64_t p = m_ld64(m, sp32 + 8u);
                if (p != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x11u) != 0u) {
                    c->x[0] = p;
                    t34_call(c, 0x015ab670ull, 0x015899ccull);
                    stop = ((c->x[0] & 1ull) == 0ull);
                }
            }
            c->x[0] = sp + 8ull;
            t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x015899d8ull);
            if (stop) {
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }

    int trigger_scare = 0;
    c->x[0]           = (uint64_t)x19;
    t34_call(c, 0x01587720ull, 0x015899e4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t st = m_ld32(m, x19 + 0x280u);
        if (st <= 0xau && (((1u << st) & 0x640u) != 0u)) {
            c->x[0] = (uint64_t)(x19 + 0x38cu);
            v_set_u32_zero_hi(c, 0u, m_ld32(m, 0x039d5f38u)); // 35.5f
            t34_call(c, 0x01199630ull, 0x01589a18ull);
            if ((c->x[0] & 1ull) != 0ull) {
                trigger_scare = 1;
            }
        }
    }

    if (!trigger_scare) {
        uint64_t p470 = m_ld64(m, x19 + 0x470u);
        if (p470 != 0ull) {
            c->x[0] = p470;
            t34_call(c, 0x01199460ull, 0x01589a40ull);
            if ((c->x[0] & 1ull) != 0ull) {
                trigger_scare = 1;
            }
        } else {
            uint64_t found = t34_find_comp_rtti(c, m_ld64(m, x19 + 0x48u),
                                                0x042d7440u, 0x042d7448u, 0x042d15f0u,
                                                0x01589b0cull, 0x01589b1cull, 0x01589ae4ull);
            m_st64(m, x19 + 0x470u, found);
        }
    }

    if (trigger_scare) {
        m_st8(m, sp32 + 0x08u, 0u);
        m_st8(m, sp32 + 0x18u, 0u);
        c->x[0] = (uint64_t)x19;
        c->x[1] = sp + 0x08ull;
        c->x[2] = sp + 0x18ull;
        t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x01589a5cull);
        int do_chg = 1;
        if (m_ld8(m, sp32 + 0x18u) != 0u) {
            c->x[0] = (uint64_t)x19;
            t34_call(c, 0x01587720ull, 0x01589a6cull);
            if ((c->x[0] & 1ull) == 0ull) {
                do_chg = 0;
            } else {
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x01587810ull, 0x01589a78ull);
            }
        }
        if (do_chg) {
            c->x[0] = (uint64_t)(x19 + 0x278u);
            c->x[1] = 5ull;
            t34_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01589a84ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 53. 0x01586a90: Fish timer-expired bit0 check (31 insns COLD)
ACNH_HOT void hle_game_01586a90(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       x0 = (uint32_t)c->x[0];
    float          s0 = m_ldf32(m, x0 + 0x30cu);
    float          s1 = m_ldf32(m, x0 + 0x308u);
    if (s0 < s1) { // matches fcmp s0, s1; b.mi (NaN does NOT branch!)
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (uint64_t)(m_ld8(m, x0 + 0x300u) & 1u);
}

// 54. 0x01587b60: Fish river swim target pick (389 insns COLD, inline TLS!)
ACNH_HOT void hle_game_01587b60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    m_st8(m, sp32 + 0x8cu, 0u); // x29 - 0x24
    m_st8(m, sp32 + 0x3cu, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 0x3cull;
    c->x[2] = sp + 0x8cull;
    t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x01587b9cull);

    m_st64(m, sp32 + 0x30u, m_ld64(m, x19 + 0x330u));
    m_st32(m, sp32 + 0x34u, m_ld32(m, x19 + 0x3c8u));
    m_st32(m, sp32 + 0x38u, m_ld32(m, x19 + 0x338u));

    if (m_ld8(m, sp32 + 0x8cu) != 0u && m_ld8(m, sp32 + 0x3cu) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    float dx   = m_ldf32(m, x19 + 0x318u) - m_ldf32(m, x19 + 0x330u);
    float dz   = m_ldf32(m, x19 + 0x320u) - m_ldf32(m, x19 + 0x338u);
    float dist = t34_sqrtf_fallback(c, (dx * dx) + (dz * dz), 0x01587c14ull);
    uint32_t poff = (m_ld32(m, x19 + 0x460u) == 1u) ? 0xf0u : 0xc0u;
    float    lim  = t34_fish_param_f32(c, x19, poff, 0x01587c08ull, 0x01587c38ull) + 1.0f;

    if ((dist > lim) || ((m_ld8(m, x19 + 0x300u) & 2u) != 0u)) {
        m_st64(m, x19 + 0x330u, m_ld64(m, x19 + 0x318u));
        m_st32(m, x19 + 0x338u, m_ld32(m, x19 + 0x320u));
        m_st32(m, x19 + 0x30cu, m_ld32(m, x19 + 0x308u));
        m_st8(m, x19 + 0x300u, (uint8_t)(m_ld8(m, x19 + 0x300u) | 1u));
        c->x[0]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint32_t x20 = x19 + 0x38cu;
    c->x[0]      = sp + 0x20ull;
    c->x[1]      = (uint64_t)x20;
    c->x[2]      = 0ull;
    t34_call_hle(c, hle_game_0171dcd0, 0x0171dcd0ull, 0x01587ce4ull);

    float fx   = m_ldf32(m, sp32 + 0x20u);
    float fz   = m_ldf32(m, sp32 + 0x28u);
    float flen = t34_sqrtf_fallback(c, (fx * fx) + (fz * fz), 0x01587ea4ull);
    uint32_t tls_slot_ptr = m_ldp32(m, 0x042d2b68u);

    if (flen == 0.0f) {
        float s9  = t34_fish_param_f32(c, x19, 0x180u, 0x01587d14ull, 0x01587d28ull);
        float s10 = s9 + s9;
        float r0  = t34_tls_rand_f32(c, tls_slot_ptr, 0x01587d3cull, 0x01587d44ull);
        float s12 = (s10 * r0) - s9;

        uint64_t rng1 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01587d6cull);
        float    a1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587d78ull, 0x01587d8cull);
        float    a2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587d98ull, 0x01587dacull);
        c->x[0]       = rng1;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01587dbcull);
        float r1    = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float deg2r = m_ldf32(m, 0x039d5eccu);
        v_setf32_zero_hi(c, 0u, (((a1 + a2) * r1) - a1) * deg2r);
        t34_call(c, 0x0101c3f0ull, 0x01587de4ull);
        m_stf32(m, sp32 + 0x30u, m_ldf32(m, sp32 + 0x30u) + (s12 * v_get_f32(c, 0u)));

        float r2    = t34_tls_rand_f32(c, tls_slot_ptr, 0x01587dfcull, 0x01587e00ull);
        float s9_b  = (s10 * r2) - s9;
        uint64_t rng3 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01587e20ull);
        float    b1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587e2cull, 0x01587e40ull);
        float    b2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587e4cull, 0x01587e60ull);
        c->x[0]       = rng3;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01587e70ull);
        float r3 = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        v_setf32_zero_hi(c, 0u, (((b1 + b2) * r3) - b1) * deg2r);
        t34_call(c, 0x0101c3e0ull, 0x01587e8cull);
        m_stf32(m, sp32 + 0x38u, m_ldf32(m, sp32 + 0x38u) + (s9_b * v_get_f32(c, 0u)));
    } else {
        uint64_t rng0 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01587ebcull);
        float    a1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587ec8ull, 0x01587edcull);
        float    a2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01587ee8ull, 0x01587efcull);
        c->x[0]       = rng0;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01587f0cull);
        float r0 = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float s8 = ((a1 + a2) * r0) - a1;

        m_stf32(m, sp32 + 0x40u, m_ldf32(m, x19 + 0x38cu) - m_ldf32(m, sp32 + 0x20u));
        m_stf32(m, sp32 + 0x44u, m_ldf32(m, x19 + 0x390u) - m_ldf32(m, sp32 + 0x24u));
        m_stf32(m, sp32 + 0x48u, m_ldf32(m, x19 + 0x394u) - m_ldf32(m, sp32 + 0x28u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = sp + 0x40ull;
        c->x[8] = sp + 0x88ull; // x29 - 0x28
        t34_call_hle(c, hle_game_0101c780, 0x0101c780ull, 0x01587f78ull);

        uint64_t rng1 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01587f80ull);
        float    p180 = t34_fish_param_f32(c, x19, 0x180u, 0x01587f8cull, 0x01587fa0ull);
        c->x[0]       = rng1;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01587fb4ull);
        float    r1   = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float    s9   = ((p180 + (-5.0f)) * r1) + 5.0f;
        float    ang  = (s8 + ((float)m_ld32(m, sp32 + 0x88u) * m_ldf32(m, 0x039d5e24u))) * m_ldf32(m, 0x039d6388u);
        m_st32(m, sp32 + 0x18u, (uint32_t)arm_fcvtzs_i64(ang));
        c->x[0] = sp + 0x18ull;
        c->x[1] = sp + 0x30ull;
        v_setf32_zero_hi(c, 0u, 1.0f);
        t34_call_hle(c, hle_game_0101cb70, 0x0101cb70ull, 0x01588008ull);

        m_stf32(m, sp32 + 0x30u, (m_ldf32(m, sp32 + 0x30u) * s9) + m_ldf32(m, x19 + 0x38cu));
        m_stf32(m, sp32 + 0x34u, (s9 * m_ldf32(m, sp32 + 0x34u)) + m_ldf32(m, x19 + 0x390u));
        m_stf32(m, sp32 + 0x38u, (s9 * m_ldf32(m, sp32 + 0x38u)) + m_ldf32(m, x19 + 0x394u));
    }

    int use_home = 0;
    c->x[0]      = sp + 0x40ull;
    c->x[1]      = sp + 0x30ull;
    t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x0158804cull);
    c->x[0] = sp + 0x40ull;
    t34_call_hle(c, hle_game_011875b0, 0x011875b0ull, 0x01588054ull);
    uint32_t bad1 = (uint32_t)c->x[0];
    c->x[0]       = sp + 0x40ull;
    t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01588060ull);
    if ((bad1 & 1u) != 0u) {
        use_home = 1;
    } else {
        c->x[0] = sp + 0x08ull;
        c->x[1] = (uint64_t)(x19 + 0x330u);
        t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01588070ull);
        c->x[0] = sp + 0x08ull;
        t34_call(c, 0x017ad180ull, 0x01588078ull);
        uint32_t bad2 = (uint32_t)c->x[0];
        c->x[0]       = sp + 0x08ull;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01588084ull);
        if ((bad2 & 1u) != 0u) {
            use_home = 1;
        } else {
            m_st8(m, sp32 + 0x18u, 3u);
            c->x[1] = (uint64_t)x20;
            c->x[2] = sp + 0x18ull;
            t34_call(c, 0x01588270ull, 0x0158809cull);
            if ((c->x[0] & 1ull) == 0ull) {
                use_home = 1;
            } else {
                if (m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x174u) != 0u) {
                    c->x[0]  = 0ull;
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                m_st8(m, sp32 + 0x18u, 3u);
                c->x[1] = sp + 0x30ull;
                c->x[2] = sp + 0x18ull;
                t34_call(c, 0x01588270ull, 0x015880c0ull);
                if ((c->x[0] & 1ull) == 0ull) {
                    c->x[0]  = 0ull;
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                }
                uint32_t y3c8 = m_ld32(m, x19 + 0x3c8u);
                m_st32(m, sp32 + 0x34u, y3c8);
                m_st32(m, x19 + 0x330u, m_ld32(m, sp32 + 0x30u));
                m_st32(m, x19 + 0x334u, y3c8);
                m_st32(m, x19 + 0x338u, m_ld32(m, sp32 + 0x38u));
            }
        }
    }

    if (use_home) {
        m_st64(m, x19 + 0x330u, m_ld64(m, x19 + 0x318u));
        m_st32(m, x19 + 0x338u, m_ld32(m, x19 + 0x320u));
    }
    m_st8(m, x19 + 0x300u, (uint8_t)(m_ld8(m, x19 + 0x300u) | 1u));
    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 55. 0x015883f0: Fish sea swim target pick (382 insns COLD, inline TLS!)
ACNH_HOT void hle_game_015883f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    m_st8(m, sp32 + 0x54u, 0u);
    m_st8(m, sp32 + 0x50u, 0u);
    c->x[0] = (uint64_t)x19;
    c->x[1] = sp + 0x50ull;
    c->x[2] = sp + 0x54ull;
    t34_call_hle(c, hle_game_01587610, 0x01587610ull, 0x01588428ull);

    uint32_t x20 = x19 + 0x38cu;
    m_st64(m, sp32 + 0x40u, m_ld64(m, x20));
    m_st32(m, sp32 + 0x44u, m_ld32(m, x19 + 0x3c8u));
    m_st32(m, sp32 + 0x48u, m_ld32(m, x19 + 0x394u));

    float dx1   = m_ldf32(m, x19 + 0x318u) - m_ldf32(m, x19 + 0x330u);
    float dz1   = m_ldf32(m, x19 + 0x320u) - m_ldf32(m, x19 + 0x338u);
    float dist1 = t34_sqrtf_fallback(c, (dx1 * dx1) + (dz1 * dz1), 0x01588490ull);
    uint32_t poff1 = (m_ld32(m, x19 + 0x460u) == 1u) ? 0xf0u : 0xc0u;
    float    lim1  = t34_fish_param_f32(c, x19, poff1, 0x01588484ull, 0x015884b4ull) + 1.0f;
    int      home  = (dist1 > lim1);

    if (!home) {
        float dx2   = m_ldf32(m, x19 + 0x318u) - m_ldf32(m, x19 + 0x38cu);
        float dz2   = m_ldf32(m, x19 + 0x320u) - m_ldf32(m, x19 + 0x394u);
        float dist2 = t34_sqrtf_fallback(c, (dx2 * dx2) + (dz2 * dz2), 0x01588518ull);
        uint32_t poff2 = (m_ld32(m, x19 + 0x460u) == 1u) ? 0xf0u : 0xc0u;
        float    lim2  = t34_fish_param_f32(c, x19, poff2, 0x0158850cull, 0x0158853cull) + 1.0f;
        home           = (dist2 > lim2);
    }

    if (home) {
        m_st64(m, x19 + 0x330u, m_ld64(m, x19 + 0x318u));
        m_st32(m, x19 + 0x338u, m_ld32(m, x19 + 0x320u));
        m_st8(m, x19 + 0x300u, (uint8_t)(m_ld8(m, x19 + 0x300u) | 1u));
        c->x[0]  = 1ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld8(m, sp32 + 0x54u) != 0u && m_ld8(m, sp32 + 0x50u) == 0u) {
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 0x30ull;
    c->x[1] = (uint64_t)x20;
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0171dcd0, 0x0171dcd0ull, 0x015885fcull);

    float fx   = m_ldf32(m, sp32 + 0x30u);
    float fz   = m_ldf32(m, sp32 + 0x38u);
    float flen = t34_sqrtf_fallback(c, (fx * fx) + (fz * fz), 0x015887bcull);
    uint32_t tls_slot_ptr = m_ldp32(m, 0x042d2b68u);

    if (flen == 0.0f) {
        float s9  = t34_fish_param_f32(c, x19, 0x1b0u, 0x0158862cull, 0x01588640ull);
        float s10 = s9 + s9;
        float r0  = t34_tls_rand_f32(c, tls_slot_ptr, 0x01588654ull, 0x0158865cull);
        float s12 = (s10 * r0) - s9;

        uint64_t rng1 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01588684ull);
        float    a1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01588690ull, 0x015886a4ull);
        float    a2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x015886b0ull, 0x015886c4ull);
        c->x[0]       = rng1;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x015886d4ull);
        float r1    = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float deg2r = m_ldf32(m, 0x039d5eccu);
        v_setf32_zero_hi(c, 0u, (((a1 + a2) * r1) - a1) * deg2r);
        t34_call(c, 0x0101c3f0ull, 0x015886fcull);
        m_stf32(m, sp32 + 0x40u, m_ldf32(m, sp32 + 0x40u) + (s12 * v_get_f32(c, 0u)));

        float r2    = t34_tls_rand_f32(c, tls_slot_ptr, 0x01588714ull, 0x01588718ull);
        float s9_b  = (s10 * r2) - s9;
        uint64_t rng3 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01588738ull);
        float    b1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01588744ull, 0x01588758ull);
        float    b2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01588764ull, 0x01588778ull);
        c->x[0]       = rng3;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01588788ull);
        float r3 = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        v_setf32_zero_hi(c, 0u, (((b1 + b2) * r3) - b1) * deg2r);
        t34_call(c, 0x0101c3e0ull, 0x015887a4ull);
        m_stf32(m, sp32 + 0x48u, m_ldf32(m, sp32 + 0x48u) + (s9_b * v_get_f32(c, 0u)));
    } else {
        uint64_t rng0 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x015887d4ull);
        float    a1   = t34_fish_param_f32(c, x19, 0x1e0u, 0x015887e0ull, 0x015887f4ull);
        float    a2   = t34_fish_param_f32(c, x19, 0x1e0u, 0x01588800ull, 0x01588814ull);
        c->x[0]       = rng0;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01588824ull);
        float r0 = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float s8 = ((a1 + a2) * r0) - a1;

        m_stf32(m, sp32 + 0x20u, m_ldf32(m, x19 + 0x38cu) - m_ldf32(m, sp32 + 0x30u));
        m_stf32(m, sp32 + 0x24u, m_ldf32(m, x19 + 0x390u) - m_ldf32(m, sp32 + 0x34u));
        m_stf32(m, sp32 + 0x28u, m_ldf32(m, x19 + 0x394u) - m_ldf32(m, sp32 + 0x38u));
        c->x[0] = (uint64_t)x20;
        c->x[1] = sp + 0x20ull;
        c->x[8] = sp + 0x58ull;
        t34_call_hle(c, hle_game_0101c780, 0x0101c780ull, 0x0158887cull);

        uint64_t rng1 = t34_get_tls_value(c, m_ld32(m, tls_slot_ptr), 0x01588884ull);
        float    p1b0 = t34_fish_param_f32(c, x19, 0x1b0u, 0x01588890ull, 0x015888a4ull);
        c->x[0]       = rng1;
        t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x015888b8ull);
        float    r1   = u32_to_f32(0x3f800000u | (((uint32_t)c->x[0] >> 9) & 0x7fffffu)) + (-1.0f);
        float    s9   = ((p1b0 + (-5.0f)) * r1) + 5.0f;
        float    ang  = (s8 + ((float)m_ld32(m, sp32 + 0x58u) * m_ldf32(m, 0x039d5e24u))) * m_ldf32(m, 0x039d6388u);
        m_st32(m, sp32 + 0x20u, (uint32_t)arm_fcvtzs_i64(ang));
        c->x[0] = sp + 0x20ull;
        c->x[1] = sp + 0x40ull;
        v_setf32_zero_hi(c, 0u, 1.0f);
        t34_call_hle(c, hle_game_0101cb70, 0x0101cb70ull, 0x0158890cull);

        m_stf32(m, sp32 + 0x40u, (m_ldf32(m, sp32 + 0x40u) * s9) + m_ldf32(m, x19 + 0x38cu));
        m_stf32(m, sp32 + 0x44u, (s9 * m_ldf32(m, sp32 + 0x44u)) + m_ldf32(m, x19 + 0x390u));
        m_stf32(m, sp32 + 0x48u, (s9 * m_ldf32(m, sp32 + 0x48u)) + m_ldf32(m, x19 + 0x394u));
    }

    c->x[0] = sp + 0x10ull;
    c->x[1] = (uint64_t)(x19 + 0x330u);
    t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01588950ull);
    c->x[0] = sp + 0x10ull;
    t34_call(c, 0x017ad180ull, 0x01588958ull);
    uint32_t bad = (uint32_t)c->x[0];
    c->x[0]      = sp + 0x10ull;
    t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01588964ull);

    if ((bad & 1u) != 0u) {
        m_st64(m, x19 + 0x330u, m_ld64(m, x19 + 0x318u));
        m_st32(m, x19 + 0x338u, m_ld32(m, x19 + 0x320u));
    } else {
        m_st8(m, sp32 + 0x08u, 6u);
        c->x[1] = sp + 0x40ull;
        c->x[2] = sp + 0x08ull;
        t34_call(c, 0x01588270ull, 0x0158898cull);
        if ((c->x[0] & 1ull) == 0ull) {
            c->x[0]  = 0ull;
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
        uint32_t y3c8 = m_ld32(m, x19 + 0x3c8u);
        m_st32(m, sp32 + 0x44u, y3c8);
        m_st32(m, x19 + 0x330u, m_ld32(m, sp32 + 0x40u));
        m_st32(m, x19 + 0x334u, y3c8);
        m_st32(m, x19 + 0x338u, m_ld32(m, sp32 + 0x48u));
    }
    m_st8(m, x19 + 0x300u, (uint8_t)(m_ld8(m, x19 + 0x300u) | 1u));
    c->x[0]  = 1ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 56. 0x01588d40: Fish apply water current drift (26 insns COLD)
ACNH_HOT void hle_game_01588d40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x1  = (uint32_t)c->x[1];
    float    s8  = m_ldf32(m, x1 + 0u);
    float    s9  = m_ldf32(m, x1 + 4u);
    float    s10 = m_ldf32(m, x1 + 8u);

    c->x[0] = sp;
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0171dcd0, 0x0171dcd0ull, 0x01588d68ull);

    float k  = m_ldf32(m, 0x039d6328u); // 0.2f
    float f0 = m_ldf32(m, sp32 + 0u) * k;
    float f3 = m_ldf32(m, sp32 + 4u) * k;
    float f2 = m_ldf32(m, sp32 + 8u) * k;
    m_stf32(m, sp32 + 0u, f0);
    m_stf32(m, sp32 + 4u, f3);

    v_setf32_zero_hi(c, 0u, s8 + f0);
    v_setf32_zero_hi(c, 1u, s9 + f3);
    v_setf32_zero_hi(c, 2u, s10 + f2);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 57. 0x01588db0: Fish update swim anim speed (111 insns COLD, 9-case switch)
ACNH_HOT void hle_game_01588db0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w20      = (uint32_t)c->x[1];

    c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x48u) + 0x60u);
    t34_call(c, 0x01046f30ull, 0x01588dd4ull);
    float s8 = v_get_f32(c, 0u);
    m_stf32(m, x19 + 0x35cu, s8);

    switch (w20) {
    case 0u:
        m_st32(m, x19 + 0x35cu, t34_fish_param_u32(c, x19, 0x210u, 0x01588e20ull, 0x01588e34ull));
        break;
    case 1u: {
        float p240 = t34_fish_param_f32(c, x19, 0x240u, 0x01588e48ull, 0x01588e5cull);
        if (s8 < p240) {
            m_stf32(m, x19 + 0x35cu, m_ldf32(m, x19 + 0x370u) + m_ldf32(m, x19 + 0x35cu));
        }
        break;
    }
    case 2u:
    case 3u:
        if (s8 > m_ldf32(m, x19 + 0x368u)) {
            m_stf32(m, x19 + 0x35cu, s8 - m_ldf32(m, x19 + 0x36cu));
        }
        break;
    case 4u: {
        float p210 = t34_fish_param_f32(c, x19, 0x210u, 0x01588e80ull, 0x01588e94ull);
        if (s8 > p210) {
            m_stf32(m, x19 + 0x35cu, m_ldf32(m, x19 + 0x35cu) - m_ldf32(m, x19 + 0x36cu));
        }
        break;
    }
    case 6u: {
        float p240 = t34_fish_param_f32(c, x19, 0x240u, 0x01588eb8ull, 0x01588eccull);
        if (s8 < (p240 + p240)) {
            float cur   = m_ldf32(m, x19 + 0x35cu);
            float p240b = t34_fish_param_f32(c, x19, 0x240u, 0x01588ee8ull, 0x01588efcull);
            float base;
            if (cur < p240b) {
                uint32_t u = t34_fish_param_u32(c, x19, 0x240u, 0x01588f10ull, 0x01588f24ull);
                m_st32(m, x19 + 0x35cu, u);
                base = u32_to_f32(u);
            } else {
                base = m_ldf32(m, x19 + 0x35cu);
            }
            m_stf32(m, x19 + 0x35cu, m_ldf32(m, x19 + 0x36cu) + base);
        }
        break;
    }
    case 8u:
        m_st32(m, x19 + 0x35cu, 0x40200000u); // 2.5f
        break;
    default:
        break;
    }

    c->x[0] = m_ld64(m, m_ldp32(m, x19 + 0x48u) + 0x60u);
    v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x35cu));
    c->x[30] = saved_lr;
    t34_tail_call(c, 0x01046f50ull);
}

// ============================================================================
// Wave H — Insect P1 COLD Callees Pack (7 PCs)
//   0x01884e20, 0x01885de0, 0x018bb130, 0x018b1910,
//   0x01893d00, 0x01893f90, 0x0189af60
// ============================================================================

// 58. 0x01884e20: Insect hasNetCaught / null-safe thunk -> 0x01954d20 (4 insns COLD)
ACNH_HOT void hle_game_01884e20(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       x0 = m_ld64(m, (uint32_t)c->x[0] + 0x3d0u);
    c->x[0]           = x0;
    if (x0 != 0ull) {
        t34_tail_call(c, 0x01954d20ull);
    }
}

// 59. 0x01885de0: Insect isNotCaptured (!0x01954e20) (12 insns COLD)
ACNH_HOT void hle_game_01885de0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       x0 = m_ld64(m, (uint32_t)c->x[0] + 0x3d0u);
    if (x0 == 0ull) {
        c->x[0] = 1ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]           = x0;
    t34_call_hle(c, hle_game_01954e20, 0x01954e20ull, 0x01885df4ull);
    c->x[0]  = (c->x[0] ^ 1ull) & 1ull;
    c->x[30] = saved_lr;
}

// 60. 0x018bb130: Insect ground-wait player-on-same-unit check (57 insns COLD)
ACNH_HOT void hle_game_018bb130(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_sp = c->sp;
    uint64_t       saved_lr = c->x[30];
    uint64_t       sp       = saved_sp - 0x60ull;
    uint32_t       sp32     = (uint32_t)sp;
    c->sp                   = sp;

    uint32_t self = (uint32_t)c->x[0];
    c->x[0]       = sp + 0x30ull; // x29 - 0x20
    c->x[1]       = (uint64_t)(self + 0x334u);
    t34_call(c, 0x01567f90ull, 0x018bb14cull);

    c->x[8] = sp + 0x20ull;
    t34_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x018bb154ull);
    c->x[8] = sp + 0x10ull;
    t34_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x018bb15cull);

    uint32_t retv = 0u;
    c->x[0]       = sp + 0x20ull;
    c->x[1]       = sp + 0x10ull;
    t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x018bb168ull);
    while ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp + 0x20ull;
        t34_call_hle(c, hle_game_01e669b0, 0x01e669b0ull, 0x018bb190ull);
        c->x[1] = c->x[0];
        c->x[0] = sp + 0x48ull; // x29 - 8
        t34_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x018bb19cull);

        c->x[0] = sp + 0x48ull;
        c->x[1] = 1ull;
        t34_call(c, 0x01da59b0ull, 0x018bb1a8ull);
        if (c->x[0] != 0ull) {
            c->x[1] = c->x[0] + 0x10ull;
            c->x[0] = sp;
            t34_call(c, 0x01567f90ull, 0x018bb1b8ull);
            int same = (m_ld32(m, sp32 + 0x08u) == m_ld32(m, sp32 + 0x38u) &&
                        m_ld32(m, sp32 + 0x0cu) == m_ld32(m, sp32 + 0x3cu));
            c->x[0] = sp;
            t34_call(c, 0x015681d0ull, same ? 0x018bb20cull : 0x018bb1e0ull);
            if (same) {
                retv = 1u;
                break;
            }
        }
        c->x[0] = sp + 0x20ull;
        t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x018bb178ull);
        c->x[0] = sp + 0x20ull;
        c->x[1] = sp + 0x10ull;
        t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x018bb184ull);
    }

    c->x[0] = sp + 0x30ull;
    t34_call(c, 0x015681d0ull, 0x018bb1f0ull);

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 61. 0x018b1910: Insect tile-state check (60 insns COLD)
ACNH_HOT void hle_game_018b1910(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_sp = c->sp;
    uint64_t       saved_lr = c->x[30];
    uint64_t       sp       = saved_sp - 0x60ull;
    uint32_t       sp32     = (uint32_t)sp;
    c->sp                   = sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t retv = 2u;

    t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x018b192cull);
    c->x[1] = c->x[0];
    c->x[0] = sp + 0x30ull; // x29 - 0x20
    t34_call(c, 0x01567f90ull, 0x018b1938ull);

    c->x[0] = sp + 0x30ull;
    t34_call(c, 0x01187f80ull, 0x018b1940ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x018b194cull);
        t34_call(c, 0x019f21f0ull, 0x018b1950ull);
        float s8 = v_get_f32(c, 0u);
        c->x[0]  = (uint64_t)x19;
        t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x018b195cull);
        float s0 = m_ldf32(m, (uint32_t)c->x[0] + 4u);
        if (s8 == s0) {
            c->x[0] = (uint64_t)x19;
            t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x018b1994ull);
            c->x[1] = c->x[0];
            c->x[0] = sp + 0x20ull;
            t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x018b19a0ull);

            c->x[0] = sp + 8ull;
            t34_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x018b19a8ull);

            c->x[0] = sp + 8ull;
            c->x[1] = 0ull;
            c->x[2] = sp + 0x20ull;
            c->x[3] = 0ull;
            t34_call(c, 0x01a14d00ull, 0x018b19bcull);

            c->x[1] = c->x[0];
            c->x[0] = sp;
            t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x018b19c8ull);

            c->x[0] = sp;
            t34_call_hle(c, hle_game_01f59280, 0x01f59280ull, 0x018b19d0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                retv = 1u;
            } else {
                retv = ((int16_t)m_ld16(m, sp32) != -2) ? 2u : 0u;
            }

            c->x[0] = sp + 8ull;
            t34_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x018b19f4ull);
            c->x[0] = sp + 0x20ull;
            t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x018b19fcull);
        }
    }

    c->x[0] = sp + 0x30ull;
    t34_call(c, 0x015681d0ull, 0x018b1974ull);

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 62. 0x01893d00: Insect find-nearby-flower/tree perch (163 insns COLD)
ACNH_HOT void hle_game_01893d00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t id  = m_ld32(m, x19 + 0x3a8u);
    uint32_t sub = id - 0xd95u;
    if ((sub <= 7u && (((1u << sub) & 0x85u) != 0u)) || id == 0x248u || id == 0x262u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x100ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t retv = 0u;
    c->x[0]       = sp + 0xc0ull; // x29 - 0x30
    c->x[1]       = (uint64_t)(x19 + 0x334u);
    t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01893d5cull);

    if (m_ld32(m, sp32 + 0xc8u) != m_ld32(m, x19 + 0x598u) ||
        m_ld32(m, sp32 + 0xccu) != m_ld32(m, x19 + 0x59cu)) {
        c->x[0] = sp + 0x98ull; // x29 - 0x58
        t34_call(c, 0x0156b9d0ull, 0x01893d8cull);

        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x01893d94ull);
        c->x[1] = c->x[0];
        c->x[0] = sp + 0x98ull;
        c->x[2] = 3ull;
        c->x[3] = 3ull;
        t34_call(c, 0x0156bd80ull, 0x01893da8ull);

        c->x[0] = sp + 0x70ull;
        t34_call(c, 0x0152ba70ull, 0x01893db4ull);
        c->x[0] = sp + 0x98ull;
        c->x[1] = sp + 0x70ull;
        t34_call(c, 0x0156c390ull, 0x01893dc0ull);

        uint64_t x20 = sp + 0x78ull;
        uint64_t x21 = sp + 0x88ull;
        c->x[0] = sp + 0x50ull;
        c->x[1] = x20;
        c->x[2] = x21;
        c->x[3] = x20;
        t34_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01893ddcull);

        c->x[0] = sp + 0x08ull;
        c->x[1] = x20;
        c->x[2] = x21;
        c->x[3] = x21;
        t34_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01893df4ull);

        c->x[0] = sp + 0x08ull;
        t34_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01893dfcull);
        uint32_t it_end = (uint32_t)c->x[0];
        m_st64(m, sp32 + 0x30u, m_ld64(m, it_end + 0u));
        m_st64(m, sp32 + 0x38u, m_ld64(m, it_end + 8u));
        c->x[0] = sp + 0x40ull;
        c->x[1] = (uint64_t)(it_end + 0x10u);
        t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01893e18ull);

        c->x[0] = sp + 0x08ull;
        t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x01893e20ull);

        int found = 0;
        c->x[0]   = sp + 0x50ull;
        c->x[1]   = sp + 0x30ull;
        t34_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01893e2cull);
        while ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0x50ull;
            t34_call_hle(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x01893e5cull);
            c->x[1] = c->x[0];
            c->x[0] = sp + 0x08ull;
            t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01893e68ull);

            v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x338u));
            c->x[0] = sp + 0x08ull;
            t34_call(c, 0x01895740ull, 0x01893e74ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = 0ull;
                c->x[2] = sp + 0x08ull;
                c->x[3] = 1ull;
                t34_call(c, 0x01895980ull, 0x01893e8cull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st8(m, x19 + 0x3fau, 0u);
                    c->x[0] = (uint64_t)x19;
                    t34_call_hle(c, hle_game_018d8c70, 0x018d8c70ull, 0x01893e9cull);
                    c->x[1] = (uint64_t)(uint32_t)c->x[0];
                    c->x[0] = (uint64_t)x19;
                    t34_call_hle(c, hle_game_018857a0, 0x018857a0ull, 0x01893ea8ull);
                    m_st8(m, x19 + 0x3b4u, 0u);
                    c->x[0] = sp + 0x08ull;
                    t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01893eb4ull);
                    found = 1;
                    break;
                }
            }
            c->x[0] = sp + 0x08ull;
            t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01893e3cull);
            c->x[0] = sp + 0x50ull;
            t34_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x01893e44ull);
            c->x[0] = sp + 0x50ull;
            c->x[1] = sp + 0x30ull;
            t34_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01893e50ull);
        }

        c->x[0] = sp + 0x30ull;
        t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, found ? 0x01893ebcull : 0x01893ed4ull);
        c->x[0] = sp + 0x50ull;
        t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, found ? 0x01893ec4ull : 0x01893edcull);

        if (found) {
            retv = 1u;
        } else {
            uint64_t lim_p = m_ld64(m, 0x042d7370u);
            c->x[0]        = sp + 0x08ull;
            c->x[1]        = lim_p;
            c->x[2]        = lim_p;
            t34_call_hle(c, hle_game_0152bc00, 0x0152bc00ull, 0x01893ef0ull);
            c->x[0] = sp + 0x08ull;
            c->x[1] = sp + 0xc0ull;
            t34_call(c, 0x019f1bb0ull, 0x01893efcull);

            v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0x338u));
            c->x[0] = sp + 0x10ull;
            t34_call(c, 0x01895740ull, 0x01893f0cull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = 0ull;
                c->x[2] = sp + 0x10ull;
                c->x[3] = 1ull;
                t34_call(c, 0x01895980ull, 0x01893f24ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st8(m, x19 + 0x3fau, 0u);
                    c->x[0] = (uint64_t)x19;
                    t34_call_hle(c, hle_game_018d8c70, 0x018d8c70ull, 0x01893f38ull);
                    c->x[1] = (uint64_t)(uint32_t)c->x[0];
                    c->x[0] = (uint64_t)x19;
                    t34_call_hle(c, hle_game_018857a0, 0x018857a0ull, 0x01893f44ull);
                    m_st8(m, x19 + 0x3b4u, 0u);
                    retv = 1u;
                }
            }
            c->x[0] = sp + 0x08ull;
            t34_call(c, 0x0152c0e0ull, 0x01893f5cull);
        }

        c->x[0] = sp + 0x70ull;
        t34_call(c, 0x0152c0e0ull, 0x01893f64ull);
        c->x[0] = sp + 0x98ull;
        t34_call(c, 0x0156bf80ull, 0x01893f6cull);
    }

    c->x[0] = sp + 0xc0ull;
    t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01893f74ull);

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 63. 0x01893f90: Insect find-nearby-water/cliff landing spot (317 insns COLD)
ACNH_HOT void hle_game_01893f90(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t id  = m_ld32(m, x19 + 0x3a8u);
    if (id != 0x248u && id != 0x262u && id != 0xd9cu && id != 0xd95u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x1d0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t retv = 0u;
    c->x[0]       = sp + 0x110ull; // x29 - 0xb0
    t34_call(c, 0x01713bc0ull, 0x01893ffcull);
    c->x[0] = sp + 0x110ull;
    t34_call(c, 0x01713ce0ull, 0x01894004ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp + 0xe8ull; // x29 - 0xd8
        t34_call(c, 0x0156b9d0ull, 0x01894018ull);

        c->x[0] = (uint64_t)x19;
        t34_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x01894020ull);
        c->x[1] = c->x[0];
        c->x[0] = sp + 0xe8ull;
        c->x[2] = 3ull;
        c->x[3] = 3ull;
        t34_call(c, 0x0156bd80ull, 0x01894034ull);

        uint64_t u_min = sp + 0xf0ull;
        uint64_t u_max = sp + 0x100ull;
        c->x[0] = sp + 0xc8ull;
        c->x[1] = u_min;
        c->x[2] = u_max;
        c->x[3] = u_min;
        t34_call(c, 0x0156c480ull, 0x01894050ull);

        c->x[0] = sp + 0x68ull;
        c->x[1] = u_min;
        c->x[2] = u_max;
        c->x[3] = u_max;
        t34_call(c, 0x0156c480ull, 0x01894068ull);

        c->x[0] = sp + 0x68ull;
        t34_call(c, 0x0156c4a0ull, 0x01894070ull);
        uint32_t end_it = (uint32_t)c->x[0];
        m_st64(m, sp32 + 0xa8u, m_ld64(m, end_it + 0u));
        m_st64(m, sp32 + 0xb0u, m_ld64(m, end_it + 8u));
        c->x[0] = sp + 0xb8ull;
        c->x[1] = (uint64_t)(end_it + 0x10u);
        t34_call(c, 0x01568190ull, 0x0189408cull);

        c->x[0] = sp + 0x68ull;
        t34_call(c, 0x0156c490ull, 0x01894094ull);

        uint32_t zvec = m_ldp32(m, 0x042d06b0u);
        int      found = 0;

        c->x[0] = sp + 0xc8ull;
        c->x[1] = sp + 0xa8ull;
        t34_call(c, 0x0156c520ull, 0x018940a0ull);
        while ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = sp + 0xc8ull;
            t34_call(c, 0x0156c530ull, 0x018940d8ull);
            c->x[1] = c->x[0];
            c->x[0] = sp + 0x98ull;
            t34_call(c, 0x01568190ull, 0x018940e4ull);

            c->x[0] = sp + 0x110ull;
            c->x[1] = sp + 0x90ull;
            c->x[2] = sp + 0x98ull;
            c->x[3] = 0ull;
            t34_call(c, 0x01713f10ull, 0x018940f8ull);

            c->x[0] = sp + 0x68ull;
            t34_call(c, 0x0152ba70ull, 0x01894100ull);
            c->x[0] = sp + 0x98ull;
            c->x[1] = sp + 0x68ull;
            t34_call_hle(c, hle_game_015685d0, 0x015685d0ull, 0x0189410cull);

            uint64_t g_min = sp + 0x70ull;
            uint64_t g_max = sp + 0x80ull;
            c->x[0] = sp + 0x48ull;
            c->x[1] = g_min;
            c->x[2] = g_max;
            c->x[3] = g_min;
            t34_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01894120ull);

            c->x[0] = sp + 0x118ull; // x29 - 0xa8
            c->x[1] = g_min;
            c->x[2] = g_max;
            c->x[3] = g_max;
            t34_call_hle(c, hle_game_0152c950, 0x0152c950ull, 0x01894134ull);

            c->x[0] = sp + 0x118ull;
            t34_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x0189413cull);
            uint32_t g_end = (uint32_t)c->x[0];
            m_st64(m, sp32 + 0x28u, m_ld64(m, g_end + 0u));
            m_st64(m, sp32 + 0x30u, m_ld64(m, g_end + 8u));
            c->x[0] = sp + 0x38ull;
            c->x[1] = (uint64_t)(g_end + 0x10u);
            t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01894150ull);

            c->x[0] = sp + 0x118ull;
            t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x01894158ull);

            uint32_t any_bad = 0u;
            c->x[0]          = sp + 0x48ull;
            c->x[1]          = sp + 0x28ull;
            t34_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x01894164ull);
            while ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = sp + 0x48ull;
                t34_call_hle(c, hle_game_0152c9e0, 0x0152c9e0ull, 0x01894174ull);
                c->x[1] = c->x[0];
                c->x[0] = sp + 0x118ull;
                t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x01894180ull);
                c->x[0] = sp + 0x118ull;
                t34_call(c, 0x01186cb0ull, 0x01894188ull);
                uint32_t w25 = (uint32_t)c->x[0];
                any_bad |= w25;
                c->x[0] = sp + 0x118ull;
                t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01894198ull);
                if ((w25 & 1u) != 0u) {
                    break;
                }
                c->x[0] = sp + 0x48ull;
                t34_call_hle(c, hle_game_0152c970, 0x0152c970ull, 0x018941a4ull);
                c->x[0] = sp + 0x48ull;
                c->x[1] = sp + 0x28ull;
                t34_call_hle(c, hle_game_0152c9b0, 0x0152c9b0ull, 0x018941b0ull);
            }

            c->x[0] = sp + 0x28ull;
            t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x018941bcull);
            c->x[0] = sp + 0x48ull;
            t34_call_hle(c, hle_game_0152c960, 0x0152c960ull, 0x018941c4ull);
            c->x[0] = sp + 0x68ull;
            t34_call(c, 0x0152c0e0ull, 0x018941ccull);
            c->x[0] = sp + 0x98ull;
            c->x[1] = sp + 0x28ull;
            t34_call(c, 0x01568360ull, 0x018941d8ull);

            if ((any_bad & 1u) == 0u) {
                c->x[0] = sp + 0x110ull;
                c->x[1] = sp + 0x90ull;
                c->x[2] = 0ull;
                t34_call(c, 0x01714830ull, 0x01894214ull);
                if ((int32_t)c->x[0] >= 1) {
                    c->x[0] = (uint64_t)(x19 + 0x3e8u);
                    t34_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x01894224ull);
                    uint32_t w28 = (uint32_t)c->x[0] >> 30;
                    for (uint32_t w25 = 0u; w25 < 4u; w25++) {
                        uint32_t dir = (w28 + w25) & 3u;
                        m_st64(m, sp32 + 0x20u, m_ld64(m, sp32 + 0x90u));
                        c->x[0] = sp + 0x118ull;
                        c->x[1] = sp + 0x98ull;
                        t34_call(c, 0x01568190ull, 0x01894248ull);

                        float s8  = m_ldf32(m, zvec + 0u);
                        float s11 = m_ldf32(m, zvec + 4u);
                        float s12 = m_ldf32(m, zvec + 8u);
                        if (dir == 1u) {
                            m_st32(m, sp32 + 0x24u, m_ld32(m, sp32 + 0x24u) + 1u);
                            s12 += 6.0f;
                        } else if (dir == 2u) {
                            m_st32(m, sp32 + 0x20u, m_ld32(m, sp32 + 0x20u) - 1u);
                            s8 += (-6.0f);
                        } else if (dir == 3u) {
                            m_st32(m, sp32 + 0x20u, m_ld32(m, sp32 + 0x20u) + 1u);
                            s8 += 6.0f;
                        } else {
                            m_st32(m, sp32 + 0x24u, m_ld32(m, sp32 + 0x24u) - 1u);
                            s12 += (-6.0f);
                        }

                        c->x[0] = sp + 0x110ull;
                        c->x[1] = sp + 0x20ull;
                        c->x[2] = 0ull;
                        t34_call(c, 0x01714060ull, 0x018942c4ull);
                        if ((uint32_t)c->x[0] == 0u) {
                            m_stf32(m, sp32 + 0x10u, s8 + m_ldf32(m, sp32 + 0x28u));
                            m_stf32(m, sp32 + 0x14u, s11 + m_ldf32(m, sp32 + 0x2cu));
                            m_stf32(m, sp32 + 0x18u, s12 + m_ldf32(m, sp32 + 0x30u));
                            m_st8(m, x19 + 0x3fau, (uint8_t)dir);
                            c->x[0] = sp + 0x10ull;
                            t34_call(c, 0x018dc8d0ull, 0x01894300ull);
                            if ((c->x[0] & 1ull) == 0u) {
                                c->x[0] = sp + 0x68ull;
                                t34_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x01894324ull);
                                c->x[0] = sp + 0x48ull;
                                c->x[1] = sp + 0x10ull;
                                t34_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01894330ull);
                                c->x[0] = sp + 0x68ull;
                                c->x[1] = 0ull;
                                c->x[2] = sp + 0x48ull;
                                c->x[3] = 0ull;
                                t34_call(c, 0x01a14d00ull, 0x01894344ull);
                                int16_t item_id = (int16_t)m_ld16(m, (uint32_t)c->x[0]);
                                c->x[0] = sp + 0x48ull;
                                t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x01894350ull);

                                int ok_spot = 0;
                                if (item_id == -2) {
                                    c->x[0] = sp + 0x28ull;
                                    c->x[1] = 0ull;
                                    t34_call(c, 0x0154c8f0ull, 0x01894364ull);
                                    uint32_t h1 = (uint32_t)c->x[0];
                                    m_st32(m, sp32 + 0x48u, h1);
                                    c->x[0] = sp + 0x10ull;
                                    c->x[1] = 0ull;
                                    t34_call(c, 0x0154c8f0ull, 0x01894378ull);
                                    uint32_t h2 = (uint32_t)c->x[0];
                                    m_st32(m, sp32 + 0x0cu, h2);
                                    if (h1 == h2) {
                                        m_st32(m, x19 + 0x328u, m_ld32(m, sp32 + 0x10u));
                                        m_st32(m, x19 + 0x32cu, m_ld32(m, sp32 + 0x14u));
                                        m_st32(m, x19 + 0x330u, m_ld32(m, sp32 + 0x18u));
                                        c->x[0] = (uint64_t)(x19 + 0x328u);
                                        c->x[1] = 0ull;
                                        t34_call(c, 0x0118b4f0ull, 0x018943acull);
                                        float    y0  = v_get_f32(c, 0u);
                                        uint32_t obj = m_ldp32(m, x19 + 0x490u) + 0x150u;
                                        c->x[0]      = (uint64_t)obj;
                                        t34_call(c, m_ld64(m, m_ldp32(m, obj) + 0xf0u), 0x018943c4ull);
                                        m_stf32(m, x19 + 0x32cu, y0 + m_ldf32(m, (uint32_t)c->x[0]));
                                        ok_spot = 1;
                                    }
                                }
                                c->x[0] = sp + 0x68ull;
                                t34_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x018943e4ull);
                                c->x[0] = sp + 0x118ull;
                                t34_call(c, 0x015681d0ull, 0x018943ecull);
                                if (ok_spot) {
                                    found = 1;
                                    break;
                                }
                                continue;
                            }
                        }
                        c->x[0] = sp + 0x118ull;
                        t34_call(c, 0x015681d0ull, 0x0189430cull);
                    }
                    if (found) {
                        break;
                    }
                }
            }

            c->x[0] = sp + 0x98ull;
            t34_call(c, 0x015681d0ull, 0x01894404ull);
            c->x[0] = sp + 0xc8ull;
            t34_call(c, 0x0156c4a0ull, 0x0189440cull);
            c->x[0] = sp + 0xc8ull;
            c->x[1] = sp + 0xa8ull;
            t34_call(c, 0x0156c520ull, 0x01894418ull);
        }

        if (found) {
            c->x[0] = sp + 0x98ull;
            t34_call(c, 0x015681d0ull, 0x01894434ull);
            retv = 1u;
        }
        c->x[0] = sp + 0xa8ull;
        t34_call(c, 0x0156c490ull, 0x0189443cull);
        c->x[0] = sp + 0xc8ull;
        t34_call(c, 0x0156c490ull, 0x01894444ull);
        c->x[0] = sp + 0xe8ull;
        t34_call(c, 0x0156bf80ull, 0x01894454ull);
    }

    c->x[0]  = (uint64_t)retv;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 64. 0x0189af60: Insect vertical fly velocity chase (83 insns COLD)
ACNH_HOT void hle_game_0189af60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];

    float s1   = m_ldf32(m, x19 + 0x358u);
    float s2   = m_ldf32(m, x19 + 0x554u) + s1;
    float posy = m_ldf32(m, m_ldp32(m, x19 + 0x300u) + 0x27cu);

    if (posy < s2) { // fcmp s0, s2; b.pl skips iff !(posy < s2)
        uint32_t p0 = m_ldp32(m, x19 + 0x4d0u) + 0xc0u;
        c->x[0]     = (uint64_t)p0;
        t34_call(c, m_ld64(m, m_ldp32(m, p0) + 0xf0u), 0x0189afa0ull);
        float tgt = m_ldf32(m, (uint32_t)c->x[0]);

        uint32_t p1 = m_ldp32(m, x19 + 0x4d0u) + 0xf0u;
        c->x[0]     = (uint64_t)p1;
        t34_call(c, m_ld64(m, m_ldp32(m, p1) + 0xf0u), 0x0189afb4ull);
        float step = m_ldf32(m, (uint32_t)c->x[0]);
        float cur  = m_ldf32(m, x19 + 0x40cu);

        if (cur < tgt) {
            float nxt = step + cur;
            m_stf32(m, x19 + 0x40cu, ((nxt < tgt) && !(nxt < cur)) ? nxt : tgt);
        } else if (cur > tgt) { // b.le skips iff !(cur > tgt)
            float nxt = cur - step;
            m_stf32(m, x19 + 0x40cu, (!(nxt <= tgt) && !(cur < nxt)) ? nxt : tgt);
        }
    } else {
        float hi_y = s1 + m_ldf32(m, x19 + 0x558u);
        if (hi_y < posy) { // fcmp s1, s0; b.pl skips iff !(hi_y < posy)
            float cur0 = m_ldf32(m, x19 + 0x40cu);
            if (cur0 > 0.0f) { // fcmp s0, #0.0; b.le skips iff !(cur0 > 0.0f)
                uint32_t p1 = m_ldp32(m, x19 + 0x4d0u) + 0xf0u;
                c->x[0]     = (uint64_t)p1;
                t34_call(c, m_ld64(m, m_ldp32(m, p1) + 0xf0u), 0x0189b014ull);
                float step = m_ldf32(m, (uint32_t)c->x[0]);
                float cur  = m_ldf32(m, x19 + 0x40cu);
                if (cur < 0.0f) {
                    float nxt = step + cur;
                    if ((nxt < 0.0f) && !(nxt < cur)) {
                        m_stf32(m, x19 + 0x40cu, nxt);
                    } else {
                        m_st32(m, x19 + 0x40cu, 0u);
                    }
                } else if (cur > 0.0f) {
                    float nxt = cur - step;
                    if (!(nxt <= 0.0f) && !(cur < nxt)) {
                        m_stf32(m, x19 + 0x40cu, nxt);
                    } else {
                        m_st32(m, x19 + 0x40cu, 0u);
                    }
                }
            }
        }
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// Wave H — FieldObjSubMgr P1 COLD Callees Pack (7 PCs)
//   0x014be1c0, 0x014a1d90, 0x014a1f70, 0x0149fb00,
//   0x0149fcd0, 0x0149fe30, 0x0149ff60
// ============================================================================

// 65. 0x014be1c0: FieldObjEventBuf::clearAll (33 insns COLD)
ACNH_HOT void hle_game_014be1c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t base     = x19 + 0x7258u;
    uint64_t reset_vt = m_ld64(m, 0x042d1478u) + 0x10ull;

    for (uint32_t off = 0u; off < 0xa00u; off += 0x20u) {
        uint32_t elem = base + off;
#ifndef GAME_HOT_HLE_STANDALONE
        // Wave Q16: NSO0-verified 0-ULP bit-exact skip! reset_vt = *(0x042d1478)+0x10 = 0x0401dfb0
        // has vfn[+0x10] == 0x010219e0 (`mov w0, wzr; ret`). Eliminates 80 indirect guest_calls/f!
        uint64_t elem_vt = m_ld64(m, elem);
        if (__builtin_expect(elem_vt == reset_vt, 1)) {
            continue;
        }
        uint64_t vfn10 = m_ld64(m, (uint32_t)elem_vt + 0x10u);
        if (__builtin_expect(vfn10 == 0x010219e0ull, 0)) {
            continue;
        }
        c->x[0] = (uint64_t)elem;
        t34_call(c, vfn10, 0x014be204ull);
#else
        c->x[0]       = (uint64_t)elem;
        t34_call(c, m_ld64(m, m_ldp32(m, elem) + 0x10u), 0x014be204ull);
#endif
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = (uint64_t)elem;
            t34_call(c, m_ld64(m, m_ldp32(m, elem)), 0x014be218ull);
            m_st64(m, elem, reset_vt);
        }
    }
    m_st32(m, x19 + 0x7c58u, 0u);
    c->x[30] = saved_lr;
}

// 66. 0x014a1d90: FieldObjSubMgr::pruneOutOfRange (119 insns COLD)
ACNH_HOT void hle_game_014a1d90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xf0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19  = (uint32_t)c->x[0];
    uint32_t retv = 0u;

    m_st32(m, sp32 + 0x88u, 0u); // x29 - 0x58
    c->x[0] = sp + 0x88ull;
    t34_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x014a1dc0ull);
    if ((c->x[0] & 1ull) == 0ull) {
        int32_t n = (int32_t)m_ld32(m, x19 + 0x18e08u);
        if (n >= 1) {
            uint64_t vt26 = m_ld64(m, 0x042e2408u) + 0x10ull;
            uint32_t x21  = x19 + 0x278u;
            for (int32_t w20 = 0; w20 < n; w20++, x21 += 0x50u) {
                if ((m_ld16(m, x21 + 0x44u) & 0xcu) != 8u) {
                    continue;
                }
                c->x[0] = (uint64_t)(x19 + 0x169f8u);
                c->x[1] = (uint64_t)m_ld32(m, x21 + 0x18u);
                c->x[2] = (uint64_t)m_ld32(m, x21 + 0x1cu);
                c->x[3] = 0ull;
                t34_call_hle(c, hle_game_014ac510, 0x014ac510ull, 0x014a1e80ull);

                uint32_t keep;
                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = sp + 0x58ull;
                    c->x[1] = (uint64_t)(x19 + 0x14508u);
                    t34_call(c, 0x0152c090ull, 0x014a1e90ull);
                    m_st64(m, sp32 + 0x58u, vt26);
                    m_st32(m, sp32 + 0x80u, m_ld32(m, x19 + 0x14530u));
                    c->x[0] = (uint64_t)(x19 + 0x14538u);
                    c->x[1] = (uint64_t)(x21 + 0x10u);
                    c->x[2] = 0ull;
                    t34_call(c, 0x01a0ead0ull, 0x014a1eacull);
                    keep    = (uint32_t)c->x[0];
                    c->x[0] = sp + 0x58ull;
                    t34_call(c, 0x0152c0e0ull, 0x014a1eb8ull);
                } else {
                    c->x[0] = sp + 0x28ull;
                    c->x[1] = (uint64_t)(x19 + 0x14568u);
                    t34_call(c, 0x0152c090ull, 0x014a1eccull);
                    m_st64(m, sp32 + 0x28u, m_ld64(m, 0x042e2408u) + 0x10ull);
                    m_st32(m, sp32 + 0x50u, m_ld32(m, x19 + 0x14590u));
                    c->x[0] = (uint64_t)(x19 + 0x14598u);
                    c->x[1] = (uint64_t)(x21 + 0x10u);
                    c->x[2] = 0ull;
                    t34_call(c, 0x01a0ead0ull, 0x014a1ef4ull);
                    keep    = (uint32_t)c->x[0];
                    c->x[0] = sp + 0x28ull;
                    t34_call(c, 0x0152c0e0ull, 0x014a1f00ull);
                }

                if ((keep & 1u) == 0u) {
                    c->x[0] = (uint64_t)x19;
                    c->x[1] = (uint64_t)(uint32_t)w20;
                    c->x[2] = 1ull;
                    t34_call(c, 0x014a1a70ull, 0x014a1f14ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = (uint64_t)(x19 + 0x145f8u);
                        c->x[1] = (uint64_t)(x21 + 0x10u);
                        c->x[2] = 0ull;
                        c->x[3] = (uint64_t)x21;
                        t34_call(c, 0x014ac760ull, 0x014a1f2cull);
                        retv = 1u;
                    }
                }
            }
        }
    }

    c->x[0]  = (uint64_t)(retv & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 67. 0x014a1f70: FieldObjSubMgr::syncActiveEntries (499 insns COLD)
ACNH_HOT void hle_game_014a1f70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x20      = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q14 Rank 3: Exact 0-write pre-check — when static RTTI guard [0x042e2310] is initialized
    // and NO entry in [0..n) has (flags & 8) != 0 && (flags & 0x404) != 0, 0x014a1f70 performs 0
    // guest mutations and returns 0 (avoids 2x ActorHandle::lock + 80x 0152b260/0152b3e0!).
    {
        uint32_t g310 = m_ldp32(m, 0x042e2310u);
        if (t34_va_ok((uint64_t)g310, 1ull) && (m_ld8(m, g310) & 1u) != 0u) {
            int32_t n_pre = (int32_t)m_ld32(m, x20 + 0x18e08u);
            uint8_t any_act = 0u;
            if (n_pre >= 1) {
                uint32_t e = x20 + 0x278u;
                for (int32_t k = 0; k < n_pre; k++, e += 0x50u) {
                    uint16_t fl = m_ld16(m, e + 0x44u);
                    if (__builtin_expect(((fl & 8u) != 0u) && ((fl & 0x404u) != 0u), 0)) {
                        any_act = 1u;
                        break;
                    }
                }
            }
            s_t34_a1f70_saw_active = any_act;
            if (any_act == 0u) {
                c->x[0] = 0ull;
                return;
            }
        } else {
            s_t34_a1f70_saw_active = 1u;
        }
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x460ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    m_st32(m, sp32 + 0x158u, m_ld32(m, x20 + 0x230u));
    c->x[0] = sp + 0x3e8ull; // x29 - 0x68
    c->x[1] = m_ld64(m, 0x042e2358u);
    c->x[2] = sp + 0x158ull;
    c->x[3] = 0ull;
    t34_call_hle(c, hle_game_0103fb30, 0x0103fb30ull, 0x014a1fb4ull);
    {
        uint64_t obj = m_ld64(m, sp32 + 0x3e8u);
        if (obj != 0ull) {
            t34_01dc63d0_rtti_check(c, obj, 0x042e2310u, 0x042e2318u,
                                    m_ld64(m, 0x042e2298u) + 0x10ull,
                                    sp32 + 0x3f1u,
                                    0x014a26d8ull, 0x014a2700ull, 0x014a1fe4ull);
        }
    }

    m_st32(m, sp32 + 0x158u, m_ld32(m, x20 + 0x230u));
    c->x[0] = sp + 0x3d8ull; // x29 - 0x78
    c->x[1] = m_ld64(m, 0x042e2360u);
    c->x[2] = sp + 0x158ull;
    c->x[3] = 0ull;
    t34_call_hle(c, hle_game_0103fb30, 0x0103fb30ull, 0x014a200cull);
    {
        uint64_t obj = m_ld64(m, sp32 + 0x3d8u);
        if (obj != 0ull) {
            t34_01dc63d0_rtti_check(c, obj, 0x042e2310u, 0x042e2318u,
                                    m_ld64(m, 0x042e2298u) + 0x10ull,
                                    sp32 + 0x3e1u,
                                    0x014a2710ull, 0x014a2738ull, 0x014a203cull);
        }
    }

    uint32_t both_ok = (m_ld64(m, sp32 + 0x3e8u) != 0ull && m_ld8(m, sp32 + 0x3f0u) != 0u &&
                        m_ld8(m, sp32 + 0x3f1u) != 0u && m_ld64(m, sp32 + 0x3d8u) != 0ull &&
                        m_ld8(m, sp32 + 0x3e0u) != 0u && m_ld8(m, sp32 + 0x3e1u) != 0u)
                           ? 1u
                           : 0u;
    m_st32(m, sp32 + 0x13cu, both_ok);

    for (uint32_t k = 0u; k < 40u; k++) {
        c->x[0] = sp + 0x158ull + ((uint64_t)k << 4);
        t34_call_hle(c, hle_game_0152b260, 0x0152b260ull, 0x014a2094ull + ((uint64_t)k << 4));
    }

    uint32_t x28  = x20 + 0x18e08u;
    uint32_t w27  = 0u;
    if ((int32_t)m_ld32(m, x28) >= 1) {
        uint32_t g_e60 = m_ldp32(m, 0x042d3e60u);
        int32_t  n_pend = 0;
        m_st32(m, sp32 + 0x14u, 0u);
        int32_t  w23 = 0;
        uint32_t x24 = x20 + 0x278u;
        do {
            uint16_t fl = m_ld16(m, x24 + 0x44u);
            if ((fl & 8u) != 0u) {
                if ((fl & 0x400u) != 0u) {
                    c->x[0] = (uint64_t)x20;
                    c->x[1] = (uint64_t)(uint32_t)w23;
                    c->x[2] = 0ull;
                    t34_call(c, 0x014a1a70ull, 0x014a24d8ull);
                    w27 = 1u;
                } else if ((fl & 4u) != 0u) {
                    uint32_t w25 = m_ld32(m, x24 + 0x38u);
                    if (w25 == 0xffffffffu) {
                        if (both_ok != 0u) {
                            // Check both manager handles (kind 0 -> [x29-0x68], kind 1 -> [x29-0x78])
                            for (uint32_t kind = 0u; kind < 2u; kind++) {
                                uint32_t h_off = (kind == 0u) ? 0x3e8u : 0x3d8u;
                                c->x[0]        = (uint64_t)x24;
                                c->x[1]        = (uint64_t)kind;
                                t34_call(c, 0x014d9aa0ull, (kind == 0u) ? 0x014a22b4ull : 0x014a239cull);
                                if ((c->x[0] & 1ull) != 0ull) {
                                    c->x[0] = sp + 0x140ull;
                                    t34_call_hle(c, hle_game_0152b260, 0x0152b260ull,
                                                 (kind == 0u) ? 0x014a22c4ull : 0x014a23a8ull);
                                    c->x[0] = m_ld64(m, sp32 + h_off);
                                    c->x[1] = (uint64_t)m_ld32(m, x24 + 0x34u);
                                    t34_call(c, 0x01492780ull, (kind == 0u) ? 0x014a22d0ull : 0x014a23b4ull);
                                    uint32_t done_fl = (uint32_t)c->x[0];
                                    c->x[0]          = m_ld64(m, sp32 + h_off);
                                    c->x[1]          = (uint64_t)m_ld32(m, x24 + 0x34u);
                                    if ((done_fl & 1u) != 0u) {
                                        t34_call(c, 0x014927a0ull, (kind == 0u) ? 0x014a22e4ull : 0x014a23c8ull);
                                        if ((c->x[0] & 1ull) != 0ull) {
                                            uint32_t d30 = m_ldp32(m, 0x042e23d0u);
                                            m_st16(m, d30, (uint16_t)(m_ld16(m, d30) | 1u));
                                            c->x[0] = (uint64_t)x20;
                                            c->x[1] = (uint64_t)(x24 + 0x10u);
                                            c->x[2] = 0ull;
                                            t34_call(c, 0x014a0dd0ull, (kind == 0u) ? 0x014a2310ull : 0x014a23f4ull);
                                        }
                                        c->x[0] = (uint64_t)x20;
                                        c->x[1] = (uint64_t)(uint32_t)w23;
                                        c->x[2] = 0ull;
                                        t34_call(c, 0x014a1a70ull, (kind == 0u) ? 0x014a2320ull : 0x014a2404ull);
                                        w27 = 1u;
                                    } else {
                                        c->x[2] = sp + 0x140ull;
                                        t34_call(c, 0x014927c0ull, (kind == 0u) ? 0x014a2358ull : 0x014a2410ull);
                                        n_pend = (int32_t)m_ld32(m, sp32 + 0x14u);
                                        if (n_pend <= 0x27 && (c->x[0] & 1ull) != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
                                            uint32_t dst_p = sp32 + 0x158u + ((uint32_t)n_pend << 4);
                                            m_st32(m, dst_p + 8u, m_ld32(m, sp32 + 0x148u));
                                            m_st32(m, dst_p + 0xcu, m_ld32(m, sp32 + 0x14cu));
#else
                                            c->x[0] = sp + 0x158ull + ((uint64_t)(int64_t)n_pend << 4);
                                            c->x[1] = sp + 0x140ull;
                                            t34_call(c, 0x0152b400ull, (kind == 0u) ? 0x014a2378ull : 0x014a2430ull);
#endif
                                            n_pend++;
                                            m_st32(m, sp32 + 0x14u, (uint32_t)n_pend);
                                            w27 = 1u;
                                        }
                                    }
                                    c->x[0] = sp + 0x140ull;
                                    t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull,
                                                 (kind == 0u) ? 0x014a2390ull : 0x014a2448ull);
                                }
                            }
                        }
                    } else {
                        c->x[0] = m_ld64(m, g_e60);
                        c->x[1] = (uint64_t)w25;
                        t34_call(c, 0x014c0bd0ull, 0x014a247cull);
                        if ((c->x[0] & 1ull) == 0ull) {
                            c->x[0] = (uint64_t)x20;
                            c->x[1] = (uint64_t)(uint32_t)w23;
                            c->x[2] = 0ull;
                            t34_call(c, 0x014a1a70ull, 0x014a24d8ull);
                            w27 = 1u;
                        } else {
                            c->x[0] = m_ld64(m, g_e60);
                            c->x[1] = (uint64_t)w25;
                            t34_call(c, 0x014c0c50ull, 0x014a248cull);
                            uint64_t x25_p = c->x[0];
                            if ((m_ld8(m, (uint32_t)x25_p + 0x58u) & 4u) != 0u) {
                                m_st32(m, sp32 + 0x140u, m_ld32(m, x20 + 0x230u));
                                v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)x25_p + 0x44u));
                                c->x[0] = (uint64_t)x24;
                                c->x[1] = sp + 0x140ull;
                                c->x[2] = x25_p;
                                t34_call(c, 0x014da190ull, 0x014a2348ull);
                            } else {
                                c->x[0] = x25_p;
                                c->x[1] = x25_p;
                                c->x[2] = sp + 0x140ull;
                                t34_call(c, 0x014a6f90ull, 0x014a24a4ull);
                                m_st32(m, sp32 + 0x150u, m_ld32(m, x20 + 0x230u));
                                v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)x25_p + 0x44u));
                                c->x[0] = (uint64_t)x24;
                                c->x[1] = sp + 0x150ull;
                                c->x[2] = sp + 0x140ull;
                                t34_call(c, 0x014d9f60ull, 0x014a24c0ull);
                            }
                        }
                    }
                }
            }
            w23++;
            x24 += 0x50u;
        } while (w23 < (int32_t)m_ld32(m, x28));

        int32_t n_flush = (int32_t)m_ld32(m, sp32 + 0x14u);
        for (int32_t k = 0; k < n_flush; k++) {
            uint64_t elem = sp + 0x158ull + ((uint64_t)k << 4);
            c->x[0] = (uint64_t)x20;
            c->x[1] = elem;
            c->x[2] = 0ull;
            c->x[3] = 0ull;
            t34_call(c, 0x014a1200ull, 0x014a2520ull);
            c->x[0] = (uint64_t)x20;
            c->x[1] = elem;
            c->x[2] = 0ull;
            t34_call(c, 0x014a0dd0ull, 0x014a2530ull);
        }
    }

    for (int32_t k = 39; k >= 0; k--) {
        c->x[0] = sp + 0x158ull + ((uint64_t)k << 4);
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x014a2560ull);
    }

    c->x[0] = sp + 0x3d8ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x014a26a0ull);
    c->x[0] = sp + 0x3e8ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x014a26a8ull);

    c->x[0]  = (uint64_t)(w27 & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 68. 0x0149fb00: FieldObjSubMgr::processPendingSpawns (116 insns COLD)
ACNH_HOT void hle_game_0149fb00(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t g_e60    = m_ldp32(m, 0x042d3e60u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t  saw_b2   = 0u;
#endif

    for (uint32_t w20 = 0u; w20 < 0x50u; w20++) {
        c->x[0] = m_ld64(m, g_e60);
        c->x[1] = (uint64_t)w20;
        t34_call_hle(c, hle_game_014c0b70, 0x014c0b70ull, 0x0149fb30ull);
        if ((c->x[0] & 1ull) != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
            saw_b2 = 1u;
#endif
            c->x[0] = (uint64_t)x19;
            c->x[1] = (uint64_t)w20;
            t34_call(c, 0x014a6de0ull, 0x0149fb40ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = m_ld64(m, g_e60);
                c->x[1] = (uint64_t)w20;
                t34_call_hle(c, hle_game_014c0ba0, 0x014c0ba0ull, 0x0149fb50ull);
            }
        }
    }

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_014a2740, 0x014a2740ull, 0x0149fb64ull);

    uint32_t x21 = x19 + 0x18e08u;
    if ((int32_t)m_ld32(m, x21) >= 1) {
        int32_t  w22 = 0;
        uint32_t x20 = x19 + 0x278u;
        do {
            if ((m_ld8(m, x20 + 0x44u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                saw_b2 = 1u;
#endif
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)x20;
                c->x[2] = (uint64_t)(x20 + 0x10u);
                c->x[3] = 1ull;
                t34_call(c, 0x014a72f0ull, 0x0149fba0ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st16(m, x20 + 0x44u, (uint16_t)(m_ld16(m, x20 + 0x44u) & 0xfffdu));
                }
            }
            w22++;
            x20 += 0x50u;
        } while (w22 < (int32_t)m_ld32(m, x21));
    }

    for (uint32_t w20 = 0u; w20 < 0x28u; w20++) {
        c->x[0] = (uint64_t)w20;
        t34_call_hle(c, hle_game_014d8b80, 0x014d8b80ull, 0x0149fbd0ull);
        uint32_t p21 = (uint32_t)c->x[0];
        if ((int32_t)m_ld32(m, p21 + 0x3cu) <= 0x20 && m_ld8(m, p21 + 0x47u) != 1u) {
            c->x[0] = (uint64_t)p21;
            t34_call_hle(c, hle_game_014d8bd0, 0x014d8bd0ull, 0x0149fbf4ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)p21;
                c->x[2] = (uint64_t)w20;
                t34_call(c, 0x014a79e0ull, 0x0149fc08ull);
            }
        }
    }

    uint32_t x20_map = x19 + 0x145f8u;
    uint32_t x22_arr = x19 + 0x18e28u;
    for (uint32_t off = 0u; off < 0xf0u; off += 0x18u) {
        uint32_t x23 = x22_arr + off;
        if (m_ld8(m, x23 + 8u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            saw_b2 = 1u;
#endif
            c->x[0] = (uint64_t)x20_map;
            c->x[1] = (uint64_t)m_ld32(m, x23 + 0u);
            c->x[2] = (uint64_t)m_ld32(m, x23 + 4u);
            c->x[3] = 1ull;
            t34_call_hle(c, hle_game_014ac510, 0x014ac510ull, 0x0149fc50ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = (uint64_t)x19;
                c->x[1] = (uint64_t)(x23 - 8u);
                c->x[2] = 0ull;
                t34_call(c, 0x014a7fc0ull, 0x0149fc64ull);

                c->x[0] = (uint64_t)x20_map;
                c->x[1] = (uint64_t)m_ld32(m, x23 + 0u);
                c->x[2] = (uint64_t)m_ld32(m, x23 + 4u);
                c->x[3] = 1ull;
                t34_call_hle(c, hle_game_014ac510, 0x014ac510ull, 0x0149fc78ull);
                if ((c->x[0] & 1ull) != 0ull) {
                    m_st8(m, x23 + 8u, 0u);
                }
            }
        }
    }

    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    s_t34_fb00_saw_bit2 = saw_b2;
#endif
    if ((m_ld8(m, m_ldp32(m, 0x042e23d0u)) & 9u) != 0u) {
        c->x[0] = (uint64_t)x19;
        t34_tail_call(c, 0x014a28f0ull);
    }
}

// 69. 0x0149fcd0: FieldObjSubMgr::collectPlayerActorIds (87 insns COLD)
ACNH_HOT void hle_game_0149fcd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    m_st32(m, sp32, 1u);
    c->x[0] = sp;
    t34_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x0149fcf8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        uint32_t x20 = x19 + 0x13df8u;
        uint32_t x21 = x19 + 0x18e0cu;
        uint32_t cnt = m_ld32(m, x21);
        if (cnt != 0u) {
            uint64_t i = 0ull;
            do {
                uint32_t dst = (i < 0x18ull) ? (x20 + ((uint32_t)i << 2)) : x20;
                m_st32(m, dst, 0u);
                i++;
            } while (i < (uint64_t)m_ld32(m, x21));
        }
        m_st32(m, x21, 0u);

        c->x[8] = sp + 0x30ull;
        t34_call_hle(c, hle_game_01e669c0, 0x01e669c0ull, 0x0149fd58ull);
        c->x[8] = sp + 0x20ull;
        t34_call_hle(c, hle_game_01e669e0, 0x01e669e0ull, 0x0149fd60ull);

        c->x[0] = sp;
        c->x[1] = sp + 0x30ull;
        t34_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x0149fd6cull);
        m_st8(m, sp32 + 8u, m_ld8(m, sp32 + 0x38u));
        m_st32(m, sp32 + 4u, m_ld32(m, sp32 + 0x34u));

        int hit_cap = 0;
        c->x[0]     = sp;
        c->x[1]     = sp + 0x20ull;
        t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x0149fd88ull);
        while ((c->x[0] & 1ull) != 0ull) {
            if (m_ld32(m, x21) == 0x18u) {
                hit_cap = 1;
                break;
            }
            c->x[0] = sp;
#ifndef GAME_HOT_HLE_STANDALONE
            t34_call_hle(c, hle_game_01e6f120, 0x01e6f120ull, 0x0149fdacull);
#else
            t34_call(c, 0x01e666f0ull, 0x0149fdacull);
#endif
            uint32_t aid = (uint32_t)c->x[0];
            int32_t  idx = (int32_t)m_ld32(m, x21);
            uint32_t dst = ((uint32_t)idx < 0x18u) ? (uint32_t)((int64_t)x20 + ((int64_t)idx << 2)) : x20;
            m_st32(m, dst, aid);
            idx = (int32_t)m_ld32(m, x21);
            dst = ((uint32_t)idx < 0x18u) ? (uint32_t)((int64_t)x20 + ((int64_t)idx << 2)) : x20;
            if (m_ld32(m, dst) != 0u) {
                m_st32(m, x21, (uint32_t)(idx + 1));
            }
            c->x[0] = sp;
            t34_call_hle(c, hle_game_01e66810, 0x01e66810ull, 0x0149fde8ull);
            c->x[0] = sp;
            c->x[1] = sp + 0x20ull;
            t34_call_hle(c, hle_game_01e66950, 0x01e66950ull, 0x0149fdf4ull);
        }

        if (!hit_cap) {
            m_st64(m, sp32 + 0u, 0x04060b08ull);
            m_st64(m, sp32 + 8u, (uint64_t)x19);
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d3e18u));
            c->x[1] = sp;
            t34_call_hle(c, hle_game_01ca4370, 0x01ca4370ull, 0x0149fe18ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 70. 0x0149fe30: FieldObjSubMgr::tickAllEntries (76 insns COLD)
ACNH_HOT void hle_game_0149fe30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    m_st32(m, sp32 + 0x18u, m_ld32(m, x19 + 0x230u));
    c->x[0] = sp;
    c->x[1] = m_ld64(m, 0x042e2358u);
    c->x[2] = sp + 0x18ull;
    c->x[3] = 0ull;
    t34_call_hle(c, hle_game_0103fb30, 0x0103fb30ull, 0x0149fe68ull);

    uint64_t obj = m_ld64(m, sp32);
    if (obj != 0ull) {
        t34_01dc63d0_rtti_check(c, obj, 0x042e2310u, 0x042e2318u,
                                m_ld64(m, 0x042e2298u) + 0x10ull,
                                sp32 + 9u,
                                0x0149ff28ull, 0x0149ff58ull, 0x0149fe94ull);
    }

    if (m_ld8(m, sp32 + 9u) != 0u && m_ld64(m, sp32) != 0ull && m_ld8(m, sp32 + 8u) != 0u) {
        uint32_t x20 = x19 + 0x18e08u;
        int32_t  n   = (int32_t)m_ld32(m, x20);
#ifndef GAME_HOT_HLE_STANDALONE
        uint8_t saw_active = 0u;
#endif
        if (n >= 1) {
            int32_t  w21  = 0;
            uint32_t elem = x19 + 0x278u;
#ifndef GAME_HOT_HLE_STANDALONE
            // Wave Q8 + Wave Q13: Inline 0x014d9d40 + 0x014da640 with 1-word inactive-entry fast-path
            // (0 writes and 0 calls when bit 8 of [+0x44] and u16 [+0x46] are both 0) and track saw_active.
            do {
                uint32_t fl44_46 = m_ld32(m, elem + 0x44u);
                if (__builtin_expect((fl44_46 & 0xffff0100u) != 0u, 0)) {
                    saw_active = 1u;
                    uint16_t f44 = (uint16_t)(fl44_46 & 0xfeffu);
                    uint16_t t46 = (uint16_t)(fl44_46 >> 16);
                    if (t46 != 0u) {
                        t46--;
                        if (t46 == 0u) {
                            f44 |= 0x0200u;
                        }
                    }
                    m_st32(m, elem + 0x44u, (uint32_t)f44 | ((uint32_t)t46 << 16));
                }
                w21++;
                elem += 0x50u;
            } while (w21 < n);
#else
            do {
                c->x[0] = (uint64_t)elem;
                t34_call_hle(c, hle_game_014d9d40, 0x014d9d40ull, 0x0149fedcull);
                c->x[0] = (uint64_t)elem;
                t34_call_hle(c, hle_game_014da640, 0x014da640ull, 0x0149fee4ull);
                w21++;
                elem += 0x50u;
            } while (w21 < (int32_t)m_ld32(m, x20));
#endif
        }
#ifndef GAME_HOT_HLE_STANDALONE
        s_t34_fe30_saw_active = saw_active;
#endif
    }

    c->x[0] = sp;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0149ff00ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 71. 0x0149ff60: FieldObjSubMgr::flushPendingGridOps (126 insns COLD)
ACNH_HOT void hle_game_0149ff60(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    memset(m + sp32 + 0x28u, 0, 0x78u);
    c->x[0] = sp + 0x28ull;
    t34_call_hle(c, hle_game_01494d70, 0x01494d70ull, 0x0149ff98ull);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q16: Only mark s_t34_ff60_saw_active = 1 if an unused anim slot is ACTUALLY released
    // (or handles failed to lock), NOT merely because swaying trees hold active slots! Fixes Q14
    // false invalidation of BOTH FieldObjSubMgr P3 hysteresis AND FieldObjMgr P1 128B bitset cache!
    uint8_t ff60_released = 0u;
#endif

    if ((c->x[0] & 1ull) != 0ull &&
        m_ld32(m, m_ldp32(m, 0x042e2358u)) != 0u &&
        m_ld32(m, m_ldp32(m, 0x042e2360u)) != 0u) {
        m_st32(m, sp32 + 0x08u, m_ld32(m, x19 + 0x230u));
        c->x[0] = sp + 0x18ull;
        c->x[1] = m_ld64(m, 0x042e2358u);
        c->x[2] = sp + 0x08ull;
        c->x[3] = 0ull;
        t34_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x0149ffdcull);
        {
            uint64_t obj = m_ld64(m, sp32 + 0x18u);
            if (obj != 0ull) {
                t34_01dc63d0_rtti_check(c, obj, 0x042e2310u, 0x042e2318u,
                                        m_ld64(m, 0x042e2298u) + 0x10ull,
                                        sp32 + 0x22u,
                                        0x014a00e8ull, 0x014a0118ull, 0x014a0008ull);
            }
        }

        m_st32(m, sp32 + 0xa8u, m_ld32(m, x19 + 0x230u)); // x29 - 8
        c->x[0] = sp + 0x08ull;
        c->x[1] = m_ld64(m, 0x042e2360u);
        c->x[2] = sp + 0xa8ull;
        c->x[3] = 0ull;
        t34_call_hle(c, hle_game_0103fef0, 0x0103fef0ull, 0x014a0030ull);
        {
            uint64_t obj = m_ld64(m, sp32 + 0x08u);
            if (obj != 0ull) {
                t34_01dc63d0_rtti_check(c, obj, 0x042e2310u, 0x042e2318u,
                                        m_ld64(m, 0x042e2298u) + 0x10ull,
                                        sp32 + 0x12u,
                                        0x014a012cull, 0x014a0154ull, 0x014a0060ull);
            }
        }

        uint64_t h1 = m_ld64(m, sp32 + 0x18u);
        uint64_t h2 = m_ld64(m, sp32 + 0x08u);
        if (h1 != 0ull && m_ld8(m, sp32 + 0x20u) != 0u && m_ld8(m, sp32 + 0x22u) != 0u &&
            h2 != 0ull && m_ld8(m, sp32 + 0x10u) != 0u && m_ld8(m, sp32 + 0x12u) != 0u) {
            c->x[0] = h1;
            c->x[1] = sp + 0x28ull;
            t34_call_hle(c, hle_game_01494760, 0x01494760ull, 0x014a00a0ull);
            c->x[0] = m_ld64(m, sp32 + 0x08u);
            c->x[1] = sp + 0x28ull;
            t34_call_hle(c, hle_game_01494760, 0x01494760ull, 0x014a00acull);
#ifndef GAME_HOT_HLE_STANDALONE
            uint64_t mask_or = 0ull;
            const uint8_t *mp = m + sp32 + 0x28u;
            for (uint32_t q = 0u; q < 15u; q++) {
                mask_or |= *(const acnh_u64u *)(mp + (q << 3));
            }
            if (__builtin_expect(mask_or != 0ull, 0)) {
                ff60_released = 1u;
                c->x[0] = sp + 0x28ull;
                t34_call_hle(c, hle_game_014947c0, 0x014947c0ull, 0x014a00b4ull);
            }
#else
            c->x[0] = sp + 0x28ull;
            t34_call_hle(c, hle_game_014947c0, 0x014947c0ull, 0x014a00b4ull);
#endif
        }
#ifndef GAME_HOT_HLE_STANDALONE
        else {
            ff60_released = 1u;
        }
#endif

#ifdef GAME_HOT_HLE_STANDALONE
        // 0x01040040 is a verified 1-insn pure `ret` (0xd65f03c0)
        c->x[0] = sp + 0x08ull;
        t34_call(c, 0x01040040ull, 0x014a00bcull);
        c->x[0] = sp + 0x18ull;
        t34_call(c, 0x01040040ull, 0x014a00c4ull);
#endif
    }
#ifndef GAME_HOT_HLE_STANDALONE
    s_t34_ff60_saw_active = ff60_released;
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave I A2 — PlayerSub P1 (0x01dbb050) Hot Callees Pack (22 PCs)
// ============================================================================

// 72. 0x017d1e80 (31i): HumanModelComp::preCalcP1
ACNH_HOT void hle_game_017d1e80(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w20      = m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x248u);
    uint64_t bit1     = (uint64_t)((w20 >> 1) & 1u);

    uint64_t p0 = m_ld64(m, x19 + 0xbb0u);
    if (p0 != 0ull) {
        c->x[0] = p0;
        c->x[1] = bit1;
        t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x017d1ea8ull);
    }
    uint64_t p1 = m_ld64(m, x19 + 0xbb8u);
    if (p1 != 0ull) {
        c->x[0] = p1;
        c->x[1] = bit1;
        t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x017d1eb8ull);
    }
    uint64_t p2 = m_ld64(m, x19 + 0xbc0u);
    if (p2 != 0ull) {
        c->x[0] = p2;
        c->x[1] = bit1;
        t34_call_hle(c, hle_game_017f4180, 0x017f4180ull, 0x017d1ec8ull);
    }

    uint64_t vfn = m_ld64(m, m_ldp32(m, x19) + 0x4b8u);
    v_set_u32_zero_hi(c, 0u, m_ld32(m, x19 + 0xd30u));
    c->x[0] = (uint64_t)x19;
    t34_call(c, vfn, 0x017d1edcull);

    c->x[0] = (uint64_t)(x19 + 0xa00u);
    c->x[1] = 0ull;
    t34_call_hle(c, hle_game_017f2f00, 0x017f2f00ull, 0x017d1ee8ull);

    c->x[0]  = (uint64_t)x19;
    c->x[1]  = 1ull;
    c->x[30] = saved_lr;
    t34_tail_hle(c, hle_game_017d1f10, 0x017d1f10ull);
}

// 73. 0x01032310 (4i): Component::isOwnerFlagBit7
ACNH_HOT void hle_game_01032310(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t owner   = m_ldp32(m, (uint32_t)c->x[0] + 0x48u);
    c->x[0]          = (uint64_t)((m_ld32(m, owner + 0x248u) >> 7) & 1u);
}

// 74. 0x0103fcc0 (1i): ActorRef::dtorNop
ACNH_HOT void hle_game_0103fcc0(Cpu *c) {
    (void)c;
}

// 75. 0x01034f20 (1i): ActorSpawnArg::dtorNop
ACNH_HOT void hle_game_01034f20(Cpu *c) {
    (void)c;
}

// 76. 0x01150650 (2i): MotionKind::get
ACNH_HOT void hle_game_01150650(Cpu *c) {
    c->x[0] = (uint64_t)m_ld8(c->mem, (uint32_t)c->x[0]);
}

// 77. 0x01f589e0 (9i): ItemParam::copyAssign (8 bytes)
ACNH_HOT void hle_game_01f589e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    m_st16(m, dst + 0u, m_ld16(m, src + 0u));
    m_st8 (m, dst + 2u, m_ld8 (m, src + 2u));
    m_st8 (m, dst + 3u, m_ld8 (m, src + 3u));
    m_st32(m, dst + 4u, m_ld32(m, src + 4u));
}

// 78. 0x01f589b0 (9i): ItemParam::copyCtor (8 bytes)
ACNH_HOT void hle_game_01f589b0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    m_st16(m, dst + 0u, m_ld16(m, src + 0u));
    m_st8 (m, dst + 2u, m_ld8 (m, src + 2u));
    m_st8 (m, dst + 3u, m_ld8 (m, src + 3u));
    m_st32(m, dst + 4u, m_ld32(m, src + 4u));
}

// 79. 0x01a9d000 (19i): ItemInfo::getToolKind
ACNH_HOT void hle_game_01a9d000(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p10     = m_ld64(m, (uint32_t)c->x[0] + 0x10u);
    if (p10 == 0ull) {
        c->x[0] = 0x1eull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]           = p10;
    t34_call_hle(c, hle_game_02665ea0, 0x02665ea0ull, 0x01a9d014ull);
    uint32_t idx = (uint32_t)c->x[0];
    c->x[30]     = saved_lr;

    uint32_t tbl_hdr = m_ldp32(m, 0x042f0a98u);
    if (idx >= m_ld32(m, tbl_hdr)) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t arr = m_ldp32(m, tbl_hdr + 8u);
    uint32_t val = (uint32_t)m_ld16(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 1)));
    c->x[0]      = (val <= 0x6bu) ? (uint64_t)val : 0ull;
}

// 80. 0x01a9f670 (19i): ItemInfo::getCategory
ACNH_HOT void hle_game_01a9f670(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t p10     = m_ld64(m, (uint32_t)c->x[0] + 0x10u);
    if (p10 == 0ull) {
        c->x[0] = 0x71ull;
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]           = p10;
    t34_call_hle(c, hle_game_02665ea0, 0x02665ea0ull, 0x01a9f684ull);
    uint32_t idx = (uint32_t)c->x[0];
    c->x[30]     = saved_lr;

    uint32_t tbl_hdr = m_ldp32(m, 0x042f0a60u);
    if (idx >= m_ld32(m, tbl_hdr)) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t arr = m_ldp32(m, tbl_hdr + 8u);
    uint32_t val = (uint32_t)m_ld16(m, (uint32_t)((int64_t)arr + ((int64_t)(int32_t)idx << 1)));
    c->x[0]      = (val <= 0x77u) ? (uint64_t)val : 0ull;
}

// 81. 0x017d1e60 (5i): HumanModelComp::isAnimPlayingThunk
ACNH_HOT void hle_game_017d1e60(Cpu *c) {
    c->x[2] = (uint64_t)(uint32_t)c->x[2];
    t34_tail_hle(c, hle_game_01046c90, 0x01046c90ull);
}

// 82. 0x01031710 (11i): ClothComp::setPauseFlag
ACNH_HOT void hle_game_01031710(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t obj  = m_ld64(m, self + 0x288u);
    if (obj == 0ull) return;
    uint32_t w1 = (uint32_t)c->x[1] & 1u;
    m_st8(m, self + 0x33au, (uint8_t)w1);
    c->x[0] = obj;
    c->x[1] = (w1 != 0u) ? 0ull : (uint64_t)m_ld8(m, self + 0x339u);
    t34_tail_call(c, 0x02f5dce0ull);
}

// 83. 0x010316f0 (8i): ClothComp::isActive
ACNH_HOT void hle_game_010316f0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    if (m_ld8(m, self + 0x33au) != 0u) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (m_ld8(m, self + 0x339u) != 0u) ? 1ull : 0ull;
}

// 84. 0x01db6da0 (53i): PlayerSub::getPlayerIdPtr
ACNH_HOT void hle_game_01db6da0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = x20 + 0xabfbu;

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01db6dc4ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = (uint64_t)x19;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = (uint64_t)(x20 + 0x4940u);
    c->x[8] = sp + 8ull;
    t34_call(c, 0x01dc4a30ull, 0x01db6dd8ull);

    c->x[0] = sp + 8ull;
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01db6de0ull);
    uint8_t b = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, sp32 + 8u) : 0xffu;
    m_st8(m, x19, b);

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01db6df8ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0]  = (uint64_t)x19;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    if (__builtin_expect((t34_ldarb(m, 0x045bdd90u) & 1u) == 0u, 0)) {
        c->x[0] = 0x045bdd90ull;
        t34_call(c, 0x0320e3e0ull, 0x01db6e54ull);
        if ((uint32_t)c->x[0] != 0u) {
            c->x[0] = 0x045bdd30ull;
            t34_call_hle(c, hle_game_01da3fb0, 0x01da3fb0ull, 0x01db6e68ull);
            c->x[0] = 0x045bdd90ull;
            t34_call(c, 0x0320e3f0ull, 0x01db6e70ull);
        }
    }

    c->x[8] = sp;
    t34_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01db6e14ull);
    c->x[0] = sp;
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01db6e1cull);
    uint8_t b2 = ((c->x[0] & 1ull) != 0ull) ? m_ld8(m, sp32) : 0xffu;
    m_st8(m, 0x045bdd30u, b2);

    c->x[0]  = 0x045bdd30ull;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 85. 0x01dbcd60 (43i): PlayerSub::getOverrideItem
ACNH_HOT void hle_game_01dbcd60(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint32_t self = (uint32_t)c->x[0];
    uint64_t x19  = c->x[8];

    if (m_ld8(m, self + 0xabf5u) != 0u ||
        m_ld8(m, m_ldp32(m, self + 0x49a8u)) != m_ld8(m, m_ldp32(m, 0x042d0660u))) {
        c->x[0]  = x19;
        c->x[1]  = m_ld64(m, 0x042d25e0u);
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        t34_tail_hle(c, hle_game_01f589b0, 0x01f589b0ull);
        return;
    }

    c->x[0] = (uint64_t)self;
    t34_call_hle(c, hle_game_01db6da0, 0x01db6da0ull, 0x01dbcd9cull);
    c->x[1] = c->x[0];
    c->x[0] = sp + 8ull;
    t34_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01dbcda8ull);

    c->x[0] = sp + 8ull;
    t34_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01dbcdb0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = sp + 8ull;
        t34_call(c, 0x01e7b8e0ull, 0x01dbcdbcull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x19;
            c->x[1] = 0x2244ull;
            t34_call(c, 0x01f588a0ull, 0x01dbcdccull);
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0] = x19;
    c->x[1] = m_ld64(m, 0x042d25e0u);
    t34_call_hle(c, hle_game_01f589b0, 0x01f589b0ull, 0x01dbce00ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 86. 0x01e76d70 (39i): PlayerEventFlag::isFlag2Set
ACNH_HOT void hle_game_01e76d70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x8       = m_ld64(m, m_ldp32(m, 0x042d3e00u));
    uint32_t x19;
    if (x8 != 0ull) {
        x19 = (uint32_t)x8 + 0x1fcu;
    } else {
        x19 = 0x045cc9f0u;
        if (__builtin_expect((t34_ldarb(m, 0x045cca30u) & 1u) == 0u, 0)) {
            c->x[0] = 0x045cca30ull;
            t34_call(c, 0x0320e3e0ull, 0x01e76df8ull);
            if ((uint32_t)c->x[0] != 0u) {
                m_st32(m, 0x045cc9f0u, 0u);
                c->x[0] = 0x045cca30ull;
                t34_call(c, 0x0320e3f0ull, 0x01e76e08ull);
            }
        }
    }
    c->x[0]  = (uint64_t)((m_ld32(m, x19) >> 2) & 1u);
    c->x[30] = saved_lr;
}

// 87. 0x01f4a810 (48i): PlayerSave::getEventFlagByName
ACNH_HOT void hle_game_01f4a810(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19 = c->x[1];
    uint64_t src = c->x[0];

    c->x[0] = sp + 0x28ull; // x29 - 0x18
    c->x[1] = src;
    t34_call_hle(c, hle_game_01da3fc0, 0x01da3fc0ull, 0x01f4a834ull);

    c->x[0] = sp + 0x28ull;
    t34_call(c, 0x01ef62e0ull, 0x01f4a83cull);
    uint64_t save = c->x[0];
    if (save == 0ull) {
        c->x[0] = x19;
        t34_call(c, 0x01f4a5f0ull, 0x01f4a8a4ull);
        c->x[0]  = (uint64_t)(uint32_t)c->x[0];
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 8ull;
    c->x[1] = save + 0x16998ull;
    c->x[2] = 1ull;
    t34_call(c, 0x01ee9350ull, 0x01f4a858ull);

    m_st64(m, sp32 + 8u, m_ld64(m, 0x042d5008u) + 0x10ull);
    uint32_t p10 = m_ldp32(m, sp32 + 0x10u);
    uint64_t x20 = m_ld64(m, p10 + 8u);
    uint64_t x21 = m_ld64(m, p10 + 0x10u);

    c->x[0] = x19;
    t34_call(c, 0x01f4c1d0ull, 0x01f4a878ull);
    uint32_t w19_res = 0u;
    if (c->x[0] != 0ull) {
        uint32_t base = (uint32_t)(x21 + x20);
        t34_call(c, 0x01f4a080ull, 0x01f4a884ull);
        uint32_t idx = (uint32_t)c->x[0] & 0xffffu;
        uint32_t off = (idx < 0x800u) ? idx : 0u;
        w19_res      = (uint32_t)m_ld16(m, base + (off << 1));
    }

    c->x[0] = sp + 8ull;
    t34_call(c, 0x01ee93d0ull, 0x01f4a8b8ull);

    c->x[0]  = (uint64_t)w19_res;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 88. 0x01062e50 (13i): ActorMgr::findByHandle
ACNH_HOT void hle_game_01062e50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t handle  = (uint32_t)c->x[1];
    if (handle == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t amgr = (uint32_t)c->x[0];
    uint32_t tbl  = m_ldp32(m, amgr + 8u);
    uint64_t cand = m_ld64(m, tbl + (((handle >> 20) & 0xfffu) << 3));
    if (cand == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t c32 = (uint32_t)cand;
    if (((uint32_t)c->x[2] & 1u) == 0u && ((m_ld32(m, c32 + 0x248u) >> 1) & 1u) != 0u) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (m_ld32(m, c32 + 0x230u) == handle) ? cand : 0ull;
}

// 89. 0x0103fa40 (59i): ActorRef::acquire
ACNH_HOT void hle_game_0103fa40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t h_va     = (uint32_t)c->x[1];
    uint32_t w2       = (uint32_t)c->x[2] & 1u;

    m_st64(m, x19 + 0u,   0ull);
    m_st16(m, x19 + 8u,   0x0100u);
    m_st8 (m, x19 + 0xau, 0u);
    m_st8 (m, x19 + 0xbu, (uint8_t)w2);

    uint32_t x20 = m_ldp32(m, 0x042d0de0u);
    uint64_t mgr = m_ld64(m, x20);
    if (mgr == 0ull) {
        m_st8(m, x19 + 9u, 0u);
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = m_ld64(m, (uint32_t)mgr + 0x1c0u);
    c->x[1] = (uint64_t)m_ld32(m, h_va);
    c->x[2] = (uint64_t)w2;
    t34_call_hle(c, hle_game_01062e50, 0x01062e50ull, 0x0103fa84ull);
    m_st64(m, x19 + 0u, c->x[0]);

    uint32_t mgr2 = m_ldp32(m, x20);
    uint32_t st   = m_ld32(m, mgr2 + 0x270u);
    uint32_t ok   = 0u;
    if (st == 1u || st == 0xffffffffu) {
        uint32_t tid = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d1f90u)) + 0x68u);
        uint64_t thr = t34_get_tls_value(c, tid, 0x0103fab0ull);
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)thr) + 0x60u);
        uint32_t mgr3 = m_ldp32(m, x20);
        c->x[0] = thr;
        t34_call(c, vfn, 0x0103fac0ull);
        int32_t prio = (int32_t)(uint32_t)c->x[0];
        if (prio < 0x11) {
            ok = 1u;
        } else {
            uint32_t m5d0 = m_ld32(m, mgr3 + 0x5d0u);
            if (m5d0 <= 4u && (((1u << m5d0) & 0x1au) != 0u)) {
                ok = 1u;
            }
        }
    }
    if (ok == 0u) {
        m_st8(m, x19 + 9u, 0u);
    }

    uint64_t actor = m_ld64(m, x19 + 0u);
    if (actor != 0ull) {
        uint32_t a32 = (uint32_t)actor;
        m_st8(m, x19 + 8u,   (m_ld32(m, a32 + 0x150u) == 1u) ? 1u : 0u);
        m_st8(m, x19 + 0xau, (uint8_t)((m_ld32(m, a32 + 0x248u) >> 4) & 1u));
    }
    c->x[30] = saved_lr;
}

// 90. 0x01034ad0 (62i): ActorSpawnArg::ctor
ACNH_HOT void hle_game_01034ad0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t x21      = x19 + 0x30u;

    uint32_t zvec     = m_ldp32(m, 0x042d06b0u);
    uint64_t vt_buf   = m_ld64(m, 0x042d0670u) + 0x10ull;

    m_st64(m, x19 + 0x00u, 0xffffffff00000000ull);
    m_st64(m, x19 + 0x08u, m_ld64(m, zvec + 0u));
    m_st32(m, x19 + 0x10u, m_ld32(m, zvec + 8u));
    m_st64(m, x19 + 0x14u, 0x000000003f800000ull);
    m_st64(m, x21 + 0x00u, vt_buf);
    m_st64(m, x21 + 0x08u, (uint64_t)(x21 + 0x14u));
    m_st32(m, x21 + 0x10u, 0x80u);

    c->x[0] = (uint64_t)x21;
    t34_call_hle(c, hle_game_02990780, 0x02990780ull, 0x01034b38ull);

    uint64_t x20 = m_ld64(m, x21 + 8u);
    m_st64(m, x21 + 0u, m_ld64(m, 0x042d1690u) + 0x10ull);

    if (x20 != 0x039d4e28ull) {
        uint8_t w22   = m_ld8(m, m_ldp32(m, 0x042d0660u));
        int32_t w8    = (int32_t)m_ld32(m, x19 + 0x40u);
        int64_t nbyte = (w8 > 0) ? 0ll : (int64_t)(int32_t)(w8 - 1);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = x20;
        c->x[1] = 0ull;
        c->x[2] = (uint64_t)nbyte;
        t34_call(c, 0x0320e440ull, 0x01034b8cull);
#else
        if (__builtin_expect(nbyte != 0ll, 0)) {
            c->x[0] = x20;
            c->x[1] = 0ull;
            c->x[2] = (uint64_t)nbyte;
            t34_call(c, 0x0320e440ull, 0x01034b8cull);
        }
#endif
        m_st8(m, (uint32_t)(x20 + (uint64_t)nbyte), w22);
    }

    m_st64(m, x19 + 0xd0u, 0ull);
    m_st32(m, x19 + 0xc8u, 4u);
    m_st64(m, x19 + 0x24u, 0ull);
    m_st64(m, x19 + 0x1cu, 0ull);
    m_st64(m, x19 + 0x30u, m_ld64(m, 0x042d1698u) + 0x10ull);
    m_st16(m, x19 + 0xccu, 0u);

    c->x[30] = saved_lr;
}

// 91. 0x01dbcfd0 (69i): PlayerSub::updateGroundProbe
ACNH_HOT void hle_game_01dbcfd0(Cpu *c) {
    if ((c->x[1] & 1ull) != 0ull) return;
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t x19 = (uint32_t)c->x[0];
    uint32_t a4  = m_ld32(m, x19 + 0xa4u);

    if (m_ld8(m, x19 + 0x3cu) == 0u) {
        m_st8(m, x19 + 0x3cu, 1u);
    }
    m_st32(m, x19 + 0x90u, m_ld32(m, x19 + 0x9cu));
    m_st8 (m, x19 + 0x94u, m_ld8 (m, x19 + 0xa0u));
    m_st64(m, sp32,        0ull);

    c->x[0] = (uint64_t)x19;
    c->x[1] = (uint64_t)(x19 + 0x9cu);
    c->x[2] = (uint64_t)(x19 + 0xa8u);
    c->x[3] = (a4 != 0u) ? 1ull : 0ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    c->x[6] = 0ull;
    c->x[7] = 0ull;
    t34_call(c, 0x01dc20c0ull, (a4 != 0u) ? 0x01dbd038ull : 0x01dbd0b4ull);
    uint32_t r = (uint32_t)c->x[0];

    uint8_t w8, w9;
    if (a4 != 0u) {
        uint32_t d = r - 1u;
        if (d > 2u) {
            w8 = 0u;
            w9 = 0u;
        } else {
            w8 = (uint8_t)((0x101u >> (d << 3)) & 0xffu);
            w9 = 1u;
        }
    } else {
        uint32_t d = r - 1u;
        w8 = (d < 2u) ? 1u : 0u;
        w9 = w8;
    }
    m_st8(m, x19 + 0x180u, w8);
    m_st8(m, x19 + 0x181u, w9);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 92. 0x01db8cd0 (67i): PlayerSub::isEquipFlags45
ACNH_HOT void hle_game_01db8cd0(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q8: Lock-free per-core 1-slot pure memo cache on 8-byte ItemParam value.
    // 0x01f58d00 + 0x01a9c290 + 0x01a9e540 read immutable ROM item metadata only.
    typedef struct {
        uint64_t item;
        uint8_t  valid;
        uint8_t  res;
    } T34Equip45Memo;
    static T34Equip45Memo s_t34_eq45_memo[4];
    uint64_t       x19_in = c->x[0];
    uint64_t       item_v = m_ld64(c->mem, (uint32_t)x19_in);
    T34Equip45Memo *me    = &s_t34_eq45_memo[t34_core_idx()];
    if (__builtin_expect(me->valid != 0u && me->item == item_v, 1)) {
        c->x[0] = (uint64_t)me->res;
        return;
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01db8ce8ull);
    if ((c->x[0] & 1ull) == 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        me->item  = item_v;
        me->res   = 0u;
        me->valid = 1u;
#endif
        c->x[0]  = 0ull;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 8ull;
    c->x[1] = x19;
    t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01db8cf8ull);

    c->x[0] = sp + 8ull;
    t34_call(c, 0x01a9e540ull, 0x01db8d00ull);
    uint32_t mask = (uint32_t)c->x[0] & 0xffffu;
    uint8_t  res  = ((mask & 0x30u) == 0x30u) ? 1u : 0u;
#ifndef GAME_HOT_HLE_STANDALONE
    me->item  = item_v;
    me->res   = res;
    me->valid = 1u;
#endif
    c->x[0]       = (uint64_t)res;
    c->sp         = saved_sp;
    c->x[30]      = saved_lr;
}

// 93. 0x0105ce40 (71i): PlayerSub::updateSubState (4-case switch)
ACNH_HOT void hle_game_0105ce40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t st       = m_ld32(m, x19);
    if (st > 3u) return;

    uint64_t saved_lr = c->x[30];
    switch (st) {
    case 0u:
        if (m_ld8(m, x19 + 0xa8u) == 0u) break;
        c->x[0] = m_ld64(m, x19 + 0x30u);
        c->x[1] = (uint64_t)(x19 + 0x28u);
        t34_call(c, 0x010b6260ull, 0x0105ce8cull);
        m_st32(m, x19, 1u);
        c->x[0] = (uint64_t)(x19 + 0x28u);
        c->x[1] = m_ld64(m, 0x042d2598u);
        t34_call(c, 0x010b6260ull, 0x0105cea4ull);
        m_st8(m, x19 + 0xa8u, 0u);
        m_st8(m, x19 + 0xaau, 0u);
        break;
    case 1u: {
        c->x[0] = m_ld64(m, x19 + 0x30u);
        t34_call(c, 0x010b6270ull, 0x0105cec0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = m_ld64(m, m_ldp32(m, 0x042d25a0u));
            c->x[1] = m_ld64(m, x19 + 0x30u);
            t34_call(c, 0x010b7720ull, 0x0105ced8ull);
            if ((c->x[0] & 1ull) != 0ull) break;
            uint32_t x8 = m_ldp32(m, m_ldp32(m, 0x042d0780u));
            uint64_t x0 = m_ld64(m, x8 + 0x100u);
            if (x0 != 0ull) {
                uint64_t x2 = m_ld64(m, x19 + 0x30u);
                c->x[0]     = x0;
                c->x[1]     = x2 + 8ull;
                c->x[2]     = x2;
                c->x[3]     = 0ull;
                if (m_ld8(m, x19 + 0xa9u) != 0u) {
                    t34_call(c, 0x0168ff10ull, 0x0105cf08ull);
                } else {
                    t34_call(c, 0x0168fc10ull, 0x0105cf48ull);
                }
            }
        }
        m_st32(m, x19, 2u);
        break;
    }
    case 2u:
        c->x[0]  = (uint64_t)x19;
        c->x[30] = saved_lr;
        t34_tail_call(c, 0x0105cf60ull);
        return;
    case 3u: {
        c->x[0] = m_ld64(m, x19 + 0x30u) + 8ull;
        t34_call(c, 0x0168bda0ull, 0x0105cf28ull);
        if ((c->x[0] & 1ull) != 0ull) break;
        c->x[0] = m_ld64(m, x19 + 0x30u);
        t34_call(c, 0x010b5f20ull, 0x0105cf34ull);
        m_st32(m, x19, 0u);
        break;
    }
    }
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave J2-A — Phase-0 Model/HumanModel/PlayerItemEquip Pack (3 PCs)
//   94. 0x01043de0: ModelComponent::calcPhase0           ( 19 insns)
//   95. 0x017d0b00: HumanModelComponent::calcPhase0      ( 55 insns)
//   96. 0x01c647b0: PlayerItemEquip::calcPhase0          (142 insns)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
// Wave M M5 + Wave Q4 (R5): Per-core 512-entry P0 ModelComponent scene-bind cache (zero locks!).
// Tracks (x19, x20, vis_lod_flags [x19+0x8f8], scene_va, scene_lmap [scene+0x4b40], scene_u510, unit_cnt).
// Verified on ACNH v1.0.0 0x02ab6310 (gsys::Model::setScene) + 0x02aeec10 (ModelScene::addModel):
// when [x20+0x70] == target_scene, ([x20+0x280] & 1) == 0, and (vis_8f8, lmap_4b40, u510, unit_cnt) match,
// 0x02ab6310 is 100% idempotent even for moving/animated actors -> skip contended target_scene+0x5710 CS lock!
typedef struct {
    uint32_t heap_epoch;
    uint32_t mc_va;
    uint32_t mdl_va;
    uint32_t vis_8f8;
    uint32_t scene_va;
    uint32_t lmap_4b40;
    uint32_t u510;
    uint32_t unit_cnt;
} T34P0BindCacheEnt;

static T34P0BindCacheEnt s_t34_p0_bind_cache[4][512];

// Wave Q6: Lightweight per-core [3][256] direct-mapped cache for confirmed immobile Tier-1
// static models in ModelComponent::calcPhase0 (0x01043de0). When mc_va was confirmed Tier-1
// static (acnh_perf_last_msync_was_t1_static) AND model+0x238..0x267 (48B 3x4 matrix),
// xf pos/scale/rot, model scale_sec, mc_flags, and idle anim/cb invariants are bit-identical,
// returns immediately WITHOUT entering hle_game_01044c70 / hle_perf_model_sync_transform /
// perf_bucket_lock! Invalidates O(1) on scene epoch / cam-cut / warmup reset.
typedef struct {
    uint32_t heap_epoch;
    uint32_t mc_va;
    uint32_t mdl_va;
    uint32_t xf_va;
    uint32_t scene_va;
    uint32_t vis_8f8;
    uint32_t epoch;
    uint32_t last_frame;
    uint32_t mtx[12];      // 48B 3x4 world matrix at model+0x238..0x267
    uint32_t rot[6];       // 24B primary+secondary Euler at xf+0x2b0..0x2c7
    uint32_t scale_sec[3]; // 12B secondary scale at model+0x274..0x27f
    uint8_t  pure_kind;    // 1 = pure TRS xf, 2 = unattached identity xf
    uint8_t  streak;       // Periodic full re-verification every 15 frames (2 Hz safety net)
    uint16_t _pad;
} T34T1StaticCacheEnt;

static T34T1StaticCacheEnt s_t34_t1_static_cache[3][256];
static uint32_t            s_t34_t1_epoch[3] = { 1u, 1u, 1u };

static inline int t34_xf_pure_kind(const uint8_t *m, uint32_t xf32) {
    uint64_t xf_vtbl = m_ld64(m, xf32);
    if (!t34_va_ok(xf_vtbl, 0x198ull)) return 0;
    uint64_t vfn_190 = m_ld64(m, (uint32_t)xf_vtbl + 0x190u);
    if (vfn_190 != 0x010262f0ull) return 0;
    uint64_t vfn_188 = m_ld64(m, (uint32_t)xf_vtbl + 0x188u);
    switch (vfn_188) {
    case 0x0102e580ull:
    case 0x01025a10ull:
    case 0x01059d80ull:
    case 0x018db430ull:
    case 0x019f65f0ull:
        return 1;
    case 0x01c5f400ull:
        return (t34_va_ok((uint64_t)xf32, 0x2f0ull) &&
                m_ld32(m, xf32 + 0x2e4u) == 0u &&
                m_ld32(m, xf32 + 0x2e8u) == 0u &&
                m_ld32(m, xf32 + 0x2ecu) == 0u) ? 1 : 0;
    case 0x01c8a2f0ull:
        return (t34_va_ok((uint64_t)xf32, 0x304ull) &&
                m_ld32(m, xf32 + 0x2e4u) == 0u &&
                m_ld32(m, xf32 + 0x2e8u) == 0u &&
                m_ld32(m, xf32 + 0x2ecu) == 0u &&
                m_ld32(m, xf32 + 0x300u) == 0u) ? 1 : 0;
    case 0x01604e80ull:
        return (t34_va_ok((uint64_t)xf32, 0x2f4ull) &&
                m_ld64(m, xf32 + 0x2e8u) == 0ull &&
                m_ld32(m, xf32 + 0x2f0u) == 0xffffffffu) ? 1 : 0;
    case 0x0187fce0ull:
        if (t34_va_ok((uint64_t)xf32, 0x50ull)) {
            uint64_t act = m_ld64(m, xf32 + 0x48u);
            if (act != 0ull && t34_va_ok(act, 0x24cull) &&
                (m_ld32(m, (uint32_t)act + 0x248u) & 0x10u) == 0u) {
                return 1;
            }
        }
        return 0;
    case 0x0105a5c0ull:
        return (t34_va_ok((uint64_t)xf32, 0x2f0ull) &&
                m_ld64(m, xf32 + 0x2e8u) == 0ull) ? 2 : 0;
    default:
        return 0;
    }
}

static inline bool t34_cb_base_idle(const uint8_t *m, uint32_t cb32) {
    if (m_ld8(m, cb32 + 0x171u) != 0u || m_ld32(m, cb32 + 0x174u) != 0u) return false;
    if (m_ld8(m, cb32 + 0x172u) != 0u) {
        if (m_ld8(m, cb32 + 0x170u) == 0u) return false;
        for (uint32_t k = 0u; k < 4u; k++) {
            if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
                m_ld64(m, cb32 + 0x38u + (k << 5)) != 0x0415a510ull) {
                return false;
            }
        }
    }
    return true;
}

static inline bool t34_as_ctrl_idle(const uint8_t *m, uint32_t outer32) {
    if (m_ld8(m, outer32 + 0xa4u) == 0u) return true;
    uint64_t as_ctrl = m_ld64(m, outer32 + 0x70u);
    if (!t34_va_ok(as_ctrl, 0x1d10ull)) return false;
    uint32_t as32     = (uint32_t)as_ctrl;
    uint64_t skel_tgt = m_ld64(m, as32 + 0x28u);
    if (skel_tgt != 0ull) {
        uint64_t blender = m_ld64(m, as32 + 0x30u);
        if (!t34_va_ok(blender, 0x20ull) || m_ld8(m, (uint32_t)blender + 0x18u) != 0u) {
            return false;
        }
    }
    int32_t n_layers = (int32_t)m_ld32(m, as32 + 0x18u);
    if (n_layers <= 0) return true;
    if (n_layers > 16) return false;
    uint64_t larr = m_ld64(m, as32 + 0x20u);
    if (!t34_va_ok(larr, (uint64_t)n_layers * 0x10ull)) return false;
    bool skip_c80 = ((m_ld8(m, as32 + 0x1d09u) & 4u) != 0u);
    uint32_t larr32 = (uint32_t)larr;
    for (int32_t i = 0; i < n_layers; i++) {
        uint64_t layer = m_ld64(m, larr32 + ((uint32_t)i << 4));
        if (!t34_va_ok(layer, 0x90ull)) return false;
        uint32_t l32 = (uint32_t)layer;
        if (!skip_c80 && m_ld64(m, l32 + 0x28u) != 0ull) return false;
        if (m_ld8(m, l32 + 0x8cu) != 0u) return false;
    }
    return true;
}

static inline bool t34_is_true_t1_static(const uint8_t *m, uint32_t m32) {
    uint64_t cb = m_ld64(m, m32 + 0x58u);
    if (cb != 0ull) {
        if (!t34_va_ok(cb, 8ull)) return false;
        uint32_t cb32 = (uint32_t)cb;
        uint64_t cb_vtbl = m_ld64(m, cb32);
        if (cb_vtbl == 0x0415a640ull) {
            if (!t34_va_ok(cb, 0x180ull) || !t34_cb_base_idle(m, cb32) ||
                m_ld64(m, cb32 + 0x18u) != 0x0415a510ull) {
                return false;
            }
            for (uint32_t k = 0u; k < 4u; k++) {
                if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
                    m_ld64(m, cb32 + 0xb8u + (k << 5)) != 0x0415a510ull) {
                    return false;
                }
            }
        } else if (cb_vtbl == 0x0415a4a0ull || cb_vtbl == 0x040225f0ull) {
            if (cb < 0x03200000ull + 0xb8ull || !t34_va_ok(cb - 0xb8ull, 0x2bcull) ||
                !t34_as_ctrl_idle(m, cb32 - 0xb8u) || !t34_cb_base_idle(m, cb32) ||
                m_ld64(m, cb32 + 0x18u) != 0x0415a510ull ||
                m_ld64(m, cb32 + 0x78u) != 0x0415a510ull) {
                return false;
            }
            for (uint32_t k = 0u; k < 4u; k++) {
                if (m_ld8(m, cb32 + 0x178u + k) != 0u &&
                    (m_ld64(m, cb32 + 0xb8u + (k << 5)) != 0x0415a510ull ||
                     m_ld64(m, cb32 + 0x180u + (k << 5)) != 0x0415a510ull)) {
                    return false;
                }
            }
        } else {
            return false;
        }
    }

    uint64_t anim_mgr = m_ld64(m, m32 + 0x50u);
    if (anim_mgr == 0ull) return true;
    if (!t34_va_ok(anim_mgr, 0xf0ull)) return false;
    uint32_t a32 = (uint32_t)anim_mgr;
    if (m_ld8(m, a32 + 0xedu) != 0u) return false;

    int32_t skl = (int32_t)m_ld32(m, a32 + 0x80u);
    if (skl > 0) {
        uint32_t num_units = m_ld32(m, a32 + 0x08u);
        uint64_t uarr      = m_ld64(m, a32 + 0x10u);
        if (num_units < 1u || num_units > 32u || uarr == 0ull ||
            !t34_va_ok(uarr, (uint64_t)num_units * 0x18ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < num_units; i++) {
            if (m_ld16(m, (uint32_t)uarr + i * 0x18u + 0x10u) != 0u) return false;
        }
    }

    uint32_t mat = m_ld32(m, a32 + 0x48u);
    if (mat != 0u) {
        uint64_t marr = m_ld64(m, a32 + 0x50u);
        if (mat > 64u || marr == 0ull || !t34_va_ok(marr, (uint64_t)mat * 0x30ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < mat; i++) {
            uint32_t sl = (uint32_t)marr + i * 0x30u;
            if ((int16_t)m_ld16(m, sl + 0x00u) != -1 &&
                (int16_t)m_ld16(m, sl + 0x02u) != -1 &&
                (int16_t)m_ld16(m, sl + 0x18u) != -1) {
                return false;
            }
        }
    }

    int32_t vis = (int32_t)m_ld32(m, a32 + 0xb0u);
    if (vis > 0) {
        uint32_t vis_cnt = m_ld32(m, a32 + 0x58u);
        uint64_t varr    = m_ld64(m, a32 + 0x60u);
        uint64_t vsub    = m_ld64(m, a32 + 0xb8u);
        if (vis_cnt < 1u || vis_cnt > 64u || varr == 0ull ||
            !t34_va_ok(varr, (uint64_t)vis_cnt * 0x98ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < vis_cnt; i++) {
            uint32_t sl = (uint32_t)varr + i * 0x98u;
            int16_t s0 = (int16_t)m_ld16(m, sl + 0x00u);
            int16_t s2 = (int16_t)m_ld16(m, sl + 0x02u);
            if (s0 != -1 && s2 != -1) {
                bool sub_empty = false;
                if (vsub != 0ull && s2 >= 0 && (int32_t)s2 < vis &&
                    t34_va_ok(vsub + ((uint64_t)(uint32_t)s2 << 5), 0x10ull)) {
                    if ((int32_t)m_ld32(m, (uint32_t)vsub + ((uint32_t)s2 << 5) + 8u) < 1) {
                        sub_empty = true;
                    }
                }
                if (!sub_empty) return false;
            }
        }
    }
    return true;
}
#endif

// 94. 0x01043de0: ModelComponent::calcPhase0 (19 insns)
ACNH_HOT void hle_game_01043de0(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint32_t       x19      = (uint32_t)c->x[0];
    uint64_t       x20      = m_ld64(m, x19 + 0x8a8u);
    uint64_t       saved_lr = c->x[30];
    uint32_t       vt32     = m_ldp32(m, x19);
    uint64_t       fn1b8    = m_ld64(m, vt32 + 0x1b8u);

#ifndef GAME_HOT_HLE_STANDALONE
    if (x20 != 0ull && fn1b8 == 0x01044c70ull) {
        uint64_t fn1d8 = m_ld64(m, vt32 + 0x1d8u);
        if (__builtin_expect(fn1d8 == 0x010457c0ull, 1)) {
            // Exact inline of 0x010457c0 -> 0x01794f30 (6 loads, 0 calls)
            uint64_t target_scene = 0ull;
            uint32_t sys_pp = m_ldp32(m, 0x042d0780u);
            uint32_t sys    = (sys_pp != 0u) ? m_ldp32(m, sys_pp) : 0u;
            if (sys != 0u) {
                uint32_t p58 = m_ldp32(m, sys + 0x58u);
                if (p58 != 0u) {
                    uint32_t idx = m_ld32(m, x19 + 0x8b0u);
                    uint32_t off = (idx < 2u) ? (idx << 3) : 0u;
                    target_scene = m_ld64(m, p58 + 0xe88u + off);
                }
            }
            if (target_scene != 0ull &&
                t34_va_ok(x20, 0x288u) &&
                m_ld64(m, (uint32_t)x20 + 0x70u) == target_scene &&
                t34_va_ok(target_scene, 0x4b48u)) {
                uint32_t cur_heap_ep = t34_heap_epoch();
                uint32_t vis_8f8  = m_ld32(m, x19 + 0x8f8u);
                uint32_t lmap     = m_ldp32(m, (uint32_t)target_scene + 0x4b40u);
                uint32_t u510     = m_ld32(m, (uint32_t)target_scene + 0x510u);
                uint32_t uc0      = m_ld32(m, (uint32_t)x20 + 0x20u);
                uint32_t uc1      = (uint32_t)m_ld16(m, (uint32_t)x20 + 0x284u);
                uint32_t unit_cnt = (uc0 < uc1) ? uc0 : uc1;
                uint32_t slot     = ((x19 >> 6) ^ (x19 >> 15)) & 511u;
                T34P0BindCacheEnt *be = &s_t34_p0_bind_cache[t34_core_idx()][slot];
                if (be->heap_epoch == cur_heap_ep &&
                    be->mc_va == x19 && be->mdl_va == (uint32_t)x20 &&
                    be->vis_8f8 == vis_8f8 && be->scene_va == (uint32_t)target_scene &&
                    be->lmap_4b40 == lmap && be->u510 == u510 && be->unit_cnt == unit_cnt &&
                    (m_ld8(m, (uint32_t)x20 + 0x280u) & 1u) == 0u) {
                    // Wave O (Cut 5): Stationary odd-frame Mode A background Villagers skip
                    // redundant P0 0x01044c70 + 0x02ab6310 when scene/vis/LOD/lightmap are unchanged!
                    uint64_t owner64 = m_ld64(m, x19 + 0x48u);
                    if (t34_va_ok(owner64, 0x70u) && m_ldp32(m, (uint32_t)owner64) == 0x040d58a0u) {
                        uint64_t xf64 = m_ld64(m, (uint32_t)owner64 + 0x68u);
                        if (t34_va_ok(xf64, 0x2ccu) &&
                            m_ldf32(m, (uint32_t)xf64 + 0x290u) == 0.0f &&
                            m_ld8(m, (uint32_t)xf64 + 0x2c8u) == 0u &&
                            acnh_perf_villager_bg_15hz_skip(m, owner64, vis_8f8, false)) {
                            c->x[30] = saved_lr;
                            return;
                        }
                    }

                    // Wave Q6: Lightweight per-core [3][256] Tier-1 immobile static model cache.
                    // Bypasses hle_game_01044c70 -> hle_perf_model_sync_transform -> perf_bucket_lock
                    // completely when confirmed Tier-1 static and 48B 3x4 matrix + xf TRS + mc_flags
                    // + idle anim/cb are bit-identical!
                    uint32_t cidx = t34_core_idx();
                    if (cidx >= 3u) cidx = 0u;
                    bool t1_eligible = (acnh_perf_dense_island_active() || acnh_perf_cpu_gov_level() >= 1u ||
                                        acnh_perf_indoor_pressure_active()) &&
                                       !acnh_perf_is_cam_cut_cooldown();
                    if (!t1_eligible) {
                        uint32_t next_ep = s_t34_t1_epoch[cidx] + 1u;
                        s_t34_t1_epoch[cidx] = (next_ep == 0u) ? 1u : next_ep;
                    }
                    uint32_t m32        = (uint32_t)x20;
                    uint64_t xf64       = (owner64 != 0ull && t34_va_ok(owner64, 0x70u))
                                              ? m_ld64(m, (uint32_t)owner64 + 0x68u)
                                              : 0ull;
                    uint32_t xf32       = (uint32_t)xf64;
                    bool     t1_cand_ok = false;
                    if (t1_eligible && xf64 != 0ull && t34_va_ok(xf64, 0x2d0ull) &&
                        m_ld64(m, vt32 + 0x1c0u) == 0x01044d00ull) {
                        uint32_t idx170 = m_ld32(m, x19 + 0x170u);
                        if (idx170 == 0xffffffffu) {
                            t1_cand_ok = true;
                        } else {
                            uint64_t xvt = m_ld64(m, xf32);
                            if (t34_va_ok(xvt, 0xe8ull) && m_ld64(m, (uint32_t)xvt + 0xe0u) == 0x010262f0ull) {
                                t1_cand_ok = true;
                            }
                        }
                    }
                    uint32_t cur_frame = t1_cand_ok ? acnh_perf_get_frame_count32() : 0u;
                    uint32_t t1_slot   = ((x19 >> 6) ^ (x19 >> 14)) & 255u;
                    T34T1StaticCacheEnt *te = &s_t34_t1_static_cache[cidx][t1_slot];
                    if (t1_cand_ok && cur_frame != 0u &&
                        te->heap_epoch == cur_heap_ep &&
                        te->epoch == s_t34_t1_epoch[cidx] &&
                        te->mc_va == x19 && te->mdl_va == m32 && te->xf_va == xf32 &&
                        te->scene_va == (uint32_t)target_scene && te->vis_8f8 == vis_8f8 &&
                        te->streak < 15u &&
                        (uint32_t)(cur_frame - te->last_frame) <= 4u) {
                        int pk = t34_xf_pure_kind(m, xf32);
                        if (pk == (int)te->pure_kind &&
                            memcmp(m + m32 + 0x238u, te->mtx, 48u) == 0 &&
                            memcmp(m + xf32 + 0x2a0u, m + m32 + 0x268u, 12u) == 0 &&
                            memcmp(m + m32 + 0x274u, te->scale_sec, 12u) == 0 &&
                            (pk != 1 ||
                             (m_ld32(m, xf32 + 0x278u) == m_ld32(m, m32 + 0x244u) &&
                              m_ld32(m, xf32 + 0x27cu) == m_ld32(m, m32 + 0x254u) &&
                              m_ld32(m, xf32 + 0x280u) == m_ld32(m, m32 + 0x264u) &&
                              memcmp(m + xf32 + 0x2b0u, te->rot, 24u) == 0)) &&
                            t34_is_true_t1_static(m, m32)) {
                            te->last_frame = cur_frame;
                            te->streak++;
                            acnh_perf_record_mc_skipped(x19);
                            c->x[30] = saved_lr;
                            return;
                        }
                    }

                    // Wave Q4 (R5): Already bound to target_scene with identical (vis_8f8, lmap_4b40,
                    // u510, unit_cnt) and ([x20+0x280] & 1) == 0 -> skip redundant 0x02ab6310
                    // (eliminating target_scene+0x5710 CS lock contention on ALL actors!) and call 0x01044c70!
                    c->x[0]  = (uint64_t)x19;
                    c->x[1]  = fn1b8;
                    c->x[30] = saved_lr;
                    hle_game_01044c70(c);
                    if (t1_cand_ok && cur_frame != 0u && acnh_perf_last_msync_was_t1_static(x19)) {
                        int pk = t34_xf_pure_kind(m, xf32);
                        if (pk != 0 && (m_ld8(m, m32 + 0x280u) & 1u) == 0u &&
                            t34_heap_epoch() == cur_heap_ep &&
                            t34_is_true_t1_static(m, m32)) {
                            te->heap_epoch = cur_heap_ep;
                            te->mc_va      = x19;
                            te->mdl_va     = m32;
                            te->xf_va      = xf32;
                            te->scene_va   = (uint32_t)target_scene;
                            te->vis_8f8    = vis_8f8;
                            te->epoch      = s_t34_t1_epoch[cidx];
                            te->last_frame = cur_frame;
                            memcpy(te->mtx,       m + m32  + 0x238u, 48u);
                            memcpy(te->rot,       m + xf32 + 0x2b0u, 24u);
                            memcpy(te->scale_sec, m + m32  + 0x274u, 12u);
                            te->pure_kind  = (uint8_t)pk;
                            te->streak     = 0u;
                        } else if (te->mc_va == x19) {
                            te->mc_va = 0u;
                        }
                    } else if (te->mc_va == x19) {
                        te->mc_va = 0u;
                    }
                    c->x[30] = saved_lr;
                    return;
                }
                // Cache miss or vis/LOD/scene/unit_cnt changed: bind normally, record state, then 0x01044c70!
                uint64_t saved_sp = c->sp;
                c->sp   = saved_sp - 0x20ull;
                c->x[0] = x20;
                c->x[1] = target_scene;
                t34_call_hle(c, hle_game_02ab6310, 0x02ab6310ull, 0x01043e14ull);
                c->sp   = saved_sp;
                be->heap_epoch = t34_heap_epoch();
                be->mc_va      = x19;
                be->mdl_va    = (uint32_t)x20;
                be->vis_8f8   = vis_8f8;
                be->scene_va  = (uint32_t)target_scene;
                be->lmap_4b40 = lmap;
                be->u510      = u510;
                be->unit_cnt  = unit_cnt;
                c->x[0]  = (uint64_t)x19;
                c->x[1]  = fn1b8;
                c->x[30] = saved_lr;
                t34_tail_hle(c, hle_game_01044c70, 0x01044c70ull);
                return;
            }
            // target_scene == 0 or not yet attached to target_scene: bind directly using inline result
            uint64_t saved_sp = c->sp;
            c->sp   = saved_sp - 0x20ull;
            c->x[0] = x20;
            c->x[1] = target_scene;
            t34_call_hle(c, hle_game_02ab6310, 0x02ab6310ull, 0x01043e14ull);
            c->sp    = saved_sp;
            c->x[0]  = (uint64_t)x19;
            c->x[1]  = fn1b8;
            c->x[30] = saved_lr;
            t34_tail_hle(c, hle_game_01044c70, 0x01044c70ull);
            return;
        }
    }
#endif

    if (x20 != 0ull) {
        uint64_t saved_sp = c->sp;
        c->sp             = saved_sp - 0x20ull;
        uint64_t fn1d8    = m_ld64(m, vt32 + 0x1d8u);
        c->x[0]           = (uint64_t)x19;
        t34_call(c, fn1d8, 0x01043e08ull);
        uint64_t res      = c->x[0];
        c->x[0]           = x20;
        c->x[1]           = res;
        t34_call_hle(c, hle_game_02ab6310, 0x02ab6310ull, 0x01043e14ull);
        c->sp             = saved_sp;
    }

    c->x[0]        = (uint64_t)x19;
    c->x[1]        = fn1b8;
    c->x[30]       = saved_lr;
    if (fn1b8 == 0x01044c70ull) {
        t34_tail_hle(c, hle_game_01044c70, 0x01044c70ull);
    } else {
        t34_tail_call(c, fn1b8);
    }
}

// 95. 0x017d0b00: HumanModelComponent::calcPhase0 (55 insns)
ACNH_HOT void hle_game_017d0b00(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x20      = (uint32_t)c->x[0];
    uint32_t w19      = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    if (w19 == 1u) {
        c->x[0] = (uint64_t)x20;
        t34_call_hle(c, hle_game_017d0be0, 0x017d0be0ull, 0x017d0b2cull);

#ifndef GAME_HOT_HLE_STANDALONE
        // Verified 9-insn 0x01046150(x20, 1): sets [x20+0x918]=1 and [x20+0x919]=1 if changed
        if (m_ld8(m, x20 + 0x918u) != 1u) {
            uint8_t b919 = m_ld8(m, x20 + 0x919u);
            m_st8(m, x20 + 0x918u, 1u);
            if (b919 != 1u) {
                m_st8(m, x20 + 0x919u, 1u);
            }
        }
#else
        c->x[0] = (uint64_t)x20;
        c->x[1] = 1ull;
        t34_call(c, 0x01046150ull, 0x017d0b3cull);
#endif

        m_st64(m, sp32 + 0x00u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp32 + 0x08u, 0x03934151ull);
        m_st32(m, sp32 + 0x1cu, 2u); // [x29 - 0x14]

        uint32_t w8     = m_ld32(m, sp32 + 0x1cu);
        uint32_t w2_arg = 1u;
        if (w8 < 0xau) {
            int32_t  word_idx = (int32_t)w8 >> 5;
            uint32_t mask     = 1u << (w8 & 31u);
            uint32_t bits     = m_ld32(m, (uint32_t)((int64_t)x20 + ((int64_t)word_idx << 2) + 0xd1cll));
            if ((bits & mask) != 0u) {
                w2_arg = 0u;
            }
        }

        c->x[0] = (uint64_t)x20;
        c->x[1] = sp;
        c->x[2] = (uint64_t)w2_arg;
        t34_call_hle(c, hle_game_01047080, 0x01047080ull, 0x017d0ba4ull);

        c->x[0] = (uint64_t)x20;
        t34_call_hle(c, hle_game_017d1030, 0x017d1030ull, 0x017d0bacull);

        c->x[0] = (uint64_t)x20;
        t34_call_hle(c, hle_game_017d1150, 0x017d1150ull, 0x017d0bb4ull);
    }

    uint64_t fn530 = m_ld64(m, m_ldp32(m, x20) + 0x530u);
    if (__builtin_expect(fn530 == 0x017dc170ull, 0)) {
        // Wave O (Cut 5): Verified 1-insn `ret` stub (HumanModelComp + PlayerModelComp)!
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O (Cut 5): On stationary odd-frame Mode A background Villagers (normal P0 tick w19 != 1),
    // skip redundant 0x01c5ff50 in lockstep with 15 Hz Mode A P3 (runs at 15 Hz on even frames)!
    if (w19 != 1u && fn530 == 0x01c5ff50ull && t34_va_ok((uint64_t)x20, 0x900u)) {
        uint64_t owner64 = m_ld64(m, x20 + 0x48u);
        if (t34_va_ok(owner64, 0x70u) && m_ldp32(m, (uint32_t)owner64) == 0x040d58a0u) {
            uint64_t xf64 = m_ld64(m, (uint32_t)owner64 + 0x68u);
            if (t34_va_ok(xf64, 0x2ccu) &&
                m_ldf32(m, (uint32_t)xf64 + 0x290u) == 0.0f &&
                m_ld8(m, (uint32_t)xf64 + 0x2c8u) == 0u &&
                acnh_perf_villager_bg_15hz_skip(m, owner64, m_ld32(m, x20 + 0x8f8u), false)) {
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }
#endif
    c->x[0]        = (uint64_t)x20;
    c->x[1]        = (uint64_t)w19;
    t34_call(c, fn530, 0x017d0bc8ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 96. 0x01c647b0: PlayerItemEquip::calcPhase0 (142 insns)
ACNH_HOT void hle_game_01c647b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    c->x[0] = (uint64_t)x19;
    t34_call_hle(c, hle_game_017d1710, 0x017d1710ull, 0x01c647ccull);

    uint64_t m8a8 = m_ld64(m, x19 + 0x8a8u);
    if (m8a8 != 0ull) {
        uint64_t s_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st64(m, sp32 + 0x10u, s_vt);
        m_st64(m, sp32 + 0x18u, 0x03960573ull);
        c->x[0] = m8a8;
        c->x[1] = sp + 0x10ull;
        t34_call_hle(c, hle_game_02ab6da0, 0x02ab6da0ull, 0x01c647f4ull);
        uint32_t w0 = (uint32_t)c->x[0];
        if ((w0 & 0xffffu) != 0xffffu && (w0 & 0xffff0000u) != 0xffff0000u) {
            m_st64(m, sp32 + 0x10u, s_vt);
            m_st64(m, sp32 + 0x18u, 0x03960573ull);
            m_st64(m, sp32 + 0x00u, s_vt);
            m_st64(m, sp32 + 0x08u, 0x039d1626ull);
            c->x[0] = (uint64_t)x19 + 0x8b8ull;
            c->x[1] = 0ull;
            c->x[2] = sp + 0x10ull;
            c->x[3] = sp;
            t34_call_hle(c, hle_game_01759730, 0x01759730ull, 0x01c64838ull);
        }
    }

    {
        uint64_t p4a68 = m_ld64(m, x19 + 0x4a68u);
        uint64_t a_cc  = p4a68 + 0xccull;
        c->x[0]        = a_cc;
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01c64848ull);
        uint64_t ok    = c->x[0] & 1ull;
        c->x[0]        = (uint64_t)x19;
        c->x[1]        = (ok != 0ull) ? a_cc : (p4a68 + 0xd4ull);
        t34_call_hle(c, hle_game_01c62200, 0x01c62200ull, 0x01c6485cull);
    }

    {
        uint64_t p4a70 = m_ld64(m, x19 + 0x4a70u);
        uint64_t a_cc  = p4a70 + 0xccull;
        c->x[0]        = a_cc;
        t34_call_hle(c, hle_game_01f58d00, 0x01f58d00ull, 0x01c6486cull);
        uint64_t ok    = c->x[0] & 1ull;
        c->x[0]        = (uint64_t)x19;
        c->x[1]        = (ok != 0ull) ? a_cc : (p4a70 + 0xd4ull);
        t34_call_hle(c, hle_game_01c62830, 0x01c62830ull, 0x01c64880ull);
    }

    if ((m_ld8(m, 0x04575214u) & 1u) == 0u) {
        uint64_t x20 = m_ld64(m, m_ldp32(m, 0x042d07b0u));
        if (x20 != 0ull) {
            uint64_t x22 = m_ld64(m, 0x042d0668u) + 0x10ull;
            m_st64(m, sp32 + 0x10u, x22);
            m_st64(m, sp32 + 0x18u, 0x03951c73ull);
            c->x[0] = (uint64_t)x19;
            c->x[1] = sp + 0x10ull;
            c->x[2] = sp;
            t34_call_hle(c, hle_game_017cfaf0, 0x017cfaf0ull, 0x01c648c4ull);

            uint64_t tgt = x20 + 0x28ull;
            v_set_u32_zero_hi(c, 0u, m_ld32(m, sp32 + 0x00u));
            m_st64(m, sp32 + 0x10u, x22);
            m_st64(m, sp32 + 0x18u, 0x0394c2c8ull);
            c->x[0] = tgt;
            c->x[1] = sp + 0x10ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_02665500, 0x02665500ull, 0x01c648e8ull);

            v_set_u32_zero_hi(c, 0u, m_ld32(m, sp32 + 0x04u));
            m_st64(m, sp32 + 0x10u, x22);
            m_st64(m, sp32 + 0x18u, 0x039b126eull);
            c->x[0] = tgt;
            c->x[1] = sp + 0x10ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_02665500, 0x02665500ull, 0x01c64908ull);

            v_set_u32_zero_hi(c, 0u, m_ld32(m, sp32 + 0x08u));
            m_st64(m, sp32 + 0x10u, x22);
            m_st64(m, sp32 + 0x18u, 0x039c7384ull);
            c->x[0] = tgt;
            c->x[1] = sp + 0x10ull;
            c->x[2] = 0ull;
            t34_call_hle(c, hle_game_02665500, 0x02665500ull, 0x01c64928ull);

            m_st8(m, 0x04575214u, 1u);
        }
    }

    {
        uint64_t p4a68 = m_ld64(m, x19 + 0x4a68u);
        uint32_t w21   = m_ld32(m, (uint32_t)p4a68 + 0x10u);
        uint32_t bit4;
#ifndef GAME_HOT_HLE_STANDALONE
        bit4 = (m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x248u) >> 4) & 1u;
#else
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x01032300ull, 0x01c64940ull);
        bit4 = (uint32_t)(c->x[0] & 1ull);
#endif
        if (bit4 != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = p4a68 + ((uint64_t)(w21 & 1u) << 5) + 0x14ull;
            t34_call_hle(c, hle_game_01c62200, 0x01c62200ull, 0x01c64958ull);
        }
    }

    {
        uint64_t p4a70 = m_ld64(m, x19 + 0x4a70u);
        uint32_t w21   = m_ld32(m, (uint32_t)p4a70 + 0x10u);
        uint32_t bit4;
#ifndef GAME_HOT_HLE_STANDALONE
        bit4 = (m_ld32(m, m_ldp32(m, x19 + 0x48u) + 0x248u) >> 4) & 1u;
#else
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x01032300ull, 0x01c64968ull);
        bit4 = (uint32_t)(c->x[0] & 1ull);
#endif
        if (bit4 != 0u) {
            c->x[0] = (uint64_t)x19;
            c->x[1] = p4a70 + ((uint64_t)(w21 & 1u) << 5) + 0x14ull;
            t34_call_hle(c, hle_game_01c62830, 0x01c62830ull, 0x01c64980ull);
        }
    }

    {
        uint64_t p4a78 = m_ld64(m, x19 + 0x4a78u);
        uint32_t idx   = m_ld32(m, (uint32_t)p4a78 + 0x10u) & 1u;
        c->x[0]        = (uint64_t)x19;
        c->x[1]        = p4a78 + ((uint64_t)idx << 5) + 0x14ull;
        t34_call_hle(c, hle_game_01c634f0, 0x01c634f0ull, 0x01c6499cull);
    }

    {
        uint64_t p4a80 = m_ld64(m, x19 + 0x4a80u);
        uint32_t idx   = m_ld32(m, (uint32_t)p4a80 + 0x10u) & 1u;
        c->x[0]        = (uint64_t)x19;
        c->x[1]        = p4a80 + ((uint64_t)idx << 5) + 0x14ull;
        t34_call_hle(c, hle_game_01c63ed0, 0x01c63ed0ull, 0x01c649b8ull);
    }

    {
        uint64_t pbb0 = m_ld64(m, x19 + 0xbb0u);
        uint32_t idx  = m_ld32(m, (uint32_t)pbb0 + 0x10u) & 1u;
        c->x[0]       = (uint64_t)x19;
        c->x[1]       = pbb0 + ((uint64_t)idx << 5) + 0x14ull;
        c->x[2]       = 0ull;
        t34_call_hle(c, hle_game_01c655c0, 0x01c655c0ull, 0x01c649d8ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave L Task 6b — P0 0x01c655c0 + FieldObjSubMgr/XLink leaves (4 PCs)
// ============================================================================

// Exact ARM64 `fneg s` (flip sign bit)
ACNH_ALWAYS_INLINE float t34_fneg_f32(float f) {
    return u32_to_f32(f32_to_u32(f) ^ 0x80000000u);
}

// Exact sead::SafeString equality matching 3-byte unrolled loop bounded by idx <= 0x80000
static inline int t34_safestr_eq_3x(const uint8_t *m, uint32_t a_va, uint32_t b_va, uint8_t nul) {
    if (a_va == b_va) return 1;
    uint64_t idx = 0ull;
    for (;;) {
        uint8_t a0 = m_ld8(m, a_va + (uint32_t)idx);
        uint8_t b0 = m_ld8(m, b_va + (uint32_t)idx);
        if (a0 != b0) return 0;
        if (a0 == nul) return 1;
        uint8_t a1 = m_ld8(m, a_va + (uint32_t)idx + 1u);
        uint8_t b1 = m_ld8(m, b_va + (uint32_t)idx + 1u);
        if (a1 != b1) return 0;
        if (a1 == nul) return 1;
        uint8_t a2 = m_ld8(m, a_va + (uint32_t)idx + 2u);
        uint8_t b2 = m_ld8(m, b_va + (uint32_t)idx + 2u);
        if (a2 != b2) return 0;
        if (a2 == nul) return 1;
        idx += 3ull;
        if (idx > 0x80000ull) return 0;
    }
}

// Task 6b.1: 0x014d9d60 (46i): FieldObjSubEntry::copyAssign
ACNH_HOT void hle_game_014d9d60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x20 = (uint32_t)c->x[0];
    uint32_t x19 = (uint32_t)c->x[1];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    c->sp = saved_sp - 0x20ull;

    m_st16(m, x20 + 0x44u, 0u);
    c->x[0] = (uint64_t)x20;
    c->x[1] = (uint64_t)x19;
    t34_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x014d9d7cull);

    m_st32(m, x20 + 0x08u, m_ld32(m, x19 + 0x08u));
    m_st32(m, x20 + 0x0cu, m_ld32(m, x19 + 0x0cu));

    c->x[0] = (uint64_t)(x20 + 0x10u);
    c->x[1] = (uint64_t)(x19 + 0x10u);
    t34_call(c, 0x0152b400ull, 0x014d9d98ull);

    m_st32(m, x20 + 0x28u, m_ld32(m, x19 + 0x28u));
    m_st32(m, x20 + 0x2cu, m_ld32(m, x19 + 0x2cu));
    m_st32(m, x20 + 0x30u, m_ld32(m, x19 + 0x30u));
    m_st32(m, x20 + 0x20u, m_ld32(m, x19 + 0x20u));
    m_st32(m, x20 + 0x24u, m_ld32(m, x19 + 0x24u));
    m_st32(m, x20 + 0x34u, m_ld32(m, x19 + 0x34u));
    m_st32(m, x20 + 0x38u, m_ld32(m, x19 + 0x38u));
    m_st8(m,  x20 + 0x4au, m_ld8(m,  x19 + 0x4au));
    m_st16(m, x20 + 0x44u, m_ld16(m, x19 + 0x44u));
    m_st32(m, x20 + 0x3cu, m_ld32(m, x19 + 0x3cu));
    m_st32(m, x20 + 0x40u, m_ld32(m, x19 + 0x40u));
    m_st8(m,  x20 + 0x4bu, m_ld8(m,  x19 + 0x4bu));
    m_st16(m, x20 + 0x46u, m_ld16(m, x19 + 0x46u));
    m_st8(m,  x20 + 0x48u, m_ld8(m,  x19 + 0x48u));
    m_st8(m,  x20 + 0x49u, m_ld8(m,  x19 + 0x49u));

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Task 6b.2: 0x014d9e20 (2i): FieldObjSubEntry::clearFlags44
ACNH_HOT void hle_game_014d9e20(Cpu *c) {
    m_st16(c->mem, (uint32_t)c->x[0] + 0x44u, 0u);
}

// Task 6b.3: 0x02650090 (7i): XLinkHandle::getEventHandle
ACNH_HOT void hle_game_02650090(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if ((m_ld8(m, x0 + 8u) & 1u) != 0u) {
        uint64_t obj = m_ld64(m, x0 + 0x10u);
        if (obj != 0ull) {
            c->x[0] = obj;
            t34_tail_call(c, 0x02653e50ull);
            return;
        }
    }
    c->x[0] = 0ull;
}

// Task 6b.4: 0x01c655c0 (447i, COLD P0): PlayerItemEquip::applyToolTransform
ACNH_HOT void hle_game_01c655c0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t x1_p = (uint32_t)c->x[1];
    if ((int16_t)m_ld16(m, x1_p) == -2) {
        return;
    }

    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t w21      = (uint32_t)c->x[2];
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x110ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    c->x[0] = sp + 0x50ull;
    c->x[1] = (uint64_t)x1_p;
    t34_call_hle(c, hle_game_01a9c290, 0x01a9c290ull, 0x01c6560cull);

    c->x[0] = sp + 0x50ull;
    t34_call(c, 0x01a9d0b0ull, 0x01c65614ull);
    m_st32(m, sp32 + 0x48u, (uint32_t)c->x[0]);

    m_st32(m, sp32 + 0x40u, 0u);
    c->x[0] = sp + 0x40ull;
    c->x[1] = sp + 0x48ull;
    t34_call(c, 0x017f1c90ull, 0x01c65628ull);

    uint32_t x20 = 0u;
    if ((c->x[0] & 1ull) != 0ull) {
        int32_t w20_k = (int32_t)m_ld32(m, sp32 + 0x40u);
        uint64_t str_ptr;
        if ((uint32_t)w20_k <= 0x23u) {
            t34_call(c, 0x017df8d0ull, 0x01c65648ull);
            str_ptr = m_ld64(m, (uint32_t)(c->x[0] + ((uint64_t)(int64_t)w20_k << 3)));
        } else {
            str_ptr = 0x039b9d8full;
        }
        uint64_t ss_vt = m_ld64(m, 0x042d0668u) + 0x10ull;
        m_st32(m, sp32 + 0x78u, 0u);
        m_st64(m, sp32 + 0x30u, ss_vt);
        m_st64(m, sp32 + 0x38u, str_ptr);
        uint8_t nul = m_ld8(m, m_ldp32(m, 0x042d0660u));

        for (uint32_t i = 0u; i < 0x24u; ++i) {
            t34_call(c, 0x017df8d0ull, 0x01c6568cull);
            uint64_t x25 = m_ld64(m, (uint32_t)(c->x[0] + ((uint64_t)(int64_t)(int32_t)i << 3)));

            uint32_t vt_cur = m_ldp32(m, sp32 + 0x30u);
            uint64_t vfn    = m_ld64(m, vt_cur + 0x18u);
            c->x[0] = sp + 0x30ull;
            t34_call(c, vfn, 0x01c656a0ull);

            uint32_t s9_va = m_ldp32(m, sp32 + 0x38u);
            if (t34_safestr_eq_3x(m, (uint32_t)x25, s9_va, nul)) {
                m_st32(m, sp32 + 0x78u, i);
                if (m_ld32(m, x19 + 0x25b0u) > i) {
                    x20 = m_ldp32(m, (uint32_t)(m_ld64(m, x19 + 0x25b8u) + ((uint64_t)(int64_t)(int32_t)i << 3)));
                }
                break;
            }
        }
    }

    uint32_t p4940 = m_ldp32(m, x19 + 0x4940u);
    if (p4940 != 0u) {
        uint32_t p2f0  = m_ldp32(m, p4940 + 0x2f0u);
        uint32_t st358 = m_ld32(m, p2f0 + 0x358u);
        m_st32(m, sp32 + 0x30u, st358);
        if ((w21 & 1u) != 0u) {
            if (st358 != 0xfu) {
                v_setf32_zero_hi(c, 0u, 1.0f);
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x017d42a0ull, 0x01c65770ull);
            }
        } else {
            if (st358 != 0xeu) {
                v_setf32_zero_hi(c, 0u, 1.0f);
                c->x[0] = (uint64_t)x19;
                t34_call(c, 0x017d41d0ull, 0x01c657f8ull);
            }
        }
    }

    uint32_t w22 = m_ld32(m, sp32 + 0x40u);
    m_st32(m, sp32 + 0x78u, 0u);
    uint32_t w26 = 0u;
    uint32_t h_arr;
    if (w22 == 7u) {
        if ((w21 & 1u) != 0u) {
            h_arr = m_ldp32(m, x19 + 0xbc0u);
        } else {
            h_arr = m_ldp32(m, x19 + 0xbb0u);
            w26   = 1u;
        }
    } else {
        h_arr = m_ldp32(m, x19 + 0xbb0u);
    }

    uint32_t h_idx = m_ld32(m, h_arr + 0x10u) & 1u;
    uint32_t h_val = m_ld32(m, h_arr + (h_idx << 5) + 0x28u);
    m_st32(m, sp32 + 0x78u, h_val);
    if (h_val == 0u) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = sp + 0x30ull;
    c->x[1] = sp + 0x78ull;
    c->x[2] = 0ull;
    t34_call(c, 0x0103fd00ull, 0x01c65838ull);

    uint32_t act = m_ldp32(m, sp32 + 0x30u);
    if (act == 0u) goto unlock_handle;

    {
        uint32_t g1 = m_ldp32(m, 0x042e8f50u);
        if ((t34_ldarb(m, g1) & 1u) == 0u) {
            c->x[0] = (uint64_t)g1;
            t34_call(c, 0x0320e3e0ull, 0x01c65c20ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_v = m_ld64(m, 0x042e8f60u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042e8f58u), rtti_v);
                c->x[0] = (uint64_t)g1;
                t34_call(c, 0x0320e3f0ull, 0x01c65c48ull);
            }
        }
        uint64_t vfn = m_ld64(m, m_ldp32(m, act) + 0x20u);
        c->x[0] = (uint64_t)act;
        c->x[1] = m_ld64(m, 0x042e8f58u);
        t34_call(c, vfn, 0x01c65868ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp32 + 0x39u, 0u);
        }
    }

    act = m_ldp32(m, sp32 + 0x30u);
    if (act == 0u || m_ld8(m, sp32 + 0x38u) == 0u || m_ld8(m, sp32 + 0x39u) == 0u) {
        goto unlock_handle;
    }

    uint32_t x23 = 0u;
    {
        uint32_t p68 = m_ldp32(m, act + 0x68u);
        if (p68 != 0u) {
            uint32_t g2 = m_ldp32(m, 0x042d17c0u);
            if ((t34_ldarb(m, g2) & 1u) == 0u) {
                c->x[0] = (uint64_t)g2;
                t34_call(c, 0x0320e3e0ull, 0x01c65c58ull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint64_t rtti_v = m_ld64(m, 0x042d15e8u) + 0x10ull;
                    m_st64(m, m_ldp32(m, 0x042d17c8u), rtti_v);
                    c->x[0] = (uint64_t)g2;
                    t34_call(c, 0x0320e3f0ull, 0x01c65c80ull);
                }
            }
            uint64_t vfn = m_ld64(m, m_ldp32(m, p68) + 0x10u);
            c->x[0] = (uint64_t)p68;
            c->x[1] = m_ld64(m, 0x042d17c8u);
            t34_call(c, vfn, 0x01c658b8ull);
            act = m_ldp32(m, sp32 + 0x30u);
            x23 = ((c->x[0] & 1ull) != 0ull) ? p68 : 0u;
        }
    }

    {
        uint32_t p60 = m_ldp32(m, act + 0x60u);
        if (p60 != 0u) {
            uint32_t g3 = m_ldp32(m, 0x042d16b0u);
            if ((t34_ldarb(m, g3) & 1u) == 0u) {
                c->x[0] = (uint64_t)g3;
                t34_call(c, 0x0320e3e0ull, 0x01c65c90ull);
                if ((uint32_t)c->x[0] != 0u) {
                    uint64_t rtti_v = m_ld64(m, 0x042d15f0u) + 0x10ull;
                    m_st64(m, m_ldp32(m, 0x042d16b8u), rtti_v);
                    c->x[0] = (uint64_t)g3;
                    t34_call(c, 0x0320e3f0ull, 0x01c65cb8ull);
                }
            }
            uint64_t vfn = m_ld64(m, m_ldp32(m, p60) + 0x10u);
            c->x[0] = (uint64_t)p60;
            c->x[1] = m_ld64(m, 0x042d16b8u);
            t34_call(c, vfn, 0x01c65940ull);
        }
    }

    if (x20 == 0u || x23 == 0u) goto unlock_handle;

    // Virtual reads for pos (+0x98), rot (+0x60), scale (+0x30)
    uint32_t w25, w20_t, w24;
    {
        uint32_t o98 = x20 + 0x98u;
        uint64_t vfn = m_ld64(m, m_ldp32(m, o98) + 0xf0u);
        c->x[0] = (uint64_t)o98;
        t34_call(c, vfn, 0x01c6595cull);
        uint32_t p = (uint32_t)c->x[0];
        w25   = m_ld32(m, p + 0u);
        w20_t = m_ld32(m, p + 4u);
        w24   = m_ld32(m, p + 8u);
    }
    uint32_t w28, w21_r, w27;
    {
        uint32_t o60 = x20 + 0x60u;
        uint64_t vfn = m_ld64(m, m_ldp32(m, o60) + 0xf0u);
        c->x[0] = (uint64_t)o60;
        t34_call(c, vfn, 0x01c65978ull);
        uint32_t p = (uint32_t)c->x[0];
        w28   = m_ld32(m, p + 0u);
        w21_r = m_ld32(m, p + 4u);
        w27   = m_ld32(m, p + 8u);
    }
    float s8;
    {
        uint32_t o30 = x20 + 0x30u;
        uint64_t vfn = m_ld64(m, m_ldp32(m, o30) + 0xf0u);
        c->x[0] = (uint64_t)o30;
        t34_call(c, vfn, 0x01c65990ull);
        s8 = m_ldf32(m, (uint32_t)c->x[0]);
    }

    if (w26 != 0u) {
        float rx = u32_to_f32(w28);
        float ry = u32_to_f32(w21_r);
        float rz = u32_to_f32(w27);
        float sx = sinf(rx);
        float sy = sinf(ry);
        float sz = sinf(rz);
        float cx = cosf(rx);
        float cy = cosf(ry);
        float cz = cosf(rz);

        float s2   = sx * sy;
        float s3   = cx * cz;
        float s4   = sz * cx;
        float s7   = m_ldf32(m, 0x039d6188u);
        float s5   = s2 * cz;
        s2         = s2 * sz;
        float s0   = s5 - s4;
        s2         = s2 + s3;
        s3         = sy * s3;
        s5         = sx * sz;
        s4         = sy * s4;
        float s1   = sx * cz;
        s3         = s5 + s3;
        s4         = s4 - s1;
        float s6   = s4 * s0;
        s5         = s2 * s3;
        s1         = s6 - s5;
        float s12  = t34_fneg_f32(s1);
        float abs1 = (s1 < 0.0f) ? s12 : s1;
        float diff = 1.0f - abs1;
        if (diff < s7) {
            float s2_a = s1 / abs1;
            float s4_a = m_ldf32(m, 0x039d5ff4u);
            float s1_a = s3 * s1;
            float s9_a = s2_a * s4_a;
            float rz_n = atan2f(s0, s1_a);
            w28   = 0u;
            w21_r = f32_to_u32(s9_a);
            w27   = f32_to_u32(rz_n);
        } else {
            float s5_b  = sx * cy;
            float s6_b  = cx * cy;
            float s1_b  = s5_b * s3;
            float s0_b  = s6_b * s0;
            float s2_b  = s6_b * s2;
            float s3_b  = s5_b * s4;
            float s10_b = s1_b - s0_b;
            float s11_b = s2_b - s3_b;
            float rx_n  = atan2f(t34_fneg_f32(s5_b), t34_fneg_f32(s6_b));
            float ry_n  = asinf(s12);
            float rz_n  = atan2f(s10_b, s11_b);
            w28   = f32_to_u32(rx_n);
            w21_r = f32_to_u32(ry_n);
            w27   = f32_to_u32(rz_n);
        }
        w25   ^= 0x80000000u;
        w20_t ^= 0x80000000u;
        w24   ^= 0x80000000u;
    }

    float m00, m01, m02, m10, m11, m12, m20, m21, m22;
    {
        float r11 = u32_to_f32(w28);
        float r12 = u32_to_f32(w21_r);
        float r13 = u32_to_f32(w27);
        float s9  = sinf(r11);
        float s10 = sinf(r12);
        float s14 = sinf(r13);
        float s11 = cosf(r11);
        float s12 = cosf(r12);
        float s0  = cosf(r13);

        float s1  = s9 * s10;
        float s2  = s14 * s11;
        float s7  = s11 * s0;
        m00       = s12 * s0;
        float s16 = s9 * s0;
        m01       = (s1 * s0) - s2;
        m11       = (s1 * s14) + s7;
        m10       = s14 * s12;
        m21       = s9 * s12;
        m20       = t34_fneg_f32(s10);
        float s4  = s9 * s14;
        float s17 = s10 * s2;
        m22       = s11 * s12;
        m12       = s17 - s16;
        m02       = s4 + (s10 * s7);
    }

    m_stf32(m, x23 + 0x344u, m00);
    m_stf32(m, x23 + 0x348u, m01);
    m_stf32(m, x23 + 0x34cu, m02);
    m_st32(m,  x23 + 0x350u, w25);
    m_stf32(m, x23 + 0x354u, m10);
    m_stf32(m, x23 + 0x358u, m11);
    m_stf32(m, x23 + 0x35cu, m12);
    m_st32(m,  x23 + 0x360u, w20_t);
    m_stf32(m, x23 + 0x364u, m20);
    m_stf32(m, x23 + 0x368u, m21);
    m_stf32(m, x23 + 0x36cu, m22);
    m_st32(m,  x23 + 0x370u, w24);

    if (w22 == 7u) {
        v_setf32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x017d7b20ull, 0x01c65bd4ull);
    } else {
        v_setf32_zero_hi(c, 0u, s8);
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x017d7920ull, 0x01c65becull);
        m_stf32(m, x19 + 0x4a34u, m00);
        m_stf32(m, x19 + 0x4a38u, m01);
        m_stf32(m, x19 + 0x4a3cu, m02);
        m_st32(m,  x19 + 0x4a40u, w25);
        m_stf32(m, x19 + 0x4a44u, m10);
        m_stf32(m, x19 + 0x4a48u, m11);
        m_stf32(m, x19 + 0x4a4cu, m12);
        m_st32(m,  x19 + 0x4a50u, w20_t);
        m_stf32(m, x19 + 0x4a54u, m20);
        m_stf32(m, x19 + 0x4a58u, m21);
        m_stf32(m, x19 + 0x4a5cu, m22);
        m_st32(m,  x19 + 0x4a60u, w24);
    }

unlock_handle:
    c->x[0] = sp + 0x30ull;
    t34_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01c658dcull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave M M4 — Insect P2/P3 Native HLE Pack (5 PCs):
//   - 0x018d9080 (b 0x01198240, 20i): InsectBase::calcP2Common
//   - 0x01953bd0 (2i):  InsectActor::getShadowObj
//   - 0x01953bc0 (2i):  InsectActor::getShadowScale
//   - 0x01197d10 (3i):  InsectComp::getPosPtr
//   - 0x01953ec0 (65i): InsectActor::checkDespawnFlag
// ============================================================================

ACNH_HOT void hle_game_018d9080(Cpu *c) {
    const uint8_t *m        = c->mem;
    uint64_t       saved_lr = c->x[30];
    uint32_t       x19      = (uint32_t)c->x[0];

    t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0xf8u), 0x0119825cull);
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = (uint64_t)x19;
        t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0x120u), 0x01198270ull);
        c->x[0] = (uint64_t)x19;
        t34_call(c, m_ld64(m, m_ldp32(m, x19) + 0x128u), 0x01198280ull);
    }

    c->x[0]  = (uint64_t)x19;
    c->x[30] = saved_lr;
    t34_tail_call(c, 0x010696f0ull);
}

ACNH_HOT void hle_game_01953bd0(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x90u);
}

ACNH_HOT void hle_game_01953bc0(Cpu *c) {
    v_set_u32_zero_hi(c, 0u, m_ld32(c->mem, (uint32_t)c->x[0] + 0x2e8u));
}

ACNH_HOT void hle_game_01197d10(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0x300u) + 0x278ull;
}

ACNH_HOT void hle_game_01953ec0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint64_t sp       = saved_sp - 0x30ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    c->x[0] = sp;
    c->x[1] = m_ld64(m, 0x042dba70u);
    c->x[2] = 0ull;
    t34_call_hle(c, hle_game_0103fe00, 0x0103fe00ull, 0x01953ee8ull);

    uint64_t act = m_ld64(m, sp32);
    if (act != 0ull) {
        uint32_t guard_va = m_ldp32(m, 0x042dba78u);
        if (__builtin_expect((t34_ldarb(m, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t34_call(c, 0x0320e3e0ull, 0x01953fb8ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t ti = m_ld64(m, 0x042d1620u) + 0x10ull;
                m_st64(m, m_ldp32(m, 0x042dba80u), ti);
                c->x[0] = (uint64_t)guard_va;
                t34_call(c, 0x0320e3f0ull, 0x01953fe8ull);
            }
        }
        uint64_t rtti_fn = m_ld64(m, m_ldp32(m, (uint32_t)act) + 0x20u);
        c->x[0] = act;
        c->x[1] = m_ld64(m, 0x042dba80u);
        t34_call(c, rtti_fn, 0x01953f14ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp32 + 0xau, 0u);
        }
        uint64_t act2 = m_ld64(m, sp32);
        if (act2 != 0ull && m_ld8(m, sp32 + 8u) != 0u && m_ld8(m, sp32 + 0xau) != 0u) {
            c->x[0] = act2;
            t34_call(c, 0x01956770ull, 0x01953f38ull);
            if ((c->x[0] & 1ull) == 0ull) {
                // 0x01040040(sp) is 1-insn `ret` no-op
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
        }
    }
    // 0x01040040(sp) is 1-insn `ret` no-op
    uint64_t p300 = m_ld64(m, x19 + 0x300u);
    if (p300 != 0ull && m_ld8(m, (uint32_t)p300 + 0x293u) != 0u &&
        m_ld8(m, (uint32_t)p300 + 0x2e9u) == 0u) {
        m_st8(m, x19 + 0x2fcu, 1u);
        c->x[0] = (uint64_t)x19;
        t34_call(c, 0x010295b0ull, 0x01953f7cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave Q8 — FieldObjSubMgr / ActorRef / LookAt COLD Sub-Callees (15 PCs)
// ============================================================================

// Q8-1. 0x014c0b70 (7i COLD, 80x/f): FieldObjEventBuf::hasPendingFlag
ACNH_HOT void hle_game_014c0b70(Cpu *c) {
    uint32_t w1 = (uint32_t)c->x[1];
    if (w1 > 0x4fu) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t addr = (uint32_t)c->x[0] + w1 * 0x60u + 0x2b0u;
    c->x[0]       = (uint64_t)((m_ld8(c->mem, addr) >> 1) & 1u);
}

// Q8-2. 0x014c0ba0 (9i COLD): FieldObjEventBuf::clearPendingFlag
ACNH_HOT void hle_game_014c0ba0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t w1   = (uint32_t)c->x[1];
    uint32_t base = (uint32_t)c->x[0] + 0x258u;
    uint32_t ptr  = (w1 < 0x50u) ? (base + w1 * 0x60u) : base;
    m_st8(m, ptr + 0x58u, (uint8_t)(m_ld8(m, ptr + 0x58u) & 0xfdu));
}

// Q8-3. 0x014d8b80 (7i COLD, 40x/f): FieldObjSubParam::getByIndex
ACNH_HOT void hle_game_014d8b80(Cpu *c) {
    uint32_t w0   = (uint32_t)c->x[0];
    uint64_t base = m_ld64(c->mem, 0x042e28f0u);
    c->x[0]       = (w0 <= 0x27u) ? (base + (uint64_t)w0 * 0x48ull) : base;
}

// Q8-4. 0x014d8bd0 (11i COLD, up to 40x/f): FieldObjSubParam::isSpawnableKind
ACNH_HOT void hle_game_014d8bd0(Cpu *c) {
    uint32_t w8 = m_ld32(c->mem, (uint32_t)c->x[0] + 0x3cu) - 2u;
    if (w8 > 0x1eu) {
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = (uint64_t)((0x7e751985u >> w8) & 1u);
}

// Q8-5. 0x014ac510 (20i COLD): FieldObjGridBitset::testBit
ACNH_HOT void hle_game_014ac510(Cpu *c) {
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];
    uint32_t w3 = (uint32_t)c->x[3];
    if (w1 <= 0x11fu && w2 <= 0xffu) {
        uint32_t idx = w2 * 0x120u + w1;
        if (idx != 0xffffffffu) {
            if ((idx >> 13) > 8u) {
                c->x[0] = 0ull;
                return;
            }
            uint32_t word = m_ld32(c->mem, (uint32_t)c->x[0] + ((idx >> 5) << 2));
            w3            = (word >> (idx & 31u)) & 1u;
            c->x[3]       = (uint64_t)w3;
        }
    }
    c->x[0] = (uint64_t)(w3 & 1u);
}

// Q8-6. 0x014be700 (3i COLD): FieldObjEventBuf::getDropQueuePtr
ACNH_HOT void hle_game_014be700(Cpu *c) {
    c->x[0] += 0x2058ull;
}

// Q8-7. 0x014bd110 (36i COLD, 80-iter x 5-call = 400 COLD calls/f!): FieldObjEventBuf::resetDropQueue
ACNH_HOT void hle_game_014bd110(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x19 = (uint32_t)c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    // Verified bit-exact from main NSO: 0x01f58890 writes 0xfffeull (ItemId::None, 0 side effects),
    // 0x01f589e0 copies it to [+0x2058], 0x0152b260+0x0152b400 zeroes [+0x2068..+0x206f] (leaving
    // GridPos vtable at [+0x2060] untouched), 0x0152b3e0 is 1-insn ret, then [+0x2070]=0, [+0x2074]=0.
    // On 99.9% of frames all 80 slots are already clean -> read-only scan with 0 dirty cachelines & 0 calls!
    uint32_t slot = x19 + 0x2058u;
    for (uint32_t i = 0u; i < 0x50u; i++, slot += 0x20u) {
        if (__builtin_expect(m_ld64(m, slot) != 0xfffeull, 0)) {
            m_st64(m, slot, 0xfffeull);
        }
        if (__builtin_expect(m_ld64(m, slot + 0x10u) != 0ull, 0)) {
            m_st64(m, slot + 0x10u, 0ull);
        }
        if (__builtin_expect(m_ld32(m, slot + 0x18u) != 0u, 0)) {
            m_st32(m, slot + 0x18u, 0u);
        }
        if (__builtin_expect(m_ld8(m, slot + 0x1cu) != 0u, 0)) {
            m_st8(m, slot + 0x1cu, 0u);
        }
    }
#else
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    c->sp             = sp;

    for (uint32_t w20 = 0u; w20 < 0x50u; w20++) {
        uint64_t x24 = (uint64_t)x19 + ((uint64_t)w20 << 5);
        c->x[0]      = sp;
        t34_call(c, 0x01f58890ull, 0x014bd148ull);
        c->x[0] = x24 + 0x2058ull;
        c->x[1] = sp;
        t34_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x014bd158ull);
        c->x[0] = sp;
        t34_call_hle(c, hle_game_0152b260, 0x0152b260ull, 0x014bd160ull);
        c->x[0] = x24 + 0x2060ull;
        c->x[1] = sp;
        t34_call(c, 0x0152b400ull, 0x014bd16cull);
        c->x[0] = sp;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x014bd174ull);
        m_st32(m, (uint32_t)x24 + 0x2070u, 0u);
        m_st8(m, (uint32_t)x24 + 0x2074u, 0u);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#endif
}

// Q8-8. 0x014a2740 (108i COLD, 1x/f): FieldObjSubMgr::flushDropQueue
ACNH_HOT void hle_game_014a2740(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t g_e60    = m_ldp32(m, 0x042d3e60u);

    c->x[0] = m_ld64(m, g_e60);
    t34_call_hle(c, hle_game_014be700, 0x014be700ull, 0x014a2774ull);
    uint32_t x20 = (uint32_t)c->x[0];

    if (__builtin_expect((m_ld8(m, x20 + 0x1cu) & 1u) == 0u, 1)) {
        c->x[0] = m_ld64(m, g_e60);
        t34_call_hle(c, hle_game_014bd110, 0x014bd110ull, 0x014a28ccull);
        c->x[0]  = 0ull;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0xe0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint32_t w24     = 0u;
    int      hit_cap = 0;
    for (uint32_t w26 = 0u;;) {
        uint32_t x24 = x20 + (w26 << 5);
        c->x[0]      = sp + 0x70ull;
        c->x[1]      = (uint64_t)(x24 + 8u);
        t34_call_hle(c, hle_game_0152b3a0, 0x0152b3a0ull, 0x014a27bcull);
        c->x[0] = sp + 0x70ull;
        c->x[1] = sp + 0x60ull;
        t34_call(c, 0x0152b530ull, 0x014a27c8ull);
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0de8u)) + 0x28ull;
        c->x[1] = sp + 0x60ull;
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_01157270, 0x01157270ull, 0x014a27e4ull);
        m_st32(m, sp32 + 0x64u, v_get_u32(c, 0u));
        m_st32(m, sp32 + 0x1cu, 0x3f800000u);

        c->x[0] = sp + 0x20ull;
        t34_call(c, 0x01f58890ull, 0x014a27f4ull);
        c->x[0] = sp + 0x28ull;
        t34_call_hle(c, hle_game_0152b260, 0x0152b260ull, 0x014a27fcull);
        c->x[0] = sp + 0x38ull;
        t34_call_hle(c, hle_game_01da3fb0, 0x01da3fb0ull, 0x014a2804ull);

        m_st64(m, sp32 + 0x3cu, 0xffffffff00000000ull);
        m_st64(m, sp32 + 0x4cu, 0xff00ffff00000003ull);
        m_st64(m, sp32 + 0x44u, 0ull);
        m_st8(m, sp32 + 0x54u, 0xffu);
        m_st16(m, sp32 + 0x59u, 0u);
        m_st32(m, sp32 + 0x55u, 0u);

        c->x[0] = sp + 0x20ull;
        c->x[1] = (uint64_t)x24;
        t34_call_hle(c, hle_game_01f589e0, 0x01f589e0ull, 0x014a2838ull);
        c->x[0] = sp;
        c->x[1] = 0ull;
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_0152b340, 0x0152b340ull, 0x014a2848ull);
        c->x[0] = sp + 0x28ull;
        c->x[1] = sp;
        t34_call(c, 0x0152b400ull, 0x014a2854ull);

        m_st64(m, sp32 + 0x10u, m_ld64(m, sp32 + 0x60u));
        m_st32(m, sp32 + 0x18u, m_ld32(m, sp32 + 0x68u));
        m_st32(m, sp32 + 0x1cu, 0x3f800000u);
        m_st8(m, sp32 + 0x57u, 1u);
        m_st8(m, sp32 + 0x54u, (uint8_t)m_ld32(m, x24 + 0x18u));

        c->x[0] = sp;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x014a2878ull);
        c->x[0] = (uint64_t)x19;
        c->x[1] = sp + 0x10ull;
        t34_call(c, 0x014a64d0ull, 0x014a2884ull);
        w24     = (uint32_t)c->x[0];
        c->x[0] = sp + 0x28ull;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x014a2890ull);
        c->x[0] = sp + 0x70ull;
        t34_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x014a2898ull);

        w26++;
        if (w26 == 0x50u) {
            hit_cap = 1;
            break;
        }
        if ((m_ld8(m, x20 + (w26 << 5) + 0x1cu) & 1u) == 0u) {
            break;
        }
    }

    if (!hit_cap) {
        c->x[0] = m_ld64(m, g_e60);
        t34_call_hle(c, hle_game_014bd110, 0x014bd110ull, 0x014a28ccull);
    }

    c->x[0]  = (uint64_t)(w24 & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Q8-9. 0x014d9d40 (6i COLD): FieldObjSubEntry::consumeFlagBit8
ACNH_HOT void hle_game_014d9d40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint16_t fl  = m_ld16(m, x0 + 0x44u);
    m_st16(m, x0 + 0x44u, (uint16_t)(fl & 0xfeffu));
    c->x[0] = (uint64_t)((fl >> 8) & 1u);
}

// Q8-10. 0x014da640 (11i COLD): FieldObjSubEntry::tickTimer46
ACNH_HOT void hle_game_014da640(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint16_t t  = m_ld16(m, x0 + 0x46u);
    if (t == 0u) {
        return;
    }
    t--;
    m_st16(m, x0 + 0x46u, t);
    if (t == 0u) {
        m_st16(m, x0 + 0x44u, (uint16_t)(m_ld16(m, x0 + 0x44u) | 0x0200u));
    }
}

// Q8-11. 0x01494d70 (21i COLD, 120-iter loop 1x/f): FieldObjAnimPool::collectActiveMask
ACNH_HOT void hle_game_01494d70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t arr = m_ldp32(m, 0x042e22d0u);
    uint32_t res = 0u;
    for (uint32_t i = 0u; i < 0x78u; i++, arr += 0x28u) {
        float s0 = m_ldf32(m, arr + 0x1cu);
        float s1 = m_ldf32(m, arr + 0x20u);
        if (!(s0 == s1)) {
            res = 1u;
            m_st8(m, x0 + i, 1u);
        }
    }
    c->x[0] = (uint64_t)res;
}

// Q8-12. 0x01494760 (20i COLD): FieldObjMgr::clearUsedAnimSlots
ACNH_HOT void hle_game_01494760(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t x1  = (uint32_t)c->x[1];
    uint32_t x8  = x0 + 0x38cd0u;
    int32_t  lim = (int32_t)m_ld32(m, x8);
    if (lim < 1) {
        return;
    }
    uint32_t base = x0 + 0x278u;
    uint32_t cur  = base;
    for (int64_t i = 0; i < (int64_t)lim; i++, cur += 0xe8u) {
        uint32_t elem = ((uint64_t)i < 0x3e8ull) ? cur : base;
        uint32_t e0   = m_ld8(m, elem + 0xe0u);
        if (e0 != 0xffu) {
            m_st8(m, x1 + e0, 0u);
            lim = (int32_t)m_ld32(m, x8);
        }
    }
}

// Q8-13. 0x014947c0 (18i COLD): FieldObjAnimPool::releaseUnusedSlots
ACNH_HOT void hle_game_014947c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t arr = m_ldp32(m, 0x042e22d0u);
    uint32_t def = m_ldp32(m, 0x042d06b0u);
    for (uint32_t i = 0u; i < 0x78u; i++, arr += 0x28u) {
        if (m_ld8(m, x0 + i) != 0u) {
            uint32_t w11 = m_ld32(m, def + 0u);
            uint32_t w12 = m_ld32(m, def + 4u);
            uint32_t w13 = m_ld32(m, def + 8u);
            m_st32(m, arr + 0x10u, w11);
            m_st64(m, arr + 0x1cu, 0ull);
            m_st32(m, arr + 0x14u, w12);
            m_st32(m, arr + 0x18u, w13);
            m_st64(m, arr + 0x00u, 0ull);
            m_st64(m, arr + 0x08u, 0ull);
        }
    }
}

// Q8-14. 0x0103fb30 (46i, shared by t34/t35/t39/t44/t46): ActorRef::acquireScoped
ACNH_HOT void hle_game_0103fb30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t x19      = (uint32_t)c->x[0];
    uint32_t h_va     = (uint32_t)c->x[1];
    uint32_t x20      = (uint32_t)c->x[2];
    uint32_t w2       = (uint32_t)c->x[3] & 1u;

    m_st64(m, x19 + 0u,   0ull);
    m_st16(m, x19 + 8u,   0x0100u);
    m_st8(m,  x19 + 0xau, 0u);
    m_st8(m,  x19 + 0xbu, (uint8_t)w2);

    uint32_t x21 = m_ldp32(m, 0x042d0de0u);
    uint64_t mgr = m_ld64(m, x21);
    if (mgr == 0ull) {
        m_st8(m, x19 + 9u, 0u);
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = m_ld64(m, (uint32_t)mgr + 0x1c0u);
    c->x[1] = (uint64_t)m_ld32(m, h_va);
    c->x[2] = (uint64_t)w2;
    t34_call_hle(c, hle_game_01062e50, 0x01062e50ull, 0x0103fb7cull);
    m_st64(m, x19, c->x[0]);

    uint32_t tid = m_ld32(m, m_ldp32(m, m_ldp32(m, 0x042d1f90u)) + 0x68u);
    uint64_t thr = t34_get_tls_value(c, tid, 0x0103fb94ull);
    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)thr) + 0x60u);
    uint32_t x22 = m_ldp32(m, x21);
    c->x[0]      = thr;
    t34_call(c, vfn, 0x0103fba4ull);

    if ((int32_t)(uint32_t)c->x[0] >= 0x11) {
        uint32_t w8 = m_ld32(m, x22 + 0x5d0u);
        if (w8 > 4u || (((1u << w8) & 0x1au) == 0u)) {
            m_st8(m, x19 + 9u, 0u);
            uint64_t act = m_ld64(m, x19);
            if (act != 0ull) {
                uint32_t a32 = (uint32_t)act;
                m_st8(m, x19 + 8u, (m_ld32(m, a32 + 0x150u) == 1u) ? 1u : 0u);
                m_st8(m, x19 + 0xau, (uint8_t)((m_ld32(m, a32 + 0x248u) >> 4) & 1u));
            }
            c->x[30] = saved_lr;
            return;
        }
    }

    uint32_t mgr2 = m_ldp32(m, x21);
    uint32_t w9   = m_ld32(m, mgr2 + 0x270u);
    if (w9 != 0xffffffffu && w9 != 1u) {
        if (m_ld64(m, x19) == 0ull) {
            c->x[30] = saved_lr;
            return;
        }
        c->x[0] = m_ld64(m, mgr2 + 0x1c0u);
        c->x[1] = (uint64_t)m_ld32(m, x20);
        c->x[2] = 0ull;
        t34_call_hle(c, hle_game_01062e50, 0x01062e50ull, 0x0103fc40ull);
        uint64_t p_act = c->x[0];
        if (p_act == 0ull) {
            m_st8(m, x19 + 9u, 0u);
            c->x[30] = saved_lr;
            return;
        }
        uint32_t a32 = (uint32_t)m_ld64(m, x19);
        uint32_t p32 = (uint32_t)p_act;
        if (m_ld32(m, a32 + 0x234u) != m_ld32(m, p32 + 0x230u) ||
            m_ld32(m, p32 + 0x24cu) == m_ld32(m, a32 + 0x24cu)) {
            m_st8(m, x19 + 9u, 0u);
            m_st8(m, x19 + 8u, (m_ld32(m, a32 + 0x150u) == 1u) ? 1u : 0u);
            m_st8(m, x19 + 0xau, (uint8_t)((m_ld32(m, a32 + 0x248u) >> 4) & 1u));
            c->x[30] = saved_lr;
            return;
        }
    }

    uint64_t act = m_ld64(m, x19);
    if (act != 0ull) {
        uint32_t a32 = (uint32_t)act;
        m_st8(m, x19 + 8u, (m_ld32(m, a32 + 0x150u) == 1u) ? 1u : 0u);
        m_st8(m, x19 + 0xau, (uint8_t)((m_ld32(m, a32 + 0x248u) >> 4) & 1u));
    }
    c->x[30] = saved_lr;
}

// Q8-15. 0x017f2f00 (7i COLD, 1x/f in PlayerSub P1): LookAtTarget::updateThunk -> 0x017f2c00
ACNH_HOT void hle_game_017f2f00(Cpu *c) {
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;
    c->x[8]           = sp;
    c->x[1]           = 0ull;
    t34_call_hle(c, hle_game_017f2c00, 0x017f2c00ull, 0x017f2f18ull);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Table & Registration (96 PCs: 11 Wave F + 31 Wave G + 29 Wave H + 22 Wave I A2 + 3 Wave J2-A)
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t34_p1_serial_table[] = {
    { 0x02001360u, hle_game_02001360, "game_02001360_ProximityTimer_exec" },
    { 0x020017d0u, hle_game_020017d0, "game_020017d0_ProximityTimer_scanPlayers" },
    { 0x01e6fbf0u, hle_game_01e6fbf0, "game_01e6fbf0_Player_getSpeed" },
    { 0x01e6f860u, hle_game_01e6f860, "game_01e6f860_Player_getPos" },
    { 0x01e66710u, hle_game_01e6f860, "game_01e66710_Player_getPos_thunk" },
    { 0x011981a0u, hle_game_011981a0, "game_011981a0_FieldActor_calcP1Inner" },
    { 0x018d9070u, hle_game_011981a0, "game_018d9070_FieldActor_calcP1Inner_thunk" },
    { 0x014931f0u, hle_game_014931f0, "game_014931f0_FieldObjMgr_calcP1" },
    { 0x014933e0u, hle_game_014933e0, "game_014933e0_FieldObjEntry_calcP1" },
    { 0x01dc63c0u, hle_game_01dc63d0, "game_01dc63c0_PlayerCamVisMgr_calcP1_thunk" },
    { 0x01dc63d0u, hle_game_01dc63d0, "game_01dc63d0_PlayerCamVisMgr_calcP1" },
    // Wave G — Fish P1 COLD pack (7 PCs)
    { 0x01585630u, hle_game_01585630, "game_01585630_Fish_calcP1State" },
    { 0x015866e0u, hle_game_015866e0, "game_015866e0_Fish_getParam" },
    { 0x01585800u, hle_game_01585800, "game_01585800_Fish_updateBobberAction" },
    { 0x01587980u, hle_game_01587980, "game_01587980_Fish_syncRemoteState" },
    { 0x01585970u, hle_game_01585970, "game_01585970_Fish_updateSwimPos" },
    { 0x01586bd0u, hle_game_01586bd0, "game_01586bd0_Fish_checkPlayerBobbers" },
    { 0x01587610u, hle_game_01587610, "game_01587610_Fish_getRemoteFlags" },
    // Wave G — FtrActor P1 + StateMachine pack (7 PCs)
    { 0x015e6020u, hle_game_015e6020, "game_015e6020_FtrActor_calcP1" },
    { 0x02f06750u, hle_game_02f06750, "game_02f06750_StateMachine_changeStateInner" },
    { 0x02f068d0u, hle_game_02f068d0, "game_02f068d0_StateMachine_requestChangeState" },
    { 0x015e6ec0u, hle_game_015e6ec0, "game_015e6ec0_FtrActor_stateInitByFlag" },
    { 0x015ed170u, hle_game_015e6ec0, "game_015ed170_FtrActor_stateInitByFlag_dup" },
    { 0x015e4b80u, hle_game_015e4b80, "game_015e4b80_FtrActor_stateInitConst2" },
    { 0x015e4130u, hle_game_015e4130, "game_015e4130_FtrActor_stateInitByMgr" },
    // Wave G — [p1-sm-top] COLD SM handlers (7 PCs)
    { 0x01892410u, hle_game_01892410, "game_01892410_Insect_smIdleWalk" },
    { 0x018ba980u, hle_game_018ba980, "game_018ba980_Insect_smGroundWait" },
    { 0x018b12a0u, hle_game_018b12a0, "game_018b12a0_Insect_smTileCheck" },
    { 0x01899e70u, hle_game_01899e70, "game_01899e70_Insect_smFlyCycle" },
    { 0x0103eb60u, hle_game_0103eb60, "game_0103eb60_GrowUp_smExec" },
    { 0x0106bc10u, hle_game_0106bc10, "game_0106bc10_EventTrigger_smExec" },
    { 0x0106e160u, hle_game_0106e160, "game_0106e160_TownNews_smExec" },
    // Wave G — Field/Actor helpers (5 PCs)
    { 0x01493070u, hle_game_01493070, "game_01493070_FieldObjMgr_syncModel" },
    { 0x014bd270u, hle_game_014bd270, "game_014bd270_FieldObjMgr_isWinterAnim" },
    { 0x014937b0u, hle_game_014937b0, "game_014937b0_FieldObjEntry_calcP1Sec" },
    { 0x01885a70u, hle_game_01885a70, "game_01885a70_Insect_calcP2Pos" },
    { 0x0149f6e0u, hle_game_0149f6e0, "game_0149f6e0_FieldObjSubMgr_calcP1" },
    // Wave G — P0 Fast-Path pack (5 PCs)
    { 0x0102e370u, hle_game_0102e370, "game_0102e370_Actor_vfn168Thunk" },
    { 0x010262b0u, hle_game_010262b0, "game_010262b0_Actor_setUniformScale" },
    { 0x01dbab20u, hle_game_01dbab20, "game_01dbab20_ModelComp_calcP2_thunk" },
    { 0x010d45c0u, hle_game_010d45c0, "game_010d45c0_JobQueue_submitTask" },
    { 0x010c2a10u, hle_game_010c2a10, "game_010c2a10_AsysParalell_submit" },
    // Wave H — FtrActor vt+0x180 & General P1 COLD pack (7 PCs)
    { 0x015e6eb0u, hle_game_015e6eb0, "game_015e6eb0_FtrActor_smExec_thunk" },
    { 0x01e5a550u, hle_game_01e5a550, "game_01e5a550_PlayerBase_calcP1_thunk" },
    { 0x01047130u, hle_game_01047130, "game_01047130_ModelComp_isAnimReady" },
    { 0x01e712f0u, hle_game_01e712f0, "game_01e712f0_GetActivePlayerId" },
    { 0x01e887f0u, hle_game_01e887f0, "game_01e887f0_CheckPlayerEventFlag" },
    { 0x0149d960u, hle_game_0149d960, "game_0149d960_FieldObjSubMgr_calcP1Main" },
    { 0x01dbb050u, hle_game_01dbb050, "game_01dbb050_PlayerSub_calcP1" },
    // Wave H — Fish P1 COLD callees pack (8 PCs)
    { 0x01587120u, hle_game_01587120, "game_01587120_Fish_checkWaterBounds" },
    { 0x01589920u, hle_game_01589920, "game_01589920_Fish_checkDespawnScare" },
    { 0x01586a90u, hle_game_01586a90, "game_01586a90_Fish_isSwimTimerDone" },
    { 0x01587b60u, hle_game_01587b60, "game_01587b60_Fish_pickRiverTarget" },
    { 0x015883f0u, hle_game_015883f0, "game_015883f0_Fish_pickSeaTarget" },
    { 0x01588d40u, hle_game_01588d40, "game_01588d40_Fish_applyCurrentDrift" },
    { 0x01588db0u, hle_game_01588db0, "game_01588db0_Fish_updateAnimSpeed" },
    { 0x01587340u, hle_game_01587340, "game_01587340_Fish_probeWaterDir" },
    // Wave H — Insect P1 COLD callees pack (7 PCs)
    { 0x01884e20u, hle_game_01884e20, "game_01884e20_Insect_isNetCaught" },
    { 0x01885de0u, hle_game_01885de0, "game_01885de0_Insect_isNotCaptured" },
    { 0x018bb130u, hle_game_018bb130, "game_018bb130_Insect_isPlayerOnUnit" },
    { 0x018b1910u, hle_game_018b1910, "game_018b1910_Insect_checkTileState" },
    { 0x01893d00u, hle_game_01893d00, "game_01893d00_Insect_findPerchTarget" },
    { 0x01893f90u, hle_game_01893f90, "game_01893f90_Insect_findWaterLanding" },
    { 0x0189af60u, hle_game_0189af60, "game_0189af60_Insect_chaseFlyVelY" },
    // Wave H — FieldObjSubMgr P1 COLD callees pack (7 PCs)
    { 0x014be1c0u, hle_game_014be1c0, "game_014be1c0_FieldObjEventBuf_clearAll" },
    { 0x014a1d90u, hle_game_014a1d90, "game_014a1d90_FieldObjSubMgr_pruneOutOfRange" },
    { 0x014a1f70u, hle_game_014a1f70, "game_014a1f70_FieldObjSubMgr_syncActiveEntries" },
    { 0x0149fb00u, hle_game_0149fb00, "game_0149fb00_FieldObjSubMgr_processPendingSpawns" },
    { 0x0149fcd0u, hle_game_0149fcd0, "game_0149fcd0_FieldObjSubMgr_collectPlayerActorIds" },
    { 0x0149fe30u, hle_game_0149fe30, "game_0149fe30_FieldObjSubMgr_tickAllEntries" },
    { 0x0149ff60u, hle_game_0149ff60, "game_0149ff60_FieldObjSubMgr_flushPendingGridOps" },
    // Wave I A2 — PlayerSub P1 (0x01dbb050) hot callees pack (22 PCs)
    { 0x017d1e80u, hle_game_017d1e80, "game_017d1e80_HumanModelComp_preCalcP1" },
    { 0x01032310u, hle_game_01032310, "game_01032310_Comp_isOwnerFlagBit7" },
    { 0x0103fcc0u, hle_game_0103fcc0, "game_0103fcc0_ActorRef_dtorNop" },
    { 0x01034f20u, hle_game_01034f20, "game_01034f20_ActorSpawnArg_dtorNop" },
    { 0x01150650u, hle_game_01150650, "game_01150650_MotionKind_get" },
    { 0x01f589e0u, hle_game_01f589e0, "game_01f589e0_ItemParam_copyAssign" },
    { 0x01f589b0u, hle_game_01f589b0, "game_01f589b0_ItemParam_copyCtor" },
    { 0x01a9d000u, hle_game_01a9d000, "game_01a9d000_ItemInfo_getToolKind" },
    { 0x01a9f670u, hle_game_01a9f670, "game_01a9f670_ItemInfo_getCategory" },
    { 0x017d1e60u, hle_game_017d1e60, "game_017d1e60_HumanModelComp_isAnimPlayingThunk" },
    { 0x01031710u, hle_game_01031710, "game_01031710_ClothComp_setPauseFlag" },
    { 0x010316f0u, hle_game_010316f0, "game_010316f0_ClothComp_isActive" },
    { 0x01dbcd60u, hle_game_01dbcd60, "game_01dbcd60_PlayerSub_getOverrideItem" },
    { 0x01db6da0u, hle_game_01db6da0, "game_01db6da0_PlayerSub_getPlayerIdPtr" },
    { 0x01e76d70u, hle_game_01e76d70, "game_01e76d70_PlayerEventFlag_isFlag2Set" },
    { 0x01f4a810u, hle_game_01f4a810, "game_01f4a810_PlayerSave_getEventFlagByName" },
    { 0x01062e50u, hle_game_01062e50, "game_01062e50_ActorMgr_findByHandle" },
    { 0x0103fa40u, hle_game_0103fa40, "game_0103fa40_ActorRef_acquire" },
    { 0x01034ad0u, hle_game_01034ad0, "game_01034ad0_ActorSpawnArg_ctor" },
    { 0x01dbcfd0u, hle_game_01dbcfd0, "game_01dbcfd0_PlayerSub_updateGroundProbe" },
    { 0x01db8cd0u, hle_game_01db8cd0, "game_01db8cd0_PlayerSub_isEquipFlags45" },
    { 0x0105ce40u, hle_game_0105ce40, "game_0105ce40_PlayerSub_updateSubState" },
    // Wave J2-A — Phase-0 Model/HumanModel/PlayerItemEquip pack (3 PCs)
    { 0x01043de0u, hle_game_01043de0, "game_01043de0_ModelComp_calcPhase0" },
    { 0x017d0b00u, hle_game_017d0b00, "game_017d0b00_HumanModelComp_calcPhase0" },
    { 0x01c647b0u, hle_game_01c647b0, "game_01c647b0_PlayerItemEquip_calcPhase0" },
    // Wave L Task 6b — P0 0x01c655c0 + FieldObjSubMgr/XLink leaves (4 PCs)
    { 0x014d9d60u, hle_game_014d9d60, "game_014d9d60_FieldObjSubEntry_copyAssign" },
    { 0x014d9e20u, hle_game_014d9e20, "game_014d9e20_FieldObjSubEntry_clearFlags44" },
    { 0x02650090u, hle_game_02650090, "game_02650090_XLinkHandle_getEventHandle" },
    { 0x01c655c0u, hle_game_01c655c0, "game_01c655c0_PlayerItemEquip_applyToolTransform" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_M)
    // Wave M M4 — Insect P2/P3 native HLEs (5 PCs)
    { 0x018d9080u, hle_game_018d9080, "game_018d9080_InsectBase_calcP2Common" },
    { 0x01953bd0u, hle_game_01953bd0, "game_01953bd0_InsectActor_getShadowObj" },
    { 0x01953bc0u, hle_game_01953bc0, "game_01953bc0_InsectActor_getShadowScale" },
    { 0x01953ec0u, hle_game_01953ec0, "game_01953ec0_InsectActor_checkDespawnFlag" },
    { 0x01197d10u, hle_game_01197d10, "game_01197d10_InsectComp_getPosPtr" },
#endif
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q8)
    // Wave Q8 — FieldObjSubMgr / ActorRef / LookAt COLD sub-callees (15 PCs)
    { 0x014c0b70u, hle_game_014c0b70, "game_014c0b70_FieldObjEventBuf_hasPendingFlag" },
    { 0x014c0ba0u, hle_game_014c0ba0, "game_014c0ba0_FieldObjEventBuf_clearPendingFlag" },
    { 0x014d8b80u, hle_game_014d8b80, "game_014d8b80_FieldObjSubParam_getByIndex" },
    { 0x014d8bd0u, hle_game_014d8bd0, "game_014d8bd0_FieldObjSubParam_isSpawnableKind" },
    { 0x014ac510u, hle_game_014ac510, "game_014ac510_FieldObjGridBitset_testBit" },
    { 0x014be700u, hle_game_014be700, "game_014be700_FieldObjEventBuf_getDropQueuePtr" },
    { 0x014bd110u, hle_game_014bd110, "game_014bd110_FieldObjEventBuf_resetDropQueue" },
    { 0x014a2740u, hle_game_014a2740, "game_014a2740_FieldObjSubMgr_flushDropQueue" },
    { 0x014d9d40u, hle_game_014d9d40, "game_014d9d40_FieldObjSubEntry_consumeFlagBit8" },
    { 0x014da640u, hle_game_014da640, "game_014da640_FieldObjSubEntry_tickTimer46" },
    { 0x01494d70u, hle_game_01494d70, "game_01494d70_FieldObjAnimPool_collectActiveMask" },
    { 0x01494760u, hle_game_01494760, "game_01494760_FieldObjMgr_clearUsedAnimSlots" },
    { 0x014947c0u, hle_game_014947c0, "game_014947c0_FieldObjAnimPool_releaseUnusedSlots" },
    { 0x0103fb30u, hle_game_0103fb30, "game_0103fb30_ActorRef_acquireScoped" },
    { 0x017f2f00u, hle_game_017f2f00, "game_017f2f00_LookAtTarget_updateThunk" },
#endif
};

const uint32_t g_game_hot_hle_t34_p1_serial_count =
    (uint32_t)(sizeof(g_game_hot_hle_t34_p1_serial_table) /
               sizeof(g_game_hot_hle_t34_p1_serial_table[0]));

const GameHotHleEntry *game_hot_hle_t34_p1_serial_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t34_p1_serial_count;
    }
    return g_game_hot_hle_t34_p1_serial_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t34_p1_serial_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t34_p1_serial_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t34_p1_serial_table[i].guest_pc,
                     g_game_hot_hle_t34_p1_serial_table[i].fn,
                     g_game_hot_hle_t34_p1_serial_table[i].name);
    }
}
#endif
