// Native C HLE implementations of Tier-27 (W28) ACNH v1.0.0 Cold-RPL Monsters
// & Top Pure Leaf HLE Pack — 24 registered PCs:
//
// Group A — Top Pure Micro-Leaves, Wrapper & Havok Leaves (12 functions):
//   1. 0x02abd160: gsys::ModelAnimation::calcSkeletalBlend flag wrapper (4i -> direct tail-call hle_game_02abd170)
//   2. 0x02990780: sead::BufferedSafeStringBase::assureTerminationImpl_ (5i, pure leaf, 1.57% Island / 1.49% Title)
//   3. 0x0298b400: sead::Mathf::atanIdx LUT (15i, pure leaf, 1.08% Island)
//   4. 0x029da180: agl::TextureFormat pixel-size table lookup (5i, pure leaf, 0.87% Island / 1.38% Title)
//   5. 0x01f59280: ItemId check thunk (1i -> inlined 0x014d7bf0 -> 0x01f58a10 -> 0x01ab4420, ZERO calls!)
//   6. 0x02c4cda0: sead/App table entry lookup (13i, pure leaf, 0.52% Island / 0.67% Title)
//   7. 0x0173cbd0: World curvature cylinder unbend (79i, pure FP math + native atan2f/cosf)
//   8. 0x01f2c420: Lock/unlock guard helper (36i, inlines 0x01f41b60 fast-path)
//   9. 0x0118f700: BCSV/FieldParam bit lookup (83i, inlines 0x0118f070 + 7 leaf getters -> ZERO calls!)
//  10. 0x03084330: hclClothState::updateAabb (91i, direct HLE monitor calls + pure SIMD AABB loop)
//  11. 0x030b59a0: hclStretchLinkConstraintSet::solve (72i, exact ARM64 frsqrte/frsqrts + direct HLE monitor calls)
//  12. 0x030a31b0: hclTransformSet::applyToParticles (96i, direct HLE monitor calls + pure SIMD transform loop)
//
// Group B — COLD RPL Monsters (`main_p0..8`, 12 functions):
//  13. 0x01794d20: WorldMgr::calcAllSubsystems (17i, main_p1, 4.60% incl = 2.2 ms Island)
//  14. 0x01055e20: StateMachine/Action cleanup loop (109i, main_p0, 0.64% Island / 0.80% Title)
//  15. 0x011743b0: FieldCol::queryEdgeWall (179i, main_p0, direct hle_game_01176b10)
//  16. 0x011758e0: FieldCol::queryCornerNW (289i, main_p0, direct hle_game_01176b10)
//  17. 0x01175d70: FieldCol::queryCornerSW (290i, main_p0, direct hle_game_01176b10)
//  18. 0x01176200: FieldCol::queryCornerSE (288i, main_p0, direct hle_game_01176b10)
//  19. 0x01176680: FieldCol::queryCornerNE (289i, main_p0, direct hle_game_01176b10)
//  20. 0x02f5e6d0: phive::ClothComponent::setup (358i, main_p8, direct hle_game_0311cc80)
//  21. 0x02b4c7c0: gsys::ModelScene::commitRenderState (451i, main_p7, ldarb-free, 1.41% self / 3.92% incl Title)
//  22. 0x02b4e5b0: gsys::ModelScene empty callback leaf (1i `ret`)
//  23. 0x0149aab0: FieldObj::submitDraw (200i, ldarb-free, 0.67% Island / 0.94% Title)
//  24. 0x02ae7b10: gsys::Model::applyShaderAndDraw (223i, direct hle_game_02adc4e0, 0.49% Island / 0.65% Title)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// ZERO 64-bit atomics, ZERO __thread/TLS, pure replacement HLEs (ZERO own-PC fallback),
// and Unicorn AArch64 0-ULP bit-exact differential verified across ALL 24 PCs.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T27_COLD_LEAVES_ADDRS \
    0x02abd160u, 0x02990780u, 0x0298b400u, 0x029da180u, \
    0x01f59280u, 0x02c4cda0u, 0x0173cbd0u, 0x01f2c420u, \
    0x0118f700u, 0x03084330u, 0x030b59a0u, 0x030a31b0u, \
    0x01794d20u, 0x01055e20u, 0x011743b0u, 0x011758e0u, \
    0x01175d70u, 0x01176200u, 0x01176680u, 0x02f5e6d0u, \
    0x02b4c7c0u, 0x02b4e5b0u, 0x0149aab0u, 0x02ae7b10u

// Exported static table & count of all Tier-27 Cold-RPL & Pure Leaf HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t27_cold_leaves_table[];
extern const uint32_t        g_game_hot_hle_t27_cold_leaves_count;

// Returns static table of all Tier-27 Cold-RPL & Pure Leaf HLE entries.
const GameHotHleEntry *game_hot_hle_t27_cold_leaves_entries(uint32_t *out_count);

// Registers all Tier-27 Cold-RPL & Pure Leaf HLEs via hle_override().
void game_hot_hle_t27_cold_leaves_register(void);

// Group A — Micro-Leaves, Wrapper & Havok Leaves
void hle_game_02abd160(Cpu *c);
void hle_game_t27_02990780(Cpu *c);
void hle_game_0298b400(Cpu *c);
void hle_game_029da180(Cpu *c);
void hle_game_01f59280(Cpu *c);
void hle_game_02c4cda0(Cpu *c);
void hle_game_0173cbd0(Cpu *c);
void hle_game_01f2c420(Cpu *c);
void hle_game_0118f700(Cpu *c);
void hle_game_03084330(Cpu *c);
void hle_game_030b59a0(Cpu *c);
void hle_game_030a31b0(Cpu *c);

// Group B — COLD RPL Monsters
void hle_game_01794d20(Cpu *c);
void hle_game_01055e20(Cpu *c);
void hle_game_011743b0(Cpu *c);
void hle_game_011758e0(Cpu *c);
void hle_game_01175d70(Cpu *c);
void hle_game_01176200(Cpu *c);
void hle_game_01176680(Cpu *c);
void hle_game_02f5e6d0(Cpu *c);
void hle_game_02b4c7c0(Cpu *c);
void hle_game_02b4e5b0(Cpu *c);
void hle_game_0149aab0(Cpu *c);
void hle_game_02ae7b10(Cpu *c);

#ifdef __cplusplus
}
#endif
