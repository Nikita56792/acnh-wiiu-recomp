// Native C HLE implementations of Tier-6 ACNH v1.0.0 heavy-compute gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe (with PPC750CL Paired Singles fast paths)
// and Unicorn ARM64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-6 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t6_entries(uint32_t *out_count);

// Registers all Tier-6 native gameplay HLEs via hle_override().
void game_hot_hle_t6_register(void);

// ---- 1. Field .pbc 4-corner ground-attribute sampler (109 insns + inlined 0x01181cd0, 0x0152b5a0, 4x 0x0118b570, 4x 0x0118b5e0)
void hle_game_01162ab0(Cpu *c);

// ---- 2. Ground-attribute lookup (40 insns + inlined 0x0152b280, 0x0156d800 tree, 0x01880740)
void hle_game_0118b5e0(Cpu *c);

// ---- 3. Ground-attribute overlay lookup (28 insns + inlined 0x01880740)
void hle_game_0118b570(Cpu *c);

// ---- 4. Phive rigid-body / bone transform & AABB updater (822 insns, 195 FP/SIMD + inlined 0x02a3bbb0, 0x02f833f0, 0x03082980, 0x02a01070)
void hle_game_02f5fe70(Cpu *c);

// ---- 5. Insect/actor 2x2 tile-area walkability check (186 insns + inlined 15x 0x152*/0x1f58* helpers + native 0x01162ab0)
void hle_game_019f0c80(Cpu *c);

// ---- 6. Field .pbc grid-area tile & neighbor updater (631 insns + inlined 0x152* iterator/coord helpers)
void hle_game_01173690(Cpu *c);

// ---- 7. g3d::AnimCurveObj::Eval (76 insns, 21 FP/SIMD)
void hle_game_0294fa50(Cpu *c);

// ---- 8. 3D audio/camera distance & projection calculator (201 insns + inlined 172-insn 0x0204c730 + 0x0298b440 + 0x0298b4b0 = 426 insns pure leaf!)
void hle_game_0204c9e0(Cpu *c);

#ifdef __cplusplus
}
#endif
