// Native C HLE implementations of Tier-13 Havok Cloth & hkMonitorStream hotspots:
//   - 0x02fb7d70: hkMonitorStream::timerBegin (27 insns -> 2-insn early return when disabled/full, zero rt_ticks())
//   - 0x02fb7de0: hkMonitorStream::timerEnd   (24 insns -> 2-insn early return when disabled/full, zero rt_ticks())
//   - 0x02f56d70: Havok Quat->3x4 Matrix + Bone Transform (137 insns, pure native PPC32 floats)
//   - 0x0318a380: hclMeshBoneDeformOperator   (165 insns, native PPC32 triangle-frame deform + exact frsqrte/frsqrts)
//   - 0x030a3dd0: hclBoneSpaceSkinPOperator   (1586 insns -> unified native PPC32 1..4-bone skinning, vec4 & vec3)
//   - 0x030b2120: hclObjectSpaceSkinPOperator (3591 insns -> unified native PPC32 1..8-bone skinning, packed & unpacked, vec4 & vec3)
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

#define GAME_HOT_HLE_T13_HK_ADDRS \
    0x02fb7d70u, 0x02fb7de0u, 0x02f56d70u, \
    0x0318a380u, 0x030a3dd0u, 0x030b2120u

// Returns static table of all Tier-13 Havok Cloth & hkMonitorStream native HLE entries.
const GameHotHleEntry *game_hot_hle_t13_hk_entries(uint32_t *out_count);

// Registers all Tier-13 Havok Cloth & hkMonitorStream native HLEs via hle_override().
void game_hot_hle_t13_hk_register(void);

// ---- 1. hkMonitorStream::timerBegin (0x02fb7d70, 27 insns)
void hle_game_02fb7d70(Cpu *c);

// ---- 2. hkMonitorStream::timerEnd (0x02fb7de0, 24 insns)
void hle_game_02fb7de0(Cpu *c);

// ---- 3. Havok Quat->3x4 Matrix + Bone Transform (0x02f56d70, 137 insns)
void hle_game_02f56d70(Cpu *c);

// ---- 4. hclMeshBoneDeformOperator (0x0318a380, 165 insns)
void hle_game_0318a380(Cpu *c);

// ---- 5. hclBoneSpaceSkinPOperator (0x030a3dd0, 1586 insns)
void hle_game_030a3dd0(Cpu *c);

// ---- 6. hclObjectSpaceSkinPOperator (0x030b2120, 3591 insns)
void hle_game_030b2120(Cpu *c);

#ifdef __cplusplus
}
#endif
