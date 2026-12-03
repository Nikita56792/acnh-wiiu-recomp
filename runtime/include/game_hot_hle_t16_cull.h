// Native C HLE implementations of Tier-16 (Wave 21) ACNH v1.0.0 ModelComponent cull,
// visibility mask, gsys::Model::submitDraw, SysWorldAoSphere, and top tiny COLD leaves:
//   - 0x010455a0: ModelComponent::calcCull (COLD 131L -> native C + direct HLE calls +
//                 WorldAO-skip tail elision & shadow-skip upstream cull)
//   - 0x01045300: ModelComponent::setVisibilityMask (COLD 183L -> native C + inlined
//                 0x0175e230 & 0x02b2ae80(w4=0) + shadow-skip behind-camera vis=0)
//   - 0x02ab8640: gsys::Model::submitDraw (HOT 28L, 2.46% pc -> native C + strict rA==0
//                 PPC32 lwarx/stwcx. atomic fetch-add on [scene+0x4ea0])
//   - 0x017a0f10: SysWorldAoSphere (COLD 58L -> native C + direct hle_game_01761420)
//   - 0x01619530: Pure no-op leaf (COLD 17L)
//   - 0x02650550: Single-insn ret leaf (COLD 8L)
//   - 0x01050110: Pointer offset +0x24 leaf (COLD 8L)
//   - 0x01186a30: *(u32*)x0 == 5 leaf (COLD 8L)
//   - 0x0102e380: BodyComponent::calcPhase2 (COLD 51L -> native C with exact FP semantics)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// ZERO 64-bit atomics (__atomic_*_8), and Unicorn AArch64 0-ULP bit-exact differential
// verified across ALL 9 functions against real ACNH v1.0.0 main NSO.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T16_CULL_ADDRS \
    0x010455a0u, 0x01045300u, 0x02ab8640u, 0x017a0f10u, \
    0x01619530u, 0x02650550u, 0x01050110u, 0x01186a30u, \
    0x0102e380u

// Exported static table & count of all Tier-16 cull/submit/leaf native HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t16_cull_table[];
extern const uint32_t        g_game_hot_hle_t16_cull_count;

// Returns static table of all Tier-16 cull/submit/leaf native HLE entries.
const GameHotHleEntry *game_hot_hle_t16_cull_entries(uint32_t *out_count);

// Registers all Tier-16 cull/submit/leaf native HLEs via hle_override().
void game_hot_hle_t16_cull_register(void);

// ---- 1. ModelComponent::calcCull (0x010455a0)
void hle_game_010455a0(Cpu *c);

// ---- 2. ModelComponent::setVisibilityMask (0x01045300)
void hle_game_01045300(Cpu *c);

// ---- 3. gsys::Model::submitDraw (0x02ab8640)
void hle_game_02ab8640(Cpu *c);

// ---- 4. SysWorldAoSphere (0x017a0f10)
void hle_game_017a0f10(Cpu *c);

// ---- 5. Tiny COLD no-op leaf (0x01619530)
void hle_game_01619530(Cpu *c);

// ---- 6. Tiny COLD single-insn ret leaf (0x02650550)
void hle_game_02650550(Cpu *c);

// ---- 7. Tiny COLD x0 += 0x24 leaf (0x01050110)
void hle_game_01050110(Cpu *c);

// ---- 8. Tiny COLD (*(u32*)x0 == 5) leaf (0x01186a30)
void hle_game_01186a30(Cpu *c);

// ---- 9. BodyComponent::calcPhase2 (0x0102e380)
void hle_game_0102e380(Cpu *c);

#ifdef __cplusplus
}
#endif
