// Native C HLE implementations of Tier-2 ACNH v1.0.0 gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe and Unicorn ARM64 bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-2 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t2_entries(uint32_t *out_count);

// Registers all Tier-2 native gameplay HLEs via hle_override().
void game_hot_hle_t2_register(void);

// ---- Cluster 1: Trivial / Ultra-Hot Leaf Functions
void hle_game_0102cfd0(Cpu *c);
void hle_game_0266a2c0(Cpu *c);

// ---- Cluster 2: Field Bounds & Bitset Query (full inlined 6-callee cluster)
void hle_game_017b0230(Cpu *c);

// ---- Cluster 3: Matrix34 & Matrix44 Inverse Core
void hle_game_01058f00(Cpu *c);
void hle_game_029a8a10(Cpu *c);

// ---- Cluster 4: Shadow Frustum & Cascade Ortho Projection
void hle_game_02aa5890(Cpu *c);
void hle_game_02aa3890(Cpu *c);
void hle_game_02aa8e10(Cpu *c);
void hle_game_02aa3570(Cpu *c);

// ---- Cluster 5: View Frustum Culling Plane & AABB Builder
void hle_game_02a3a3f0(Cpu *c);

// ---- Cluster 6: Viewport Orientation Transform & Apply
void hle_game_029a9a80(Cpu *c);
void hle_game_029a9960(Cpu *c);

#ifdef __cplusplus
}
#endif
