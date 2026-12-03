// Native C HLE implementations of Tier-15 (Wave 20) ACNH v1.0.0 gsys::ModelScene::draw
// + Unified 32-Kernel Draw Dispatch + Render/Material/Occlusion State Update hotspots:
//   - 0x02adea80: gsys::ModelScene::draw (all 14+ Model(...) render passes/frame; inlines
//                 ModelDrawContext ctor 0x02adbc10, view/color/ring setup 0x02adc070/0x02ade760/
//                 0x02adc0c0/0x02ac4330/0x02ac43e0/0x02adbf40/0x02adbf60, direct NVN
//                 SetLineWidth/SetPointSize/SetRenderEnable, AND unifies all 32 template kernels
//                 at 0x041affc0 [0x02ae1140..0x02ae39e0, 30/32 previously COLD -Os] into one
//                 compact L1I-resident parameterized C loop with direct C dispatch to
//                 hle_game_02adba50 / hle_game_029a6380!)
//   - 0x02adbfb0: gsys::ModelDrawContext::setOcclusionQuery (previously COLD -Os; direct C NVN
//                 SetRenderEnable / BufferGetAddress / SetRenderEnableConditional)
//   - 0x02adc100: gsys::ModelDrawContext::applyRenderMode (previously COLD -Os; direct C
//                 hle_game_029a6380 sead::GraphicsContext::apply + NVN SetRenderEnable)
//   - 0x02adc220: gsys::ModelDrawContext::applyMaterialState (previously COLD -Os; direct C
//                 hle_game_029a6380 + inlined 0x02adcfb0)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU,
// ZERO 64-bit atomics, and Unicorn AArch64 bit-exact differential verified across ALL 32
// dispatch table indices (0..31) plus all 3 state-update callees.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T15_DRAW_ADDRS \
    0x02adea80u, 0x02adbfb0u, 0x02adc100u, 0x02adc220u

// Exported static table & count of all Tier-15 ModelScene::draw native HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t15_draw_table[];
extern const uint32_t        g_game_hot_hle_t15_draw_count;

// Returns static table of all Tier-15 ModelScene::draw native HLE entries.
const GameHotHleEntry *game_hot_hle_t15_draw_entries(uint32_t *out_count);

// Registers all Tier-15 ModelScene::draw native HLEs via hle_override() and caches NVN C procs.
void game_hot_hle_t15_draw_register(void);

// ---- 1. gsys::ModelScene::draw + unified 32-kernel draw loop (0x02adea80)
void hle_game_02adea80(Cpu *c);

// ---- 2. gsys::ModelDrawContext::setOcclusionQuery (0x02adbfb0)
void hle_game_02adbfb0(Cpu *c);

// ---- 3. gsys::ModelDrawContext::applyRenderMode (0x02adc100)
void hle_game_02adc100(Cpu *c);

// ---- 4. gsys::ModelDrawContext::applyMaterialState (0x02adc220)
void hle_game_02adc220(Cpu *c);

#ifdef __cplusplus
}
#endif
