// Native C HLE implementations of Tier-1 ACNH v1.0.0 gameplay hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe and Unicorn ARM64 bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GameHotHleEntry {
    uint32_t    guest_pc;
    GuestFn     fn;
    const char *name;
} GameHotHleEntry;

// Returns static table of all Tier-1 native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_entries(uint32_t *out_count);

// Registers all Tier-1 native gameplay HLEs via hle_override().
void game_hot_hle_register(void);

// ---- Cluster 1: Render/draw slot setter + dirty bitmask OR (12 insns)
void hle_game_02ad53c0(Cpu *c);

// ---- Cluster 2: Field grid coordinate clamp & LOD shift
void hle_game_0171d710(Cpu *c);
void hle_game_015680b0(Cpu *c);
void hle_game_01713e20(Cpu *c);

// ---- Cluster 3: Phive skeleton/bone pose & dirty-flag propagation
void hle_game_02f56a10(Cpu *c);
void hle_game_02a01070(Cpu *c);
void hle_game_02f469c0(Cpu *c);
void hle_game_02f46d20(Cpu *c);
void hle_game_02f57b20(Cpu *c);
void hle_game_02f577f0(Cpu *c);
void hle_game_02f57ed0(Cpu *c);
void hle_game_02f57fe0(Cpu *c);

// ---- Cluster 4: Field wind/flow 2D grid solver
void hle_game_0172a300(Cpu *c);
void hle_game_01728800(Cpu *c);

// ---- Cluster 5: BCSV row index & GrowUp flag test-and-clear
void hle_game_02665ea0(Cpu *c);
void hle_game_01ab8d30(Cpu *c);

// ---- Cluster 6 (Bonus): Field query wrapper & bounding sphere/AABB updater
void hle_game_0171dcd0(Cpu *c);
void hle_game_02963b30(Cpu *c);
void hle_game_02965680(Cpu *c);
void hle_game_029659b0(Cpu *c);
void hle_game_02ad9310(Cpu *c);

// ============================================================================
// Tier-8 Native C HLEs (game_hot_hle_t8.c): live ACNH_CPUPROF Airport & Island hotspots
// ============================================================================
#define GAME_HOT_HLE_T8_ADDRS \
    0x0172c120u, 0x0295a910u, 0x0295bf10u, 0x0294ef60u, \
    0x02ad9910u, 0x0295d330u, 0x010d3d80u, 0x0176c7a0u, \
    0x02f57270u, 0x02f57750u, 0x01172b00u, 0x01172740u

const GameHotHleEntry *game_hot_hle_t8_entries(uint32_t *out_count);
void game_hot_hle_t8_register(void);

void hle_game_0172c120(Cpu *c); // Field wind-field 2D bilinear grid sampler (10.7-11.3% Island PC, pure leaf)
void hle_game_0295a910(Cpu *c); // g3d::SkeletalAnimObj per-bone Euler->basis blend (6.3% Airport PC)
void hle_game_0295bf10(Cpu *c); // g3d::SkeletalAnimObj bone basis orthonormalizer (2.3% Airport PC, pure leaf)
void hle_game_0294ef60(Cpu *c); // g3d::AnimCurve keyframe U8 table search (3.7% Airport PC, pure leaf)
void hle_game_02ad9910(Cpu *c); // 2-slot RTTI isDerivedFrom check (2.9% Airport PC)
void hle_game_0295d330(Cpu *c); // g3d::ModelObj member-fn-ptr dispatch + flag |= 4 (2.3% Airport self)
void hle_game_010d3d80(Cpu *c); // Atomic fetch-add thread barrier/latch (2.2-3.5% Island/Airport/Workers)
void hle_game_0176c7a0(Cpu *c); // Intrusive list walk + RTTI + vtable[+0xe0] dispatch (1.5% Airport self)
void hle_game_02f57270(Cpu *c); // Phive bone Mat44->Quat+Pos (+ inlined 0x02a3bbb0, 2.7% Airport self)
void hle_game_02f57750(Cpu *c); // Phive skeleton pose sync loop (1.3% Airport self)
void hle_game_01172b00(Cpu *c); // Terrain triangle plane builder (+ inlined 0x0101a350, 1.4% self)
void hle_game_01172740(Cpu *c); // Terrain height & material query (+ inlined helpers, 1.2% self)

#ifdef __cplusplus
}
#endif
