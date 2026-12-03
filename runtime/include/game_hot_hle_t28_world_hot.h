// Native C HLE implementations of Tier-28 (W29) ACNH v1.0.0 World/Island
// Hotspot HLE Pack — 12 registered PCs:
//
//   1. 0x01fe5dc0: Scene::calc orchestrator (101i, 5.56% self / 7.34% incl — direct C calls to
//                  hle_game_02f06900, hle_game_01794d70, hle_game_0104a1d0, hle_game_015652a0,
//                  hle_game_01794dc0, and tail-call hle_game_0152fef0)
//   2. 0x02ae7b00: gsys::Model::setFlag258 (2i pure leaf, 0.68% self)
//   3. 0x010317d0: ClothComponent::getParam10 (6i pure leaf, 0.89% self)
//   4. 0x01044c70: ModelComponent::vfn_1b8 (35i, 4.41% incl — direct tail-call hle_game_02ab7f90,
//                  guest_call for vfn_1c0 so acnh_perf_hooks 0x01044d00 intercepts)
//   5. 0x01f41b80: LockGuard::unlockPair (16i, 0.65% PC)
//   6. 0x01047660: Frustum::isSphereInside (94i pure FP leaf, 0.35% PC)
//   7. 0x0149a930: FieldObj::updateTimerAndDrift (94i, 0.74% self)
//   8. 0x011889b0: FieldGrid::queryRegion (72i, 0.30% self — direct hle_game_015685d0,
//                  inlines all 8 iterator/ctor/dtor leaves)
//   9. 0x01175600: FieldCol::queryEdgeWall2 (184i, 0.57% self — inlines 0x0152b4c0 & 0x01186c60,
//                  direct hle_game_01176b10)
//  10. 0x01172c60: FieldCol::getGroundHeight (257i, 0.43% self — direct hle_game_0152b280 /
//                  01172b00 / 0101adc0, inlines 0x0152b4c0 / 0x0118ba40 / 0x0101a480 / 0x0101aee0 /
//                  0x0152b400, skips 1i no-op 0x0152b3e0)
//  11. 0x01760550: WorldField::bindAndDraw (200i, 0.40% self / 0.59% PC — inlines 0x0175e250,
//                  direct hle_game_01661000)
//  12. 0x01748120: WorldField::stageUniformBlocks (301i, 0.44% Island / 0.85% Title — direct
//                  hle_game_029dab90 & hle_game_029daa30)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// ZERO 64-bit atomics, ZERO __thread/TLS, pure replacement HLEs (ZERO own-PC fallback),
// and Unicorn AArch64 0-ULP bit-exact differential verified across ALL 12 PCs.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T28_WORLD_HOT_ADDRS \
    0x01fe5dc0u, 0x02ae7b00u, 0x010317d0u, 0x01044c70u, \
    0x01f41b80u, 0x01047660u, 0x0149a930u, 0x011889b0u, \
    0x01175600u, 0x01172c60u, 0x01760550u, 0x01748120u

// Exported static table & count of all Tier-28 World/Island Hotspot HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t28_world_hot_table[];
extern const uint32_t        g_game_hot_hle_t28_world_hot_count;

// Returns static table of all Tier-28 World/Island Hotspot HLE entries.
const GameHotHleEntry *game_hot_hle_t28_world_hot_entries(uint32_t *out_count);

// Registers all Tier-28 World/Island Hotspot HLEs via hle_override().
void game_hot_hle_t28_world_hot_register(void);

// Tier-28 World/Island Hotspot HLE functions
void hle_game_01fe5dc0(Cpu *c);
void hle_game_02ae7b00(Cpu *c);
void hle_game_010317d0(Cpu *c);
void hle_game_01044c70(Cpu *c);
void hle_game_01f41b80(Cpu *c);
void hle_game_01047660(Cpu *c);
void hle_game_0149a930(Cpu *c);
void hle_game_011889b0(Cpu *c);
void hle_game_01175600(Cpu *c);
void hle_game_01172c60(Cpu *c);
void hle_game_01760550(Cpu *c);
void hle_game_01748120(Cpu *c);

#ifdef __cplusplus
}
#endif
