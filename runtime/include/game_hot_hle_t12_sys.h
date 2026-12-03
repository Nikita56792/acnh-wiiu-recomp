// Native C HLE implementations of Tier-12 System / Worker / Dialogue / Field ACNH v1.0.0 hotspots:
//   1. 0x02da7150: eui::JobMgr::execute (UIJob runner + Core-1 single-thread mode=0 drain on Wii U)
//   2. 0x029b6e40: sead::WorkerMgr::sync (direct hle_game_029b7460 + direct hle_nn_os_wait_light_event)
//   3. 0x029b6c90: sead::WorkerMgr::run (direct hle_game_029b6550 + inlined 0x029b72e0/0x029b7410 + LightEvent)
//   4. 0x01049f90: ActorMultiCalc inner loop (direct hle_game_01028cb0 + Phase-0 4-actor batch claim + barrier)
//   5. 0x010d3d80: 3-thread barrier (upgrades T8 with direct hle_nn_os_{wait,signal}_light_event)
//   6. 0x01af3440: IsLargeFont (pure leaf on hot cached path)
//   7. 0x01b1c560: Dialogue font scale calc (inlines 0x01af3440 + 0x01af34d0, 0-ULP non-FMA FP)
//   8. 0x02d9f220: eui::getCurrentCoreSlot (direct TLS lookup, pure leaf)
//   9. 0x01527fe0: FieldGridSlot::getSlot (inlines 0x01ef8150 directly, pure leaf)
//  10. 0x031ff260: mc::JobPool::enqueue (inlines 0x032012f0/0x02967c40/0x03200fb0 + direct T11 hle_game_031ff0e0)
//  11. 0x02a09530: sead::PtrArrayImpl::heapSort (native C heapsort)
//  12. 0x020bf660: World tile rotated cell predicate (inlines 0x020bf820 + 0x020bbff0 + 0x020c1030)
//  13. 0x020bf820: World tile rotated grid projection (upgrades T7 with 4-quadrant LUT + 1-entry 0-ULP trig cache)
//  14. 0x010700f0: 2D byte-grid decay sweep (exact int8_t clamp + 32-bit odd-byte zero-skip)
//  15. 0x019f11a0: 2x2 tile clearance loop (inlines all 0x0152* rect/iter helpers + direct T11 hle_game_019f2ad0)
//  16. 0x01050910: 3-way Color4f::lerp (inlines 0x029a5e70 directly, 0-ULP bit-exact)
//  17. 0x01049cd0: ActorMultiCalc::calc (direct hle_game_01049f90 + hle_game_01028cb0 + hle_sead_cs_lock/unlock)
//  18. 0x01af34d0: .fcpx font lookup (lazy RTTI + cached font pair lookup, also inlined in 0x01b1c560)
//  19. 0x01037a50: 2-insn offset getter (x0 + 0x24)
//  20. 0x0101e660: MSBT dialogue tag stack processor (inlines 0x010220e0)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// and Unicorn AArch64 differential verified across all 20 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T12_SYS_ADDRS \
    0x02da7150u, 0x029b6e40u, 0x029b6c90u, 0x01049f90u, \
    0x010d3d80u, 0x01af3440u, 0x01b1c560u, 0x02d9f220u, \
    0x01527fe0u, 0x031ff260u, 0x02a09530u, 0x020bf660u, \
    0x020bf820u, 0x010700f0u, 0x019f11a0u, 0x01050910u, \
    0x01049cd0u, 0x01af34d0u, 0x01037a50u, 0x0101e660u, \
    0x02da7030u, 0x02dd43b0u, 0x0104a1d0u, 0x02da7390u, \
    0x02da7ac0u

// Returns static table of all Tier-12 System / Worker / Dialogue / Field HLE entries.
const GameHotHleEntry *game_hot_hle_t12_sys_entries(uint32_t *out_count);

// Registers all Tier-12 System / Worker / Dialogue / Field HLEs via hle_override().
void game_hot_hle_t12_sys_register(void);

// ---- 1. eui::JobMgr::execute (0x02da7150)
void hle_game_02da7150(Cpu *c);

// ---- 2-3. sead::WorkerMgr::sync (0x029b6e40) & run (0x029b6c90)
void hle_game_029b6e40(Cpu *c);
void hle_game_029b6c90(Cpu *c);

// ---- 4-5. ActorMultiCalc inner loop (0x01049f90) & 3-thread barrier (0x010d3d80 upgrade)
void hle_game_01049f90(Cpu *c);
void hle_game_t12_010d3d80(Cpu *c);

// ---- 6-10. Dialogue & Worker Hot Leaves
void hle_game_01af3440(Cpu *c);
void hle_game_01b1c560(Cpu *c);
void hle_game_02d9f220(Cpu *c);
void hle_game_01527fe0(Cpu *c);
void hle_game_031ff260(Cpu *c);

// ---- 11-16. Sort & Field Micro-Leaves
void hle_game_02a09530(Cpu *c);
void hle_game_020bf660(Cpu *c);
void hle_game_t12_020bf820(Cpu *c);
void hle_game_010700f0(Cpu *c);
void hle_game_019f11a0(Cpu *c);
void hle_game_01050910(Cpu *c);

// ---- 17-20. Wave 18 ActorMultiCalc & Hot Sys Leaves
void hle_game_01049cd0(Cpu *c);
void hle_game_01af34d0(Cpu *c);
void hle_game_01037a50(Cpu *c);
void hle_game_0101e660(Cpu *c);

// ---- 21-25. Wave 19/20 eui::JobMgr (start / Calc / popAndExecuteOne / workerLoop) & ActorMgr::calc
void hle_game_02da7030(Cpu *c);
void hle_game_02dd43b0(Cpu *c);
void hle_game_0104a1d0(Cpu *c);
void hle_game_02da7390(Cpu *c);
void hle_game_02da7ac0(Cpu *c);

#ifdef __cplusplus
}
#endif
