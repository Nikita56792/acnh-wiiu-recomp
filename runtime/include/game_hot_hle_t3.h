// Native C HLE implementations of Tier-3 ACNH v1.0.0 gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe and Unicorn ARM64 bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-3 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t3_entries(uint32_t *out_count);

// Registers all Tier-3 native gameplay HLEs via hle_override().
void game_hot_hle_t3_register(void);

// ---- Cluster 1: Ultra-hot pure leaf utilities (string, grid coord, transpose)
void hle_game_02990780(Cpu *c);
void hle_game_01568070(Cpu *c);
void hle_game_01568360(Cpu *c);
void hle_game_02ad78f0(Cpu *c);
void hle_game_0171d660(Cpu *c);

// ---- Cluster 2: RTTI dispatch & compact loops
void hle_game_0175cdb0(Cpu *c);
void hle_game_02ad8170(Cpu *c);
void hle_game_0295a1d0(Cpu *c);
void hle_game_02abd050(Cpu *c);

// ---- Cluster 3: g3d Skeleton world matrix & skeletal anim Euler->Mat34 (pure leaf)
void hle_game_02960c30(Cpu *c);
void hle_game_02959320(Cpu *c);

// ---- Cluster 4: Field wind/flow query body
void hle_game_0171dd40(Cpu *c);

// ---- Cluster 5: Frustum/sphere/horizon culling & draw submission (Main #1 + Worker #3)
void hle_game_01761420(Cpu *c);
void hle_game_0166cf30(Cpu *c);

// ---- Cluster 6: Worker hotspots (2D dirty-bitset copy/clear + ui2d Pane::CalculateMtx)
void hle_game_0152d260(Cpu *c);
void hle_game_0292edc0(Cpu *c);

#ifdef __cplusplus
}
#endif
