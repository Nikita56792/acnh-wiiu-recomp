// Native C HLE implementations of Tier-57 Wave W.4 (Eng W4.10) ACNH v1.0.0 Hot Leaf / NEON /
// Matrix / Shadow / Audio-Spatializer / Worker Pack — 18 Verified 0-ULP Bit-Exact Native C HLEs:
//
//  1. 0x02960960 (180i): nn::g3d::SkeletonObj::CalculateWorldMtx (0 calls; NEON fmla 4x3 bone loop)
//  2. 0x02f63040 (396i): PhiveCloth::calcScaleInvMtx (3 checked fsqrt; scale/orthonormalize + fmla)
//  3. 0x02aa7160 (100i): agl::sdw::calcDepthBoundLeaf (0 calls; 180 FP ops, returns s0/s1/s2)
//  4. 0x02aa2630 (128i): agl::sdw::LightCam::setup (2 checked fsqrt + 0x02a9fda0)
//  5. 0x02aa32e0 (164i): agl::sdw::DepthShadow::calcFrustum (direct t2/t4/t9; preserves 0x02aa3570 hook)
//  6. 0x020422e0 (308i): MultiPosSound::calc (WK 1.25% avg / 2.1% peak; direct 0101c520 + 4 leaves)
//  7. 0x0102e570 (  4i): Actor::getScaleX (COLD main_p0 leaf; ldr s0, [x0, #0x2a0]; ret)
//  8. 0x02669a90 ( 24i): BcsvLock::acquire (3-insn fast exit + 0x02669af0 + direct 029a3520)
//  9. 0x0118ef20 ( 84i): FieldAttr::checkFlag (inlines 0x0118f070 fast path + direct 02665e80/60/50)
// 10. 0x01719620 (140i): WaterModel::drawPass3 (direct 01661000 + direct NVN bridge)
// 11. 0x02a3aea0 ( 80i): agl::Camera::updateProj (direct 029a6c70 + 02a3a3f0)
// 12. 0x02956970 ( 80i): nn::g3d::MaterialAnimObj::ApplyTo (material visibility bitset loop)
// 13. 0x028d1440 ( 60i): nn::vfx::System::DrawEmitterWrapper (direct 028fa680)
// 14. 0x01d6cdf0 (608i): SnowBall::calcRollMtx (COLD main_p3; x8 sret; inlines 0102e570 + NEON fmla)
// 15. 0x01d6dd70 (252i): SnowBall::canPlaceAt (COLD main_p3; 15 direct C HLEs + elides 0152b3e0)
// 16. 0x01049bc0 (  8i): ActorMultiCalc::runWrapper (3.02% WK; direct 01049f90)
// 17. 0x01165030 ( 76i): FieldGround::getMaxHeightInBox (3.60% WK; 9 direct C HLEs + elides 0152b3e0)
// 18. 0x029c7700 (124i): agl::MemoryPool::freeBlock (1.77% WK; direct 029a25a0/c0 + inlines 2 leaves)
// 19. 0x02aa1380 ( 96i): agl::sdw::DepthShadow::calc (Wave W.6; direct hle_game_02aa32e0 + mode table)
// 20. 0x0297f1c0 ( 22i): sead::GraphicsNvn::swapBuffers (Wave W.6; #4 hot_main, 2 NVN frame-boundary calls)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, #pragma STDC FP_CONTRACT OFF,
// ZERO lwarx/stwcx., ZERO eieio/dcbt/dcbtst/dcbi/stwux, ZERO __thread/TLS,
// ZERO undefined weak relocations, and Unicorn AArch64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T57_WAVE_W4_ADDRS \
    0x02960960u, 0x02f63040u, 0x02aa7160u, 0x02aa2630u, \
    0x02aa32e0u, 0x020422e0u, 0x0102e570u, 0x02669a90u, \
    0x0118ef20u, 0x01719620u, 0x02a3aea0u, 0x02956970u, \
    0x028d1440u, 0x01d6cdf0u, 0x01d6dd70u, 0x01049bc0u, \
    0x01165030u, 0x029c7700u, 0x02aa1380u, 0x0297f1c0u

// Returns static table of all Tier-57 Wave W.4 native HLE entries.
const GameHotHleEntry *game_hot_hle_t57_wave_w4_entries(uint32_t *out_count);

// Registers all Tier-57 Wave W.4 native HLEs via hle_override() and caches NVN bridge procs.
void register_game_hot_hle_t57_wave_w4(void);
void game_hot_hle_t57_wave_w4_register(void);

// Tier-57 Wave W.4 + Wave W.6 native HLE entry points (20 PCs)
void hle_game_02960960(Cpu *c);
void hle_game_02f63040(Cpu *c);
void hle_game_02aa7160(Cpu *c);
void hle_game_02aa2630(Cpu *c);
void hle_game_02aa32e0(Cpu *c);
void hle_game_020422e0(Cpu *c);
void hle_game_0102e570(Cpu *c);
void hle_game_02669a90(Cpu *c);
void hle_game_0118ef20(Cpu *c);
void hle_game_01719620(Cpu *c);
void hle_game_02a3aea0(Cpu *c);
void hle_game_02956970(Cpu *c);
void hle_game_028d1440(Cpu *c);
void hle_game_01d6cdf0(Cpu *c);
void hle_game_01d6dd70(Cpu *c);
void hle_game_01049bc0(Cpu *c);
void hle_game_01165030(Cpu *c);
void hle_game_029c7700(Cpu *c);
void hle_game_02aa1380(Cpu *c);
void hle_game_0297f1c0(Cpu *c);

#ifdef __cplusplus
}
#endif
