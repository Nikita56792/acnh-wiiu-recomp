// Native C HLE implementations of Tier-26 (W27C) ACNH v1.0.0 True Outdoor Island
// (`ISLAND_DAY1`) Hotspots — 20 primary functions + 6 vtable thunks = 26 registered PCs:
//
// Cluster A — Top Island Micro-Leaves & Camera/World Hot Helpers:
//   1. 0x02c3b850: Global singleton getter (4 insns, 0.49-0.60% PC, pure leaf)
//   2. 0x02c49140: Global singleton getter (4 insns, 0.25-0.50% PC, pure leaf)
//   3. 0x0152c9e0: FieldPos iterator ptr +0x10 (2 insns, 0.50-0.70% PC, pure leaf)
//   4. 0x01660e60: Constant true predicate (2 insns, 0.50% PC, pure leaf)
//   5. 0x02afa1c0: Draw-sort key comparator (6 insns, 0.50% PC, pure leaf)
//   6. 0x02b25fb0: gsys::Light::calcFadeFactor (12 insns, 0.50% PC, pure leaf)
//   7. 0x0101adc0: FieldObj::ShapeBase::dtor (13 insns, 0.40-0.60% PC, pure leaf)
//   8. 0x02c75760: sead::Camera::updateMatrix snapshot (37 insns, 0.35-0.80% self)
//
// Cluster B — Island Actor / Phase-1 / Event / Allocator Workhorses:
//   9. 0x01885950: FieldActor/Critter::calcPhase1State (54 insns, 0.21 ms p1prof, COLD main_p2)
//                  + 6 standalone 1-insn `b 0x01885950` thunks:
//                  0x01895560, 0x01897150, 0x0189b800, 0x018a3350, 0x018be3b0, 0x018c5f30
//  10. 0x01793d00: WorldMgr::dispatchListeners (57 insns, 0.32-0.40% self, ldarb-free fast path)
//  11. 0x0176c880: EventMgr::notifyList (58 insns, 0.50-1.15% PC, ldarb-free fast path)
//  12. 0x017c24a0: Actor::checkPlayerFieldDist (61 insns, 0.34% self, direct HLE calls)
//  13. 0x02f94330: hkThreadMemory::deallocate (70 insns, 0.24-0.60% PC)
//  14. 0x01071570: XLinkComponent::calcPhase2 (80 insns, 0.40% PC)
//  15. 0x01c8e460: Npc::checkLookTarget (112 insns, 0.44% self, direct hle_game_01c8e620)
//
// Cluster C — Heavy Island Terrain / FieldCol / gsys Render & Skeletal Blend Workhorses:
//  16. 0x02b001d0: gsys::ModelScene::setupViewUniforms (162 insns, 0.37% self)
//  17. 0x01176b10: FieldCol::queryQuadTwoTris (182 insns, 0.40-0.50% self)
//  18. 0x02b50b30: gsys::ShadowMap::buildViewUBO (198 insns, 0.50% self)
//  19. 0x02abd170: gsys::ModelAnimation::calcSkeletalBlend (292 insns, 0.30-0.60% self)
//  20. 0x0115eb20: FieldCol::solveWallSlide (474 insns, 0.30-0.50% self, 0x0115f290 callee)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// ZERO 64-bit atomics, ZERO __thread/TLS, pure replacement HLEs (ZERO own-PC fallback),
// and Unicorn AArch64 0-ULP bit-exact differential verified across ALL 26 PCs.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T26_ISLAND_HOT_ADDRS \
    0x02c3b850u, 0x02c49140u, 0x0152c9e0u, 0x01660e60u, \
    0x02afa1c0u, 0x02b25fb0u, 0x0101adc0u, 0x02c75760u, \
    0x01885950u, 0x01895560u, 0x01897150u, 0x0189b800u, \
    0x018a3350u, 0x018be3b0u, 0x018c5f30u, \
    0x01793d00u, 0x0176c880u, 0x017c24a0u, 0x02f94330u, \
    0x01071570u, 0x01c8e460u, 0x02b001d0u, 0x01176b10u, \
    0x02b50b30u, 0x02abd170u, 0x0115eb20u

// Exported static table & count of all Tier-26 Island hot native HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t26_island_hot_table[];
extern const uint32_t        g_game_hot_hle_t26_island_hot_count;

// Returns static table of all Tier-26 Island hot native HLE entries.
const GameHotHleEntry *game_hot_hle_t26_island_hot_entries(uint32_t *out_count);

// Registers all Tier-26 Island hot native HLEs via hle_override().
void game_hot_hle_t26_island_hot_register(void);

// Cluster A — Micro-Leaves & Camera/World Helpers
void hle_game_02c3b850(Cpu *c);
void hle_game_02c49140(Cpu *c);
void hle_game_0152c9e0(Cpu *c);
void hle_game_01660e60(Cpu *c);
void hle_game_02afa1c0(Cpu *c);
void hle_game_02b25fb0(Cpu *c);
void hle_game_0101adc0(Cpu *c);
void hle_game_02c75760(Cpu *c);

// Cluster B — Island Actor / P1 / Event / Allocator Workhorses
void hle_game_01885950(Cpu *c);
void hle_game_01793d00(Cpu *c);
void hle_game_0176c880(Cpu *c);
void hle_game_017c24a0(Cpu *c);
void hle_game_02f94330(Cpu *c);
void hle_game_01071570(Cpu *c);
void hle_game_01c8e460(Cpu *c);

// Cluster C — Island Terrain / FieldCol / gsys Render & Skeletal Blend Workhorses
void hle_game_02b001d0(Cpu *c);
void hle_game_01176b10(Cpu *c);
void hle_game_02b50b30(Cpu *c);
void hle_game_02abd170(Cpu *c);
void hle_game_0115eb20(Cpu *c);

#ifdef __cplusplus
}
#endif
