// Native C HLE implementations of Tier-11 ACNH v1.0.0 Pure-Leaf & cMainScene hotspots.
//   - 0x029a5230: sead::LookAtCamera::doUpdateMatrix (139 insns / 70 FP, IEEE-754 sqrtf)
//   - 0x02ad76c0: gsys::ModelUnit 3x4->4x4 transpose + scale store (36 insns pure leaf, raw BE words)
//   - 0x029a7800: sead::OrthoProjection::doUpdateMatrixImpl_ (39 insns pure leaf)
//   - 0x028d92f0: nn::vfx Ptcl emitter color/param updater (185 insns + inlined 0x028cfe00/0x028cfd80 pure leaf)
//   - 0x014de3a0: Double-buffered 9 KiB (0x2400) field-grid flip (17 insns, bit-exact zero-skip fast path)
//   - 0x019f0730: 2x2 tile-area clearance & item-layer check (105 insns, direct T9 hle_game_01163250)
//   - 0x019f2ad0: 4-corner ground-attribute water/special check (58 insns, direct T6 hle_game_01162ab0)
//   - 0x031ff0e0: JobPool barrier spin-wait drainer (96 insns, inlined peek/checks + wiiu_thread_yield)
//   - 0x0152fef0: ItemLayerCacheUpdate (105 insns, inlined 50x 0x01565070/0x0154f3b0 + 0x029904f0)
//
// Note: 0x029daa30 (agl::UniformBlock::setUniform) is ALREADY implemented & optimized in
// runtime/core/loader.c (hook_agl_set_uniform / hle_agl_set_uniform) and is intentionally NOT
// duplicated or clobbered here.
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// and Unicorn AArch64 0-ULP bit-exact differential verified across all 9 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T11_ADDRS \
    0x029a5230u, 0x02ad76c0u, 0x029a7800u, 0x028d92f0u, \
    0x014de3a0u, 0x019f0730u, 0x019f2ad0u, 0x031ff0e0u, \
    0x0152fef0u

// Returns static table of all Tier-11 native HLE entries.
const GameHotHleEntry *game_hot_hle_t11_entries(uint32_t *out_count);

// Registers all Tier-11 native HLEs via hle_override().
void game_hot_hle_t11_register(void);

// ---- 1. sead::LookAtCamera::doUpdateMatrix (0x029a5230, 139 insns / 70 FP)
void hle_game_029a5230(Cpu *c);

// ---- 2. gsys::ModelUnit 3x4->4x4 transpose + scale store (0x02ad76c0, 36 insns pure leaf)
void hle_game_02ad76c0(Cpu *c);

// ---- 3. sead::OrthoProjection::doUpdateMatrixImpl_ (0x029a7800, 39 insns pure leaf)
void hle_game_029a7800(Cpu *c);

// ---- 4. nn::vfx Ptcl emitter color/param updater (0x028d92f0, 185 insns + inlined 0x028cfe00/0x028cfd80)
void hle_game_028d92f0(Cpu *c);

// ---- 5. Double-buffered 9 KiB (0x2400) field-grid flip (0x014de3a0, bit-exact zero-skip fast path)
void hle_game_014de3a0(Cpu *c);

// ---- 6. 2x2 tile-area clearance & item-layer check (0x019f0730, direct T9 hle_game_01163250)
void hle_game_019f0730(Cpu *c);

// ---- 7. 4-corner ground-attribute water/special check (0x019f2ad0, direct T6 hle_game_01162ab0)
void hle_game_019f2ad0(Cpu *c);

// ---- 8. JobPool barrier spin-wait drainer (0x031ff0e0, inlined peek/checks + wiiu_thread_yield)
void hle_game_031ff0e0(Cpu *c);

// ---- 9. ItemLayerCacheUpdate (0x0152fef0, inlined 50x layer lookup + SafeString copy)
void hle_game_0152fef0(Cpu *c);

#ifdef __cplusplus
}
#endif
