// Native C HLE implementations of Tier-16 (Wave 21) ACNH v1.0.0 Core 1 hotspots:
//   - 0x02b59f70: nn::ui2d::TextBox::GetTextDrawRect (1.4-2.1% self on Core 1 in Wave 20;
//                 inlines 0x0293cb70, TextWriterBase ctor 0x0290ac80 / CharWriter ctor 0x029021d0,
//                 SetupTextWriter 0x0293cdf0 + SetFontSize 0x02902210 + ScalableFont/ResFont
//                 GetWidth/GetHeight, no-op dtor 0x0290acd0, and calls hle_0290ad70
//                 TextWriterBase::CalcStringRect directly in C on Wii U!)
//   - 0x01043e50: ModelComponent::calcPhase2 (COLD 124L in main_p0; inlines 0x02990780,
//                 5-function actor state-name lookup 0x01029b20->0x01034f10->0x01061a90->
//                 0x01061d40->0x01062870, SafeString::assureTerminationImpl_, 0x01032310,
//                 and 0x02664c70 + 0x02660ff0 early-exit check!)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU,
// ZERO 64-bit atomics, and Unicorn AArch64 0-ULP bit-exact differential verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T16_MISC_ADDRS \
    0x02b59f70u, 0x01043e50u

// Exported static table & count of all Tier-16 misc native HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t16_misc_table[];
extern const uint32_t        g_game_hot_hle_t16_misc_count;

// Returns static table of all Tier-16 misc native HLE entries.
const GameHotHleEntry *game_hot_hle_t16_misc_entries(uint32_t *out_count);

// Registers all Tier-16 misc native HLEs via hle_override().
void game_hot_hle_t16_misc_register(void);

// ---- 1. nn::ui2d::TextBox::GetTextDrawRect (0x02b59f70)
void hle_game_02b59f70(Cpu *c);

// ---- 2. ModelComponent::calcPhase2 (0x01043e50)
void hle_game_01043e50(Cpu *c);

#ifdef __cplusplus
}
#endif
