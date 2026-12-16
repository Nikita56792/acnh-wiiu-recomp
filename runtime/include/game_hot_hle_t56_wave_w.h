// Native C HLE implementations of Tier-56 Wave W (Eng W8 + Eng W1.5) ACNH v1.0.0 Live-Profiled
// Lifted PPC Hotspots + MultiPosSound + cDeparture FieldUnitModelMgr — 19 Verified 0-ULP Bit-Exact Native C HLEs:
//
//  1. 0x020410c0 (81i):  MultiPosSound::addPosition (236.5 calls/f; NO_DIRECT_CALL)
//  2. 0x01c20df0 (5i):   NpcAct::vt250_thunk (0.51% leaf PC, 0 BLs)
//  3. 0x02ad8350 (10i):  ModelUnitNW::calcIfDirty (0.47% leaf PC, fast-paths hle_game_02ad9310)
//  4. 0x029a73d0 (50i):  sead::PerspectiveProjection::doUpdateMatrixImpl (0.41% leaf PC, pure f32)
//  5. 0x02c4edc0 (95i):  xlink2::Trigger::calc (1.41% incl; inlines 22i leaf 0x02c4de10)
//  6. 0x02c3d310 (163i): xlink2::AssetExecutor::calc (1.16% incl; direct 02c56a80 + inlines 02c40c90/028d4370)
//  7. 0x02f5fc50 (134i): PhiveCloth::calcRelativeMtx (0.37% self; 0-ULP fmaf NEON 3x4 mtxmul)
//  8. 0x01718f90 (138i): WaterModel::draw (0.25% self; NO_DIRECT_CALL; direct 01661000 + NVN bridge)
//  9. 0x01805be0 (142i): NpcActor::updateStopAnimFlag (p1prof 4/f; direct 01046e10 + inlines 0102e570/elides 010019c0)
// 10. 0x029d0770 (39i):  agl::RenderBuffer::bindWrapper (0.54% leaf; direct tail hle_game_029d03f0)
// 11. 0x028d3ad0 (126i): nn::vfx::System::DrawEmitter (1.24% incl; 9-arg ABI)
// 12. 0x028d3cd0 (112i): nn::vfx::System::DrawEmitterSet (1.14% incl; 3x direct C hle_game_028d3ad0)
// 13. 0x028f0a60 (101i): nn::vfx::System::DrawSortBuffer (zero intra-RPL callers; direct C hle_game_028d3cd0)
// 14. 0x0166d490 (40i):  FieldUnitModelMgr::addUITileById (direct tail hle_game_0166d220)
// 15. 0x0166d220 (156i): FieldUnitModelMgr::addTileModel (w3==0 & w3==1; out-of-line ldx32/stx32; direct 029daa30/029c3a70)
// 16. 0x01667850 (64i):  FieldUnitModelMgr::clearFrameLists (out-of-line ldx32/stx32; inlines 02967dd0/02b2b540)
// 17. 0x0166a190 (556i): FieldUnitModelMgr::setupOutsideModelMaterials (COLD main_p1; 21 loops; direct 01001bf0)
// 18. 0x014dc950 (16i):  FieldActor::onEnter (zero intra-RPL callers; direct tail hle_game_0166a190)
// 19. 0x0147b2d0 (28i):  EventPlazaGroundActor::onEnter (zero intra-RPL callers; direct hle_game_0166a190 + tail 01045ad0)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, #pragma STDC FP_CONTRACT OFF,
// ZERO lwarx/stwcx. with rA != 0 (ZERO lwarx/stwcx. emitted in TU), ZERO 64-bit atomics,
// ZERO __thread/TLS, ZERO undefined weak relocations, and Unicorn AArch64 0-ULP bit-exact verified.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T56_WAVE_W_ADDRS \
    0x020410c0u, 0x01c20df0u, 0x02ad8350u, 0x029a73d0u, \
    0x02c4edc0u, 0x02c3d310u, 0x02f5fc50u, 0x01718f90u, \
    0x01805be0u, 0x029d0770u, 0x028d3ad0u, 0x028d3cd0u, \
    0x028f0a60u, 0x0166d490u, 0x0166d220u, 0x01667850u, \
    0x0166a190u, 0x014dc950u, 0x0147b2d0u

// Returns static table of all Tier-56 Wave W native HLE entries.
const GameHotHleEntry *game_hot_hle_t56_wave_w_entries(uint32_t *out_count);

// Registers all Tier-56 Wave W native HLEs via hle_override() and caches NVN bridge procs.
void register_game_hot_hle_t56_wave_w(void);
void game_hot_hle_t56_wave_w_register(void);

// Tier-56 Wave W native HLE entry points (19 PCs)
void hle_game_020410c0(Cpu *c);
void hle_game_01c20df0(Cpu *c);
void hle_game_02ad8350(Cpu *c);
void hle_game_029a73d0(Cpu *c);
void hle_game_02c4edc0(Cpu *c);
void hle_game_02c3d310(Cpu *c);
void hle_game_02f5fc50(Cpu *c);
void hle_game_01718f90(Cpu *c);
void hle_game_01805be0(Cpu *c);
void hle_game_029d0770(Cpu *c);
void hle_game_028d3ad0(Cpu *c);
void hle_game_028d3cd0(Cpu *c);
void hle_game_028f0a60(Cpu *c);
void hle_game_0166d490(Cpu *c);
void hle_game_0166d220(Cpu *c);
void hle_game_01667850(Cpu *c);
void hle_game_0166a190(Cpu *c);
void hle_game_014dc950(Cpu *c);
void hle_game_0147b2d0(Cpu *c);

#ifdef __cplusplus
}
#endif
