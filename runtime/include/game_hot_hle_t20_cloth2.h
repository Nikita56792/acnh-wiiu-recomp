// Native C HLE implementations of Tier-20 Havok Cloth & Phive leaves:
//   - 0x0311ed90: hclSimulateOperator::operate thunk
//   - 0x02f86e40: Havok TLS getter
//   - 0x03124910: hclSimulateOperator::solve (direct-C constraint & collision chain + native buffer)
//   - 0x031877e0: hclSimulateOperator::integrate (Verlet SIMD loop + native buffer fast path)
//   - 0x03126500: hclSimulateOperator capsule & tri/edge-sample collider (+ native buffer fast path)
//   - 0x030a94a0: hclLocalRangeConstraintSet::solve (inlines 0x030a9d20..0x030ac4a0 + native buffer)
//   - 0x03126070: hclSimulateOperator::collide (bridges 0x03124910 -> 0x03125c50 in direct C)
//   - 0x03125c50: hclSimulateOperator::collideCollidables (bridges 0x03126070 -> 0x03126500 in direct C)
//   - 0x02f5fa00: PhiveCloth update wrapper
//   - 0x02f61700: PhiveCloth bone transform output leaf
//   - 0x02f49e80: Phive bone constraint driver cache leaf
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t17_cloth.h"

#ifdef __cplusplus
extern "C" {
#endif

const GameHotHleEntry *game_hot_hle_t20_cloth2_entries(uint32_t *out_count);
void game_hot_hle_t20_cloth2_register(void);

void hle_game_0311ed90(Cpu *c);
void hle_game_02f86e40(Cpu *c);

void hle_game_03124910(Cpu *c);
void hle_game_03124910_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_031877e0(Cpu *c);
void hle_game_031877e0_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_03126500(Cpu *c);
void hle_game_03126500_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_030a94a0(Cpu *c);
void hle_game_030a94a0_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_03126070(Cpu *c);
void hle_game_03126070_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_03125c50(Cpu *c);
void hle_game_03125c50_nb(Cpu *c, ClothNativeBuf *nb);

void hle_game_02f5fa00(Cpu *c);
void hle_game_02f61700(Cpu *c);
void hle_game_02f49e80(Cpu *c);

#ifdef __cplusplus
}
#endif
