// Native C HLE implementations of Tier-14 (Wave 19) ACNH v1.0.0 ResDic, nn::vfx,
// and gsys Graphics hotspots (~1.5-2.2 ms/frame projected Core 1 savings):
//   - 0x029598d0: nn::g3d::SkeletalAnimObj::Bind (ResDic Patricia-trie lookup #1 + inlined 0x02955860)
//   - 0x02959cc0: nn::g3d::SkeletalAnimObj::Bind retarget (ResDic Patricia-trie lookup #2)
//   - 0x028d7a50: nn::vfx::Emitter matrix / particle transform math (+ inlined tail-call 0x028cd8f0)
//   - 0x028f5c30: nn::vfx::Emitter 4x4 matrix transform + NEON-exact 4x4 inverse + UBO draw loop
//   - 0x02adba50: gsys bone/model callback dispatch (direct C call to Wave 18 hle_game_02adc4e0 + vcall)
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

#define GAME_HOT_HLE_T14_GFX_ADDRS \
    0x029598d0u, 0x02959cc0u, 0x028d7a50u, 0x028f5c30u, 0x02adba50u

// Exported static table & count of all Tier-14 ResDic/vfx/gsys native HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t14_gfx_table[];
extern const uint32_t        g_game_hot_hle_t14_gfx_count;

// Returns static table of all Tier-14 ResDic/vfx/gsys native HLE entries.
const GameHotHleEntry *game_hot_hle_t14_gfx_entries(uint32_t *out_count);

// Registers all Tier-14 ResDic/vfx/gsys native HLEs via hle_override().
void game_hot_hle_t14_gfx_register(void);

// ---- 1. nn::g3d::ResDic Patricia-trie bind #1 (0x029598d0)
void hle_game_029598d0(Cpu *c);

// ---- 2. nn::g3d::ResDic Patricia-trie bind #2 (0x02959cc0)
void hle_game_02959cc0(Cpu *c);

// ---- 3. nn::vfx::Emitter 4x4 matrix / transform math (0x028d7a50)
void hle_game_028d7a50(Cpu *c);

// ---- 4. nn::vfx::Emitter 4x4 matrix + 4x4 inverse + draw loop (0x028f5c30)
void hle_game_028f5c30(Cpu *c);

// ---- 5. gsys bone/model callback dispatch (0x02adba50)
void hle_game_02adba50(Cpu *c);

#ifdef __cplusplus
}
#endif
