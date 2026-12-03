// Native C HLE implementations of Tier-12 ModelUnit::calc & Draw-Submission hotspots.
//   - 0x02b31460: gsys::ModelUnit::calc (362 insns -> compact stack init, out-of-line atomics, direct tbl2[0..3])
//   - 0x02b30310: gsys::ModelUnit tbl2[0] (257 insns, unified C helper)
//   - 0x02b30720: gsys::ModelUnit tbl2[1] (270 insns, unified C helper + bit-5 hook 0x02b34f80)
//   - 0x02b30b60: gsys::ModelUnit tbl2[2] (278 insns, unified C helper + shape vtable[+0x60] cull)
//   - 0x02b30fc0: gsys::ModelUnit tbl2[3] (293 insns, unified C helper + bit-5 hook + vtable[+0x60] cull)
//   - 0x02ad78f0: gsys::ModelUnit 4x4->3x4 bone matrix transpose (17 insns pure leaf, 12 raw BE words)
//   - 0x02ab7f90: gsys::Model::calc (17 insns, native loop over vtable[+0x260] skipping 0x010019c0 no-ops)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU,
// and Unicorn AArch64 0-ULP bit-exact differential verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T12_MDL_ADDRS \
    0x02b31460u, 0x02b30310u, 0x02b30720u, 0x02b30b60u, \
    0x02b30fc0u, 0x02ad78f0u, 0x02ab7f90u

// Returns static table of all Tier-12 ModelUnit native HLE entries.
const GameHotHleEntry *game_hot_hle_t12_mdl_entries(uint32_t *out_count);

// Registers all Tier-12 ModelUnit native HLEs via hle_override().
void game_hot_hle_t12_mdl_register(void);

// ---- 1. gsys::ModelUnit::calc (0x02b31460, 362 insns + direct unified tbl2[0..3])
void hle_game_02b31460(Cpu *c);

// ---- 2-5. gsys::ModelUnit draw-submission specializations tbl2[0..3] (257-293 insns each)
void hle_game_02b30310(Cpu *c);
void hle_game_02b30720(Cpu *c);
void hle_game_02b30b60(Cpu *c);
void hle_game_02b30fc0(Cpu *c);

// ---- 6. gsys::ModelUnit 4x4->3x4 bone matrix transpose (0x02ad78f0, 17 insns pure leaf)
void hle_game_02ad78f0_t12(Cpu *c);

// ---- 7. gsys::Model::calc (0x02ab7f90, 17 insns)
void hle_game_02ab7f90(Cpu *c);

#ifdef __cplusplus
}
#endif
