// Native C HLE implementations of Tier-5 ACNH v1.0.0 heavy-compute gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe (with PPC750CL Paired Singles fast paths)
// and Unicorn ARM64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-5 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t5_entries(uint32_t *out_count);

// Registers all Tier-5 native gameplay HLEs via hle_override().
void game_hot_hle_t5_register(void);

// ---- #6 hottest: g3d SkeletonObj matrix palette packing (102 insns, 31 SIMD/FP)
void hle_game_02963080(Cpu *c);

// ---- #40: Occlusion polygon plane clipper (199 insns + inlined 43-insn 0x029aa3b0 -> pure leaf!)
void hle_game_02aa72f0(Cpu *c);

// ---- #2 hottest: BCSV hot table search loop (201 insns + inlined BCSV helpers -> pure leaf!)
void hle_game_01202000(Cpu *c);

// ---- #1 hottest: Field wind/foliage math + 2x NEON 3x3 matrix inverse (707 insns, 359 SIMD/FP!)
void hle_game_0171abb0(Cpu *c);

// ---- #36: LiSPSM / software occlusion 4x4 matrix builder (916 insns, 574 SIMD/FP!)
void hle_game_02aa4a40(Cpu *c);

// ---- #3 hottest: nn::vfx particle update loop + 11 inlined memcpys (737 insns, 127 SIMD/FP!)
void hle_game_028d8760(Cpu *c);

#ifdef __cplusplus
}
#endif
