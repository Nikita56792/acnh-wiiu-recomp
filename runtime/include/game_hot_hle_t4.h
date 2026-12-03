// Native C HLE implementations of Tier-4 ACNH v1.0.0 gameplay & worker hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe and Unicorn ARM64 bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-4 native gameplay & worker HLE entries.
const GameHotHleEntry *game_hot_hle_t4_entries(uint32_t *out_count);

// Registers all Tier-4 native gameplay & worker HLEs via hle_override().
void game_hot_hle_t4_register(void);

// ---- Cluster 1: Ultra-hot tiny leaf getters & per-core TLS slot setter
void hle_game_029c4870(Cpu *c);
void hle_game_02904810(Cpu *c);
void hle_game_029dad00(Cpu *c);
void hle_game_02ce2d80(Cpu *c);
void hle_game_010019c0(Cpu *c);
void hle_game_02b41700(Cpu *c);

// ---- Cluster 2: 3D Frustum, AABB/OBB, and world curvature FP math
void hle_game_02aa3e80(Cpu *c);
void hle_game_02a39990(Cpu *c);
void hle_game_0173ca90(Cpu *c);
void hle_game_0173f7b0(Cpu *c);

// ---- Cluster 3: Occlusion clipper & UI2D world matrix accumulation
void hle_game_02aa6f60(Cpu *c);
void hle_game_02d5cf30(Cpu *c);

// ---- Cluster 4: Worker thread hotspots (PCM unpack/queue, task loop, SDK audio pool status)
void hle_game_0201e810(Cpu *c);
void hle_game_031fff60(Cpu *c);
void hle_game_05149d30(Cpu *c);

#ifdef __cplusplus
}
#endif
