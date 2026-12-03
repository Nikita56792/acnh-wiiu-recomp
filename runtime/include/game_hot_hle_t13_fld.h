// Native C HLE implementations of Tier-13 (Wave 18) ACNH v1.0.0 Field Ground4 +
// Env UBO Uploader + Procedural Model Submit hotspots (~2.5% CPU):
//   - 0x01162dc0: 4-Point Ground-Attribute Sampler (81 insns + inlined 0x01181cd0, 0x0152b5a0, 4x 0x0118b570)
//   - 0x0176d7e0: Env UBO Uploader (1760 insns, 198 blr + 98x agl::UniformBlock::setUniform -> single hoisted loop + inlined 0x029c3a70)
//   - 0x02adc4e0: gsys::IModelProcedural draw/bind (452 insns, direct C hle_game_01661000 / 029a6380 / 029d9dc0 + NVN CallCommands)
//   - 0x01667700: Field draw list wrapper (83 insns + inlined 0x0175e250 + direct C hle_game_0166d670)
//   - 0x025c0760: NPC/Field ground-attribute query (86 insns + direct helper_01162dc0 + inlined 0x0152b340/01186960/01186a00/01186a20)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU,
// and Unicorn AArch64 0-ULP bit-exact differential verified across all 5 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T13_FLD_ADDRS \
    0x01162dc0u, 0x0176d7e0u, 0x02adc4e0u, 0x01667700u, 0x025c0760u

// Returns static table of all Tier-13 Field/Env/Procedural-Model native HLE entries.
const GameHotHleEntry *game_hot_hle_t13_fld_entries(uint32_t *out_count);

// Registers all Tier-13 Field/Env/Procedural-Model native HLEs via hle_override().
void game_hot_hle_t13_fld_register(void);

// ---- 1. 4-Point Ground-Attribute Sampler (0x01162dc0, 81 insns)
void hle_game_01162dc0(Cpu *c);

// ---- 2. Env UBO Uploader (0x0176d7e0, 1760 insns, 198 blr, 98x setUniform)
void hle_game_0176d7e0(Cpu *c);

// ---- 3. gsys::IModelProcedural draw/bind (0x02adc4e0, 452 insns)
void hle_game_02adc4e0(Cpu *c);

// ---- 4. Field draw list wrapper (0x01667700, 83 insns)
void hle_game_01667700(Cpu *c);

// ---- 5. NPC/Field ground-attribute query (0x025c0760, 86 insns)
void hle_game_025c0760(Cpu *c);

#ifdef __cplusplus
}
#endif
