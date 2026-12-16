// Native C HLE implementations of Tier-31 ACNH v1.0.0 Doubutsugo (Animalese)
// TD-PSOLA Audio DSP Hotspot HLE Pack — 2 registered PCs:
//
//   1. 0x020713c0: Doubutsugo TD-PSOLA Hann overlap-add synthesis loop (COLD main_p4_012)
//   2. 0x0204f540: Doubutsugo O(N^2) pitch-period autocorrelation / difference search (COLD main_p4_011)
//
// Eliminates the +32..+53 ms dialogue GAP and 133-183 ms stutter spikes held under
// the [DoubutsugoMgr + 0x117568] critical section on Airport and Island dialogue.
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO FMA (-ffp-contract=off),
// ZERO lwarx/stwcx. (BAD_LWARX), ZERO __thread/TLS (R_PPC_TLS), tiny PPC stack (< 1 KiB),
// pure replacement HLEs (ZERO own-PC fallback), and Unicorn AArch64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T31_AUDIO_DSP_ADDRS \
    0x020713c0u, 0x0204f540u

// Exported static table & count of all Tier-31 Audio DSP HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t31_audio_dsp_table[];
extern const uint32_t        g_game_hot_hle_t31_audio_dsp_count;

// Returns static table of all Tier-31 Audio DSP HLE entries.
const GameHotHleEntry *game_hot_hle_t31_audio_dsp_entries(uint32_t *out_count);

// Registers all Tier-31 Audio DSP HLEs via hle_override().
void game_hot_hle_t31_audio_dsp_register(void);

// Tier-31 Audio DSP HLE functions
void hle_game_020713c0(Cpu *c);
void hle_game_0204f540(Cpu *c);

#ifdef __cplusplus
}
#endif
