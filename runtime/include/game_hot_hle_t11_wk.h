// Native C HLE implementations of Tier-11 Worker Monsters A & B ACNH v1.0.0 hotspots (>11.7% worker load):
//
// Monster A — Parallel Field Calc (4.89% wk, directly blocks Main via 0x010c2a90):
//   - 0x015395f0: 3-core 5,800-tile parallel job runner (16-tile batched atomics, inline rect filter + direct 0x01539a10)
//   - 0x01539320: sibling 3-core parallel job runner (16-tile batched atomics, inline 0x0156b100 + direct 0x0166cf30)
//   - 0x01539a10: per-tile instanced model submitter (4-entry exact sin/cos LUT, 0x0166c710 fast-path, direct 0x0166cf30)
//
// Monster B — PutItemMgr::updatePriorityInfoListParralel_ (6.88% wk single call chain):
//   - 0x01530690: 2D grid item lookup (pure leaf)
//   - 0x01a13eb0: collapsed 5-into-1 FieldMgr::getLayer + bounds + 2D grid item lookup (pure leaf)
//   - 0x01619570: PutItemMgr::updatePriorityInfoListParralel_ (inline iterators, trapezoid/rect cull, 0x01a13eb0, empty-tile fast-reject)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// and Unicorn AArch64 bit-exact differential verified across all 6 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T11_WK_ADDRS \
    0x015395f0u, 0x01539320u, 0x01539a10u, \
    0x01530690u, 0x01a13eb0u, 0x01619570u

// Returns static table of all Tier-11 Worker Monsters A & B HLE entries.
const GameHotHleEntry *game_hot_hle_t11_wk_entries(uint32_t *out_count);

// Registers all Tier-11 Worker Monsters A & B HLEs via hle_override().
void game_hot_hle_t11_wk_register(void);

// ---- Monster A: Parallel Field Calc
void hle_game_015395f0(Cpu *c);
void hle_game_01539320(Cpu *c);
void hle_game_01539a10(Cpu *c);

// ---- Monster B: PutItemMgr::updatePriorityInfoListParralel_
void hle_game_01530690(Cpu *c);
void hle_game_01a13eb0(Cpu *c);
void hle_game_01619570(Cpu *c);

#ifdef __cplusplus
}
#endif
