// Native C HLE implementations of Tier-9A ACNH v1.0.0 dense-island math/SIMD & worker hotspots.
// 100% Big-Endian PPC32 (Wii U Espresso) safe and Unicorn ARM64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns static table of all Tier-9A native gameplay HLE entries.
const GameHotHleEntry *game_hot_hle_t9_entries(uint32_t *out_count);

// Registers all Tier-9A native gameplay HLEs via hle_override().
void game_hot_hle_t9_register(void);

// ---- 1. nn::vfx::ViewParam::Set (548 insns, 453 NEON, 0 BL, 0 BLR, pure leaf!)
void hle_game_02b54cb0(Cpu *c);

// ---- 2. agl::sdw::DepthShadow LiSPSM frustum/cascade math (751 insns, direct T2 0x029a8a10 + 0x01058f00)
void hle_game_02aa8250(Cpu *c);

// ---- 3. Atmospheric Rayleigh/Mie sky scattering (541 insns, 376 FP-SIMD; exported for perf hook wrapping)
void hle_game_0178e580(Cpu *c);

// ---- 4. sead::Projection::doUpdateDeviceMatrix (101 insns, pure leaf)
void hle_game_029a6f70(Cpu *c);

// ---- 5. sead::Projection::updateMatrixImpl_ (28 insns, direct fast-path to hle_game_029a6f70)
void hle_game_029a6c70(Cpu *c);

// ---- 6. VolumetricEffect AABB/SpotLight distance math (249 insns, 131 FP-SIMD, 0 BLR)
void hle_game_0179d920(Cpu *c);

// ---- 7. Field .pbc 4-corner ground-attribute bitmask query (70 insns, direct T6 hle_game_01162ab0)
void hle_game_01163250(Cpu *c);

// ---- 8. State validity pure leaf (11 insns, 3,711 call sites)
void hle_game_01da4020(Cpu *c);

// ---- 9. Village/field struct table lookup (24 insns + inlined 0x01eecf20/0x01f2d1a0/0x01f2d1b0)
void hle_game_01ef8150(Cpu *c);

// ---- 10. mc::JobDelegate::invoke (15 insns, 1 BLR, up to 13.7% worker CPU)
void hle_game_03201100(Cpu *c);

// ---- 11. nn::vfx::Emitter SIMD particle spawn & initializer (1,496 insns, 439 FP-SIMD)
void hle_game_028d9d00(Cpu *c);

#ifdef __cplusplus
}
#endif
