// Native C HLE implementations of Tier-7 ACNH v1.0.0 pure-3D island gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe (with PPC750CL Paired Singles fast paths)
// and Unicorn ARM64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-7 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t7_entries(uint32_t *out_count);

// Registers all Tier-7 native gameplay HLEs via hle_override().
void game_hot_hle_t7_register(void);

// ---- 1. Field item/tile visibility & dirty-bitset manager (369 insns + inlined 2304x popcount 0x0298b590 & 0x152b* helpers)
void hle_game_01493dc0(Cpu *c);

// ---- 2. VFX/Ptcl pass draw submission & 4x4 matrix transpose (275 insns, NEON transpose + TLS core dispatch)
void hle_game_02b52790(Cpu *c);

// ---- 3. Ptcl Emitter CalcEmitter (633 insns, 208 FP/SIMD: NEON 3x3 inverse + frecpe/frecps + inlined 0x028cfb70/cff30/cfd10/d0810)
void hle_game_028d7d70(Cpu *c);

// ---- 4. World tile rotated grid projection (80 insns, 25 FP/SIMD + inlined 0x020bbf50 & 0x0156c270 + native sinf/cosf = pure leaf!)
void hle_game_020bf820(Cpu *c);

// ---- 5. Field grid AABB/region converter (63 insns, 27 FP/SIMD + ALL 11 callees inlined = pure leaf!)
void hle_game_015685d0(Cpu *c);

// ---- 6. Audio/resource pool free-list sweep & CS sync (79 insns + inlined 0x02967c40 & 0x02967dd0)
void hle_game_017610f0(Cpu *c);

// ---- 7. VFX/Ptcl camera/view matrix & draw-state setup (171 insns, 52 FP/SIMD, NEON 4x4 transpose)
void hle_game_02b52cd0(Cpu *c);

// ---- 8. Model/draw-list visibility culling & atomic draw-queue builder (240 insns + inlined 0x02ab8460)
void hle_game_02af9640(Cpu *c);

#ifdef __cplusplus
}
#endif
