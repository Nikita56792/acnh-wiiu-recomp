// Native C HLE implementations of Tier-14 (Wave 19) Wait-Wall Terminator ACNH v1.0.0 hotspots:
//
// Site 1 — AppJobMgr mc::JobPool Core-1 Work-Stealing & Native Queue Ops:
//   - 0x031fe930: mc::JobPool::waitAll (AppJobMgr 2-worker pool Core-1 drain + straggler telemetry)
//   - 0x031ff560: mc::JobPool::dequeue (native lock/bucket scan/unlink)
//   - 0x031fedf0: mc::JobPool::updateDoneEvents (eliminates redundant nested CriticalSection locks)
//   - 0x03200b70: mc::Job::request (direct hle_game_031ff260 + LightEvent)
//
// Site 4 — FieldGrass/Plant/Ground RenderCache Single-Thread Core-1 Dispatch:
//   - 0x015397c0: Field RenderCache Pass 1 (direct hle_game_01539320 + direct hle_game_01539890)
//   - 0x01539890: Field RenderCache Pass 2 (direct hle_game_015395f0, zero AsysParalellExecutor stall)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. emitted in this TU,
// and Unicorn AArch64 bit-exact differential verified across all 6 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T14_WAIT_ADDRS \
    0x031fe930u, 0x031ff560u, 0x031fedf0u, 0x03200b70u, \
    0x015397c0u, 0x01539890u

// Exported table & count for integrator registration.
extern const GameHotHleEntry g_game_hot_hle_t14_wait_table[];
extern const uint32_t        g_game_hot_hle_t14_wait_count;

// Returns static table of all Tier-14 Wait-Wall HLE entries.
const GameHotHleEntry *game_hot_hle_t14_wait_entries(uint32_t *out_count);

// Registers all Tier-14 Wait-Wall HLEs via hle_override().
void game_hot_hle_t14_wait_register(void);

// ---- Site 1: mc::JobPool & mc::Job
void hle_game_031fe930(Cpu *c);
void hle_game_031ff560(Cpu *c);
void hle_game_031fedf0(Cpu *c);
void hle_game_03200b70(Cpu *c);

// Wave 20/21: Synchronize SoundUpdate (0x020512f0) deferred across AppSys::PostGSys,
// AppSys::PostCtrlMgrCalc, and AppSys::PreCalc (called at start of next-frame SoundMgr::calc 0x02055e70).
void game_hot_hle_t14_sync_deferred_sound(Cpu *c);

// Wave W.4 Tent Light Fix 2A: Drain all pending/in-flight non-SoundUpdate AppJobMgr jobs
// (including DynamicLightMgr::postCalc 0x0173d820) before ModelScene::calc Stage 1 without
// ever stealing SoundUpdate (0x020512f0); preserves full Cpu state and fast-paths in ~200 ns.
void t14_drain_non_sound_app_jobs(Cpu *c);

// Wave W5.9: Scoped light-only Stage-1 drain for AppJobMgr's 2-worker pool.
// Drains/waits STRICTLY on DynamicLightMgr::postCalc (fn == 0x0173d820ull, < 80 us) before
// ModelScene::calc Stage 1, leaving heavy non-light jobs (FrontFrameCalc, ItemLayerCacheUpdate,
// critter spawners, SoundUpdate) untouched on AppJobMgr workers until end-of-frame waitAll.
void t14_drain_light_app_jobs(Cpu *c);

// ---- Site 4: Field RenderCache Pass 1 & Pass 2 (Wave 20 race-free 3-core parallel)
void hle_game_015397c0(Cpu *c);
void hle_game_01539890(Cpu *c);

extern volatile uint32_t g_frc_active;
extern volatile uint32_t g_frc_slot;
uint32_t game_hot_hle_t14_frc_alloc_slot(void);

#ifdef __cplusplus
}
#endif
