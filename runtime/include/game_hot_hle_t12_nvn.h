// Native C HLE implementations of Tier-12 (Wave 17) ACNH v1.0.0 NVN Draw/State/RT/UBO/Tex Bridge hotspots.
//   - 0x029d03f0: agl::RenderBuffer::bind (222 insns, direct C hle_nvnCommandBufferSetRenderTargets)
//   - 0x029d9dc0: agl::TextureSampler::activate (57 insns, inlined 0x029ca700 + direct C NVN tex bind)
//   - 0x029ca700: agl::driver::NVNtexture_::activate (100 insns, direct C GetTextureHandle + BindTexture + Barrier)
//   - 0x01661000: 4-stage UBO binder (78 insns, inlined stage LUT {0,1,2,5} + direct C BindUniformBuffer)
//   - 0x0166d670: Field prop/model draw-list submission loop (160 insns, hoisted UBO align + direct C CallCommands)
//   - 0x029a6380: sead::GraphicsContext::apply (294 insns, all 36 blr NVN state/cmdbuf calls direct to C)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU
// (all guest atomics delegate to out-of-line ldx32/stx32 in cpu_atomics.c),
// and Unicorn AArch64 bit-exact differential verified across all 6 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T12_NVN_ADDRS \
    0x029d03f0u, 0x029d9dc0u, 0x029ca700u, \
    0x01661000u, 0x0166d670u, 0x029a6380u

// Returns static table of all Tier-12 NVN bridge native HLE entries.
const GameHotHleEntry *game_hot_hle_t12_nvn_entries(uint32_t *out_count);

// Registers all Tier-12 NVN bridge native HLEs via hle_override() and caches expected NVN HLE VAs.
void game_hot_hle_t12_nvn_register(void);

// ---- 1. agl::RenderBuffer::bind (0x029d03f0, 222 insns)
void hle_game_029d03f0(Cpu *c);

// ---- 2. agl::TextureSampler::activate (0x029d9dc0, 57 insns + inlined 0x029ca700)
void hle_game_029d9dc0(Cpu *c);

// ---- 3. agl::driver::NVNtexture_::activate (0x029ca700, 100 insns)
void hle_game_029ca700(Cpu *c);

// ---- 4. 4-stage UBO binder (0x01661000, 78 insns, inlined LUT {0,1,2,5})
void hle_game_01661000(Cpu *c);

// ---- 5. Field prop/model draw-list submission loop (0x0166d670, 160 insns)
void hle_game_0166d670(Cpu *c);

// ---- 6. sead::GraphicsContext::apply (0x029a6380, 294 insns, 36 direct NVN calls)
void hle_game_029a6380(Cpu *c);

#ifdef __cplusplus
}
#endif
