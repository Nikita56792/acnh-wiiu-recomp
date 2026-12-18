// Native C HLE implementations of Tier-55 Wave Q13 (Eng 5) + Wave Q15 (Eng 4) + Wave Q17 (Eng 4) + Wave R3 (Eng 8) ACNH v1.0.0 — 84 Verified 0-ULP HLEs:
//
// Group 1 — Verified 1-Insn `ret` No-Ops in Cold RPLs (5 PCs):
//   1. 0x0173b8b0 (1i, main_p1_050): #4 hottest PC in entire game (1.78%)
//   2. 0x0173b8c0 (1i, main_p1_050): pure 1-insn `ret` no-op
//   3. 0x02c5ea90 (1i, main_p7_020): pure 1-insn `ret` no-op (Lp::Net::calc callee)
//   4. 0x02c6ae80 (1i, main_p7_020): pure 1-insn `ret` no-op (Lp::Net::calc tail callee)
//   5. 0x02129b20 (1i, main_p4):     pure 1-insn `ret` no-op (eui::Screen vt[+0x108] on 141/141 classes)
//
// Group 2 — eui::ScreenMgr::calcPrePost 7 Callees + 6 Hot eui::Screen Vtable Callees (13 PCs):
//   6. 0x02da4960 (hot_0_t2_053):  recursive Screen tree walk (inlined RWLock + tail 0x02da43d0)
//   7. 0x02ef0990 (hot_0_t2_053):  eui pause/mask manager vt[+0x10] thunk
//   8. 0x02da4790 (hot_0_t2_053):  recursive Screen active/pause tree walk (inlined RWLock)
//   9. 0x02d98200 (hot_0_t2_053):  eui controller input array reset + vt[+0x18] + bitmask pass
//  10. 0x02da4a20 (hot_0_t2_053):  recursive Screen tree walk -> tail vt[+0x48] (fast-paths 0x02da5580)
//  11. 0x02da4b20 (hot_0_t2_053):  recursive Screen tree walk -> tail vt[+0x50] (fast-paths 0x02da55a0)
//  12. 0x02da4c20 (hot_0_t2_053):  recursive Screen tree walk -> vt[+0xa0] & vt[+0x58]
//  13. 0x02da5580 (5i, main_p7):   eui::Screen vt[+0x48] (143/143 classes; null-check [x0+0x210] -> 0x02d99010)
//  14. 0x02da55a0 (5i, main_p7):   eui::Screen vt[+0x50] (143/143 classes; null-check [x0+0x210] -> 0x02d99230)
//  15. 0x02da55c0 (22i, main_p7):  eui::Screen vt[+0x58] (143/143 classes; empty-list fast exit -> 0x02cb05f0)
//  16. 0x0266eca0 (18i, main_p5):  eui::Screen vt[+0xa0] (141/143 classes; fast-paths 0x0266eb30/ebc0/elides 0x02129b20)
//  17. 0x0266eb30 (36i, main_p5):  eui::Screen vt[+0xb8] (141/143 classes; flag array loop)
//  18. 0x0266ebc0 (37i, main_p5):  eui::Screen vt[+0xc0] (141/143 classes; flag array loop)
//
// Group 3 — WorldEnvMgr Slow-Chunk HLE Pack (5 PCs):
//  19. 0x01756540 (hot_0_t2_009):  WorldEnvMgr palette calc wrapper (SafeString cmp + 2x 0x0174d230 + 0x02c86440)
//  20. 0x0174d230 (hot_0_t2_019):  EnvPalette::calc (24h hourly search + 0x01768dc0 + inlined 0x01050110 + 3Hz cache)
//  21. 0x01768dc0 (hot_0_t1_005):  ParameterObj::lerp (8-type tree lerp, direct C recursion, inlined 0x01050110 + 3Hz/90f cache)
//  22. 0x01748f20 (hot_0_t0_000):  WorldEnvMgr per-frame UBO / wind / weather upload
//  23. 0x01791080 (hot_0_t1_004):  SkyRenderer::draw (0-ULP fmaf matrix + inlined 0x01050110 & 0x029dad00 + direct HLEs)
//
// Group 4 — AppSys & Framework Cold Leaves (10 PCs):
//  24. 0x0265dd10 (14i, main_p5):  AppSys::PreCalc Sound update wrapper (direct 0x026511f0 + 0x026598a0)
//  25. 0x026511f0 (8i,  main_p5):  Sound flag bit0 toggle leaf
//  26. 0x01096e40 (11i, main_p0):  AppSys::PostCalc job wait + tail 0x02056e00
//  27. 0x02056e00 (hot_0_t2_063):  SoundMgr post-calc (0x0204a470 + direct 0x0201c830)
//  28. 0x01096e70 (19i, main_p0):  AppSys ClockMgr tick (inlines 0x02f027b0 -> 0x011fc4f0, returns 1)
//  29. 0x010cb940 (89i, main_p0):  24-slot vibration/rumble manager loop + 24 flag clears
//  30. 0x01ed7a90 (hot_0_t2_063):  AppSys 30Hz dt push (0x031e61a0 + clear [x0+0x30])
//  31. 0x0297ce80 (1i,  hot_0):    sead::TaskMgr::beforeCalc thunk -> direct 0x0297cb30
//  32. 0x0297cb30 (79i, hot_0):    sead::TaskMgr::beforeCalc body (tryLock + active/destroy list walks)
//  33. 0x017a1f40 (hot_0_t2_063):  Stage-8 DrawList filter + atomic append + sort/apply/draw
//
// Group 5 — Lp::Net::calc + Siblings (3 PCs):
//  34. 0x02c68990 (24i, main_p7):  Lp::Net::calc (elides 0x02c5ea90/0x02c6ae80; 6Hz on idle dense Island)
//  35. 0x026d7cc0 (hot_0_t1_009):  Lp::Net state machine calc (inlined 0x026c8810 + 3 bit checks + tail vt[+0x18])
//  36. 0x026c87f0 (5i,  main_p6):  Lp::Net global singleton getter ([*(0x04313cf8)] + 0x88)
//
// Group 6 — Wave Q15 (Eng 4) Hot Lifted PCs (4 PCs):
//  37. 0x024a09f0 (5i,  main_p5):  nn::ui2d::ResTextureInfo::GetSize (1.8% PC; sret in x8)
//  38. 0x029d1110 (26i, main_p7):  agl::RenderTarget::updateTextureView (1.5% PC; direct-C NVN inline)
//  39. 0x014a28f0 (116i, main_p1): FieldObjSubMgr::updateSpawnGrid (0.9% self; inlined grid+32b word skip+trapezoid)
//  40. 0x02b451d0 (427i, main_p7): gsys::Layer::setupViewBuffer (1.0% self; direct weak 01667160 + inlined leaves)
//
// Group 7 — Wave Q17 (Eng 4) Winter FgActor / SnowCrystal / SnowBall Native HLEs (29 PCs):
//  41. 0x0148f700 (13i, main_p1):  FgActor::calcP3 (inlines 014c0cb0+0152b340, direct 01492bc0, skips 0152b3e0)
//  42. 0x01492bc0 (17i, main_p1):  FgActor::markGridDirty (CS lock 042e22e0 + inlined 20i 014ac570 + tail CS unlock)
//  43. 0x018be3c0 (1i,  main_p2):  SnowCrystal::calcP2 thunk -> tail direct hle_game_01885a70
//  44. 0x018be3d0 (1i,  main_p2):  SnowCrystal::calcP3 thunk -> tail direct hle_game_01885b50
//  45. 0x018bd6f0 (170i, main_p2): SnowCrystal::stateCalc (5x t55_call_param_ptr + direct C leaf HLEs)
//  46. 0x01197f70 (5i,  main_p0):  InsectComp::calcAngleToTarget -> tail direct hle_game_0101c780
//  47. 0x019f4240 (20i, main_p2):  SnowCrystal::checkGridFlag20 (direct 0152b280 + 0118b2f0, skips 0152b3e0)
//  48. 0x019f4060 (28i, main_p2):  SnowCrystal::calcTurnSpeed (direct 0101c640 + pure f32)
//  49. 0x019efd50 (44i, main_p2):  SnowCrystal::calcOscOffset (direct 019f3fd0 + 029aa0e0)
//  50. 0x019f3fd0 (33i, main_p2):  SnowCrystal::dampFloatInit (guard 044e1a48 + tail 02eff3d0)
//  51. 0x02eff3d0 (29i, main_p7):  sead::Math::dampFloat (pure f32 leaf; also speeds up t41 & t46)
//  52. 0x01886d40 (37i, main_p2):  InsectMoveBase::approachHeight (direct 01197d10 + 019f40d0 + f32 clamp)
//  53. 0x019f40d0 (29i, main_p2):  SnowCrystal::getGroundHeight (direct 0152b280/01a13760/01a13820, skips 0152b3e0)
//  54. 0x019f1a20 (2i,  main_p2):  SnowCrystal::getConst10 (fmov s0, #10.0f)
//  55. 0x019f4230 (2i,  main_p2):  SnowCrystal::getWaterHeightThunk (w1=1 -> tail 017263f0)
//  56. 0x018a49c0 (30i, main_p2):  InsectMoveBase::scaleSpeedByDist (pure f32 + fmin(s0, 3.0f))
//  57. 0x018bdd80 (69i, main_p2):  SnowCrystal::updateAltitude (direct 019f4230/01886d40 + t55_call_param_ptr)
//  58. 0x018d92a0 (11i, main_p2):  InsectMoveBase::isWithinGoalDist (direct 01197d40 + fcmp)
//  59. 0x01197d40 (11i, main_p0):  InsectComp::calcDistSqXZ (pure f32 leaf)
//  60. 0x01d66580 (280i, main_p3): ObjectSnowBallActor::calcP1 (direct helpers + skips 01d67940 when grounded)
//  61. 0x01d66de0 (270i, main_p3): ObjectSnowBallActor::checkSnowmanMerge (direct 0103fa40/0103fcc0 + fast 01d700e0)
//  62. 0x01d67220 (438i, main_p3): ObjectSnowBallActor::updateSlopeAndRoll (direct 01157270 x4 + idle early-out)
//  63. 0x01d67fe0 (324i, main_p3): ObjectSnowBallActor::checkWaterBridgeWall (direct 01157270/0152b280/011875b0 + fast 01d6b490)
//  64. 0x0101c7c0 (27i, main_p0):  Angle::fromPitchDiff (pure f32 + direct 0101c520)
//  65. 0x01029ae0 (5i,  main_p0):  Actor::getStateMachinePtr (pure leaf)
//  66. 0x01029ac0 (5i,  main_p0):  Actor::getStateMachinePtr2 (pure leaf)
//  67. 0x01e77570 (34i, main_p3):  GetActivePlayerPosPtr (direct 01e712f0 + 01da4020)
//  68. 0x01e71010 (12i, main_p3):  GetPlayerRadius (direct 01e70ea0 + t55_call_param_ptr)
//  69. 0x01e788b0 (6i,  main_p3):  IsNotActivePlayerFlag (01e77ed0 + invert bit 0)
//
// Group 8 — Wave R3 (Eng 8) SnowBall P2/P3, [p1-sm-top] #1 SM, HumanPartsTool & ActorCol P2/P3 (15 PCs):
//  70. 0x01d685a0 (1i,  main_p3):  ObjectSnowBallActor::calcP3 (#7 [nongrp-prof]; verified 1-insn `ret` no-op)
//  71. 0x01d68590 (1i,  main_p3):  ObjectSnowBallActor::calcP2 (verified 1-insn `ret` no-op)
//  72. 0x017fab70 (1i,  main_p2):  HumanPartsTool SM exec (#1 [p1-sm-top] 2/f; verified 1-insn `ret` no-op)
//  73. 0x017fab60 (1i,  main_p2):  HumanPartsTool SM enter (verified 1-insn `ret` no-op)
//  74. 0x017fab80 (1i,  main_p2):  HumanPartsTool SM leave (verified 1-insn `ret` no-op)
//  75. 0x017faf80 (1i,  main_p2):  HumanPartsTool vt[+0x128] (verified 1-insn `ret` no-op)
//  76. 0x017faf90 (1i,  main_p2):  HumanPartsTool vt[+0x130] (verified 1-insn `ret` no-op)
//  77. 0x017faa60 (11i, main_p2):  HumanPartsTool::calcPhase1 (direct 017f95b0 + tail vt[+0x128])
//  78. 0x017faaa0 (3i,  main_p2):  HumanPartsTool::calcPhase3 (tail vt[+0x130])
//  79. 0x017fabb0 (6i,  hot_0):    EquipItem::setScale (tail [x0+0x68]->vt[+0x180])
//  80. 0x01155b20 (1i,  hot_0):    ActorColComp::calcP3 thunk -> tail direct hle_game_01034150
//  81. 0x01034150 (80i, hot_0):    ActorColComp::calcP3Impl (SnowBall/Player/Villager P3; direct 0118d8f0 + 01154ec0)
//  82. 0x01155ab0 (26i, hot_0):    ActorColComp::calcP2 (SnowBall/Player/Villager P2; direct 010342a0)
//  83. 0x010342a0 (18i, hot_0):    ActorColComp::getTransformTarget (vcall vt[+0xe8])
//  84. 0x01154ec0 (10i, hot_0):    ActorMoveComp::setPushbackDelta (pure 3-word leaf)
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA; explicit fmaf() ONLY for ARM64 fmla).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - Inline PPC32 LE `lwarx`/`stwcx.` strictly uses rA == 0 (Cemu 2.6 + Espresso safe);
//     ZERO eieio/dcbt/dcbtst/dcbi, ZERO __thread/TLS.
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - All callee-saved guest registers (x[19]..x[30], v[8]..v[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "nvn.h"
#include "rt.h"
#if defined(__APPLE__)
#undef ACNH_HOT
#define ACNH_HOT
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Forward declarations for all 36 exported Wave Q13 HLE functions & registration
// ============================================================================
void hle_game_0173b8b0(Cpu *c);
void hle_game_0173b8c0(Cpu *c);
void hle_game_02c5ea90(Cpu *c);
void hle_game_02c6ae80(Cpu *c);
void hle_game_02129b20(Cpu *c);

void hle_game_02da4960(Cpu *c);
void hle_game_02ef0990(Cpu *c);
void hle_game_02da4790(Cpu *c);
void hle_game_02d98200(Cpu *c);
void hle_game_02da4a20(Cpu *c);
void hle_game_02da4b20(Cpu *c);
void hle_game_02da4c20(Cpu *c);
void hle_game_02da5580(Cpu *c);
void hle_game_02da55a0(Cpu *c);
void hle_game_02da55c0(Cpu *c);
void hle_game_0266eca0(Cpu *c);
void hle_game_0266eb30(Cpu *c);
void hle_game_0266ebc0(Cpu *c);

void hle_game_01756540(Cpu *c);
void hle_game_0174d230(Cpu *c);
void hle_game_01768dc0(Cpu *c);
void hle_game_01748f20(Cpu *c);
void hle_game_01791080(Cpu *c);

void hle_game_0265dd10(Cpu *c);
void hle_game_026511f0(Cpu *c);
void hle_game_01096e40(Cpu *c);
void hle_game_02056e00(Cpu *c);
void hle_game_01096e70(Cpu *c);
void hle_game_010cb940(Cpu *c);
void hle_game_01ed7a90(Cpu *c);
void hle_game_0297ce80(Cpu *c);
void hle_game_0297cb30(Cpu *c);
void hle_game_017a1f40(Cpu *c);

void hle_game_02c68990(Cpu *c);
void hle_game_026d7cc0(Cpu *c);
void hle_game_026c87f0(Cpu *c);

void hle_game_024a09f0(Cpu *c);
void hle_game_029d1110(Cpu *c);
void hle_game_014a28f0(Cpu *c);
void hle_game_02b451d0(Cpu *c);

// Group 7: Wave Q17 Eng 4 (FgActor, SnowCrystal, SnowBall)
void hle_game_0148f700(Cpu *c);
void hle_game_01492bc0(Cpu *c);
void hle_game_018be3c0(Cpu *c);
void hle_game_018be3d0(Cpu *c);
void hle_game_018bd6f0(Cpu *c);
void hle_game_01197f70(Cpu *c);
void hle_game_019f4240(Cpu *c);
void hle_game_019f4060(Cpu *c);
void hle_game_019efd50(Cpu *c);
void hle_game_019f3fd0(Cpu *c);
void hle_game_02eff3d0(Cpu *c);
void hle_game_01886d40(Cpu *c);
void hle_game_019f40d0(Cpu *c);
void hle_game_019f1a20(Cpu *c);
void hle_game_019f4230(Cpu *c);
void hle_game_018a49c0(Cpu *c);
void hle_game_018bdd80(Cpu *c);
void hle_game_018d92a0(Cpu *c);
void hle_game_01197d40(Cpu *c);
void hle_game_01d66580(Cpu *c);
void hle_game_01d66de0(Cpu *c);
void hle_game_01d67220(Cpu *c);
void hle_game_01d67fe0(Cpu *c);
void hle_game_0101c7c0(Cpu *c);
void hle_game_01029ae0(Cpu *c);
void hle_game_01029ac0(Cpu *c);
void hle_game_01e77570(Cpu *c);
void hle_game_01e71010(Cpu *c);
void hle_game_01e788b0(Cpu *c);
// Group 8: Wave R3 Eng 8 (SnowBall P2/P3, [p1-sm-top] #1 SM, HumanPartsTool, ActorCol P2/P3)
void hle_game_01d685a0(Cpu *c);
void hle_game_01d68590(Cpu *c);
void hle_game_017fab70(Cpu *c);
void hle_game_017fab60(Cpu *c);
void hle_game_017fab80(Cpu *c);
void hle_game_017faf80(Cpu *c);
void hle_game_017faf90(Cpu *c);
void hle_game_017faa60(Cpu *c);
void hle_game_017faaa0(Cpu *c);
void hle_game_017fabb0(Cpu *c);
void hle_game_01155b20(Cpu *c);
void hle_game_01034150(Cpu *c);
void hle_game_01155ab0(Cpu *c);
void hle_game_010342a0(Cpu *c);
void hle_game_01154ec0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t55_wave_q13_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t55_wave_q13_register(void);
#endif

// ============================================================================
// Weak cross-TU direct C HLE & perf-hook imports (ZERO undefined weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T55_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { c->pc = (pc_u64); rt_dispatch(c); }

T55_WEAK_FALLBACK(hle_game_029904f0,         0x029904f0ull) // t45
T55_WEAK_FALLBACK(hle_game_02c86440,         0x02c86440ull) // t51
T55_WEAK_FALLBACK(hle_game_02b50b30,         0x02b50b30ull) // t26
T55_WEAK_FALLBACK(hle_game_02b41700,         0x02b41700ull) // t4
T55_WEAK_FALLBACK(hle_game_029a6140,         0x029a6140ull) // t54
T55_WEAK_FALLBACK(hle_game_029a9960,         0x029a9960ull) // t2
T55_WEAK_FALLBACK(hle_game_029a6380,         0x029a6380ull) // t12_nvn
T55_WEAK_FALLBACK(hle_game_029daa30,         0x029daa30ull) // t24
T55_WEAK_FALLBACK(hle_game_029c3a70,         0x029c3a70ull) // t39
T55_WEAK_FALLBACK(hle_game_029d9dc0,         0x029d9dc0ull) // t12_nvn
T55_WEAK_FALLBACK(hle_game_026598a0,         0x026598a0ull) // t44
T55_WEAK_FALLBACK(hle_game_010d1f20,         0x010d1f20ull) // t53
T55_WEAK_FALLBACK(hle_game_0201c830,         0x0201c830ull) // t14_wait
T55_WEAK_FALLBACK(hle_game_02ae3d90,         0x02ae3d90ull) // t20_hot
T55_WEAK_FALLBACK(hle_game_02adea80,         0x02adea80ull) // t15_draw
T55_WEAK_FALLBACK(hle_game_029eb740,         0x029eb740ull) // t53
T55_WEAK_FALLBACK(hle_sead_cs_lock,          0x029a25a0ull) // nn_os_hot_hle
T55_WEAK_FALLBACK(hle_sead_cs_try_lock,      0x029a25b0ull) // nn_os_hot_hle
T55_WEAK_FALLBACK(hle_sead_cs_unlock,        0x029a25c0ull) // nn_os_hot_hle
T55_WEAK_FALLBACK(hle_sead_event_set_signal, 0x029a2810ull) // nn_os_hot_hle
T55_WEAK_FALLBACK(hle_game_01fe8ab0,         0x01fe8ab0ull) // t24_p1_hot
T55_WEAK_FALLBACK(hle_game_01667160,         0x01667160ull) // t42_main_outside
// Wave Q17 Eng 4 cross-TU direct C HLEs (0 undef weak relocs!)
T55_WEAK_FALLBACK(hle_game_01885a70,         0x01885a70ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_01885b50,         0x01885b50ull) // t47_p23_as_k
T55_WEAK_FALLBACK(hle_game_01885de0,         0x01885de0ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_01197d10,         0x01197d10ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_0101caa0,         0x0101caa0ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_01886ee0,         0x01886ee0ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_02f068d0,         0x02f068d0ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_02f067b0,         0x02f067b0ull) // t41_amc_p23_hot
T55_WEAK_FALLBACK(hle_game_018d8c70,         0x018d8c70ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_018857a0,         0x018857a0ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_0101c780,         0x0101c780ull) // t35_human_p23
T55_WEAK_FALLBACK(hle_game_0101c640,         0x0101c640ull) // t32_player_p23
T55_WEAK_FALLBACK(hle_game_0101c520,         0x0101c520ull) // t39_field_jq_hot
T55_WEAK_FALLBACK(hle_game_0152b280,         0x0152b280ull) // t19_p1
T55_WEAK_FALLBACK(hle_game_01a13760,         0x01a13760ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_01a13820,         0x01a13820ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_029aa0e0,         0x029aa0e0ull) // t37_xlink_p3
T55_WEAK_FALLBACK(hle_game_01157270,         0x01157270ull) // t19_p1
T55_WEAK_FALLBACK(hle_game_011875b0,         0x011875b0ull) // t46_p1_walk_k
T55_WEAK_FALLBACK(hle_game_0103fa40,         0x0103fa40ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_0103fcc0,         0x0103fcc0ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_01e712f0,         0x01e712f0ull) // t34_p1_serial
T55_WEAK_FALLBACK(hle_game_01da4020,         0x01da4020ull) // t9
T55_WEAK_FALLBACK(hle_game_01e70ea0,         0x01e70ea0ull) // t19_p1
// Wave R3 Eng 8 cross-TU direct C HLEs (0 undef weak relocs!)
T55_WEAK_FALLBACK(hle_game_0118d8f0,         0x0118d8f0ull) // t41_amc_p23_hot
T55_WEAK_FALLBACK(hle_game_017f95b0,         0x017f95b0ull) // t12_sys
#undef T55_WEAK_FALLBACK

#ifndef __WIIU__
__attribute__((weak)) volatile uint32_t g_heap_destroy_epoch = 1u;
__attribute__((weak)) bool g_gx2_is_real_wiiu = false;
#endif

#define T55_NVN_PROCS(X) \
    X(nvnTextureViewSetDefaults) \
    X(nvnTextureViewSetLevels) \
    X(nvnTextureViewSetLayers)

#define T55_DECL_NVN(name) \
    static uint32_t s_t55_va_##name   = 0u; \
    static uint32_t s_t55_slot_##name = 0u;
T55_NVN_PROCS(T55_DECL_NVN)
#undef T55_DECL_NVN

ACNH_ALWAYS_INLINE uint32_t t55_nvn_ld32_relaxed(const uint32_t *p) {
#ifdef __WIIU__
    return *p;
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE void t55_nvn_st32_relaxed(uint32_t *p, uint32_t v) {
#ifdef __WIIU__
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t55_nvn_resolve_slot(const uint8_t *m, uint32_t got_va,
                                                 uint32_t *slot_cache) {
    uint32_t slot = t55_nvn_ld32_relaxed(slot_cache);
    if (__builtin_expect(slot == 0u, 0)) {
        slot = le_ld32(m + got_va);
        t55_nvn_st32_relaxed(slot_cache, slot);
    }
    return slot;
}

ACNH_ALWAYS_INLINE int t55_nvn_is_direct(const uint8_t *m, uint32_t got_va,
                                         uint32_t *slot_cache, uint32_t expected_va) {
    uint32_t slot = t55_nvn_resolve_slot(m, got_va, slot_cache);
    return (__builtin_expect(expected_va != 0u &&
                             le_ld32(m + slot) == expected_va &&
                             le_ld32(m + slot + 4u) == 0u, 1));
}

#define T55_NVN_IS_DIRECT(m, got_va, proc_name) \
    t55_nvn_is_direct((m), (got_va), &s_t55_slot_##proc_name, s_t55_va_##proc_name)

__attribute__((weak)) bool acnh_perf_dense_island_active(void) { return false; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void) { return false; }
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
#endif

// ============================================================================
// Endian-safe guest memory, FP/V128, atomics & dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  t55_ld8(const uint8_t *m, uint32_t a)   { return m[a]; }
ACNH_ALWAYS_INLINE uint16_t t55_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t t55_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t t55_ld64(const uint8_t *m, uint32_t a)  { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE uint32_t t55_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    t55_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }
ACNH_ALWAYS_INLINE double   t55_ldf64(const uint8_t *m, uint32_t a) {
    uint64_t u = le_ld64_off(m, a);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

ACNH_ALWAYS_INLINE void t55_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void t55_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void t55_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void t55_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64_off(m, a, v); }
ACNH_ALWAYS_INLINE void t55_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE uint8_t t55_ldarb(const uint8_t *m, uint32_t a) {
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
}

ACNH_ALWAYS_INLINE uint32_t t55_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

ACNH_ALWAYS_INLINE float t55_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

ACNH_ALWAYS_INLINE float t55_v_getf32(const V128 *v) {
    return le_ldf32(v->b);
}

ACNH_ALWAYS_INLINE void t55_v_setf32(V128 *v, float f) {
    memset(v->b, 0, 16);
    le_stf32(v->b, f);
}

// Exact ARM64 fcvtzs (32-bit signed, round toward zero, saturated, NaN -> 0)
ACNH_ALWAYS_INLINE int32_t t55_fcvtzs_s32(float x) {
    if (isnan(x)) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}

// Exact ARM64 fcvtzs (64-bit signed, round toward zero, saturated, NaN -> 0)
ACNH_ALWAYS_INLINE int64_t t55_fcvtzs_s64(float x) {
    if (isnan(x)) return 0;
    if (x >= 9223372036854775808.0f) return INT64_MAX;
    if (x <= -9223372036854775808.0f) return INT64_MIN;
    return (int64_t)x;
}

// Exact ARM64 fcvtzu (32-bit unsigned, round toward zero, saturated, NaN/neg -> 0)
ACNH_ALWAYS_INLINE uint32_t t55_fcvtzu_u32(float x) {
    if (isnan(x) || x <= 0.0f) return 0u;
    if (x >= 4294967296.0f) return UINT32_MAX;
    return (uint32_t)x;
}

// Exact signed 64x64 -> high 64 bits (ARM64 smulh) without __int128 dependency on PPC32
ACNH_ALWAYS_INLINE int64_t t55_smulh64(int64_t a, int64_t b) {
    uint64_t ua = (uint64_t)a;
    uint64_t ub = (uint64_t)b;
    uint64_t a_lo = ua & 0xffffffffull;
    uint64_t a_hi = ua >> 32;
    uint64_t b_lo = ub & 0xffffffffull;
    uint64_t b_hi = ub >> 32;
    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;
    uint64_t mid = (p0 >> 32) + (p1 & 0xffffffffull) + (p2 & 0xffffffffull);
    uint64_t uhi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    if (a < 0) uhi -= ub;
    if (b < 0) uhi -= ua;
    return (int64_t)uhi;
}

#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
static __attribute__((noinline, cold)) uint32_t t55_atomic_fetch_add32_slow(
    Cpu *c, uint64_t addr, uint32_t delta) {
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, addr);
    } while (stx32(c, addr, (uint64_t)(old + delta)) != 0u);
    return old;
}
#endif

// Relaxed 32-bit LE atomic fetch-add (strict rA == 0 inline PPC32 lwarx/stwcx. on __WIIU__).
// Caller supplies acquire (`isync`) on lock and release (`lwsync`) before unlock.
ACNH_ALWAYS_INLINE uint32_t t55_atomic_fetch_add32_relaxed(Cpu *c, uint64_t addr, uint32_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    uint32_t old = t55_ld32(m, (uint32_t)addr);
    t55_st32(m, (uint32_t)addr, old + delta);
    return old;
#elif defined(__WIIU__)
    uint32_t a32 = (uint32_t)addr;
    uint32_t lim = (g_guest_arena_size > 0u && g_guest_arena_size <= (size_t)GUEST_SIZE)
                       ? (uint32_t)g_guest_arena_size
                       : (uint32_t)GUEST_SIZE;
    if (__builtin_expect((uint32_t)(addr >> 32) == 0u &&
                         (a32 & 3u) == 0u &&
                         (uint32_t)(a32 - (uint32_t)GUEST_LO) <= (lim - 4u), 1)) {
        volatile uint32_t *wptr = (volatile uint32_t *)(c->mem + a32);
        uint32_t old_le, tmp1, tmp2;
        __asm__ __volatile__(
            "1: lwarx  %1, 0, %4\n\t"
            "   rotlwi %0, %1, 8\n\t"
            "   rlwimi %0, %1, 24, 0, 7\n\t"
            "   rlwimi %0, %1, 24, 16, 23\n\t"
            "   add    %1, %0, %5\n\t"
            "   rotlwi %2, %1, 8\n\t"
            "   rlwimi %2, %1, 24, 0, 7\n\t"
            "   rlwimi %2, %1, 24, 16, 23\n\t"
            "   stwcx. %2, 0, %4\n\t"
            "   bne-   1b"
            : "=&r"(old_le), "=&r"(tmp1), "=&r"(tmp2), "+m"(*wptr)
            : "r"(wptr), "r"(delta)
            : "cc", "memory"
        );
        return old_le;
    }
    return t55_atomic_fetch_add32_slow(c, addr, delta);
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, addr);
    } while (stx32(c, addr, (uint64_t)(old + delta)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE uint32_t t55_atomic_fetch_add32(Cpu *c, uint64_t addr, uint32_t delta) {
#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
    __asm__ __volatile__("lwsync" ::: "memory");
    uint32_t old = t55_atomic_fetch_add32_relaxed(c, addr, delta);
    __asm__ __volatile__("isync" ::: "memory");
    return old;
#else
    return t55_atomic_fetch_add32_relaxed(c, addr, delta);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t55_atomic_fetch_or32(Cpu *c, uint64_t addr, uint32_t bits) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    uint32_t old = t55_ld32(m, (uint32_t)addr);
    t55_st32(m, (uint32_t)addr, old | bits);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, addr);
    } while (stx32(c, addr, (uint64_t)(old | bits)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t55_atomic_store0_32(Cpu *c, uint64_t addr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t55_st32(c->mem, (uint32_t)addr, 0u);
#else
    do {
        (void)ldx32(c, addr);
    } while (stx32(c, addr, 0ull) != 0u);
#endif
}

ACNH_ALWAYS_INLINE void t55_atomic_store_32(Cpu *c, uint64_t addr, uint32_t val) {
#ifdef GAME_HOT_HLE_STANDALONE
    t55_st32(c->mem, (uint32_t)addr, val);
#else
    do {
        (void)ldx32(c, addr);
    } while (stx32(c, addr, (uint64_t)val) != 0u);
#endif
}

// Exact ARM64 FMIN (single-precision: NaN propagates quieted, -0.0f < +0.0f)
ACNH_ALWAYS_INLINE float t55_fmin_f32(float a, float b) {
    if (__builtin_expect(isnan(a), 0)) {
        return t55_u32_to_f32(t55_f32_to_u32(a) | 0x00400000u);
    }
    if (__builtin_expect(isnan(b), 0)) {
        return t55_u32_to_f32(t55_f32_to_u32(b) | 0x00400000u);
    }
    if (a == 0.0f && b == 0.0f) {
        return ((t55_f32_to_u32(a) | t55_f32_to_u32(b)) == 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a < b) ? a : b;
}

// Exact ARM64 FMAXNM (single-precision: non-NaN wins over NaN, +0.0f > -0.0f)
ACNH_ALWAYS_INLINE float t55_fmaxnm_f32(float a, float b) {
    if (__builtin_expect(isnan(a), 0)) {
        return isnan(b) ? t55_u32_to_f32(t55_f32_to_u32(b) | 0x00400000u) : b;
    }
    if (__builtin_expect(isnan(b), 0)) {
        return a;
    }
    if (a == 0.0f && b == 0.0f) {
        return ((t55_f32_to_u32(a) & t55_f32_to_u32(b)) == 0x80000000u) ? -0.0f : 0.0f;
    }
    return (a > b) ? a : b;
}

ACNH_ALWAYS_INLINE void t55_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t55_tailcall(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t55_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}

ACNH_ALWAYS_INLINE void t55_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target) {
    (void)target;
    fn(c);
}

// Verified 1-insn `ret` (0xD65F03C0) stubs in ACNH v1.0.0 main NSO
ACNH_ALWAYS_INLINE bool t55_is_noop_ret_vfn(uint64_t fn) {
    if (fn == 0x010019c0ull || fn == 0x0173b8b0ull || fn == 0x0173b8c0ull ||
        fn == 0x02c5ea90ull || fn == 0x02c6ae80ull || fn == 0x02c78c20ull ||
        fn == 0x02129b20ull || fn == 0x01d68590ull || fn == 0x01d685a0ull ||
        fn == 0x017fab60ull || fn == 0x017fab70ull || fn == 0x017fab80ull ||
        fn == 0x017faf80ull || fn == 0x017faf90ull) {
        return true;
    }
    if (fn >= 0x02da5dd0ull && fn <= 0x02da5ee0ull && (fn & 0xfull) == 0ull) {
        return true;
    }
    return false;
}

// Inline 0x029a3520: sead::ReadWriteLock::readLock (38i, matches t30_ui_draw.c)
// Uses relaxed rA==0 inline PPC lwarx/stwcx. LE adds + single acquire `isync` on lock exit!
ACNH_ALWAYS_INLINE void t55_rwlock_read_lock(Cpu *c, uint64_t rw, uint64_t ret_lr) {
    (void)ret_lr;
    uint64_t gate = rw + 0x50ull;
    if (__builtin_expect(t55_atomic_fetch_add32_relaxed(c, gate, 1u) != 0u, 0)) {
        c->x[0] = rw + 8ull;
        t55_call(c, 0x029a3860ull, 0x029a3558ull);
    }
    if (t55_atomic_fetch_add32_relaxed(c, rw, 1u) == 0u) {
        if (__builtin_expect(t55_atomic_fetch_add32_relaxed(c, rw + 0xa0ull, 1u) != 0u, 0)) {
            c->x[0] = rw + 0x58ull;
            t55_call(c, 0x029a3860ull, 0x029a358cull);
        }
    }
    if (__builtin_expect(t55_atomic_fetch_add32_relaxed(c, gate, 0xffffffffu) != 1u, 0)) {
        c->x[0] = rw + 8ull;
        t55_call(c, 0x029a3870ull, 0x029a35c8ull);
    }
#ifdef __WIIU__
    __asm__ __volatile__("isync" ::: "memory");
#endif
}

// Inline 0x029a35d0: sead::ReadWriteLock::readUnlock (16i, matches t30_ui_draw.c)
// Single release `lwsync` before unlock + relaxed rA==0 inline PPC lwarx/stwcx. LE subs!
ACNH_ALWAYS_INLINE void t55_rwlock_read_unlock(Cpu *c, uint64_t rw, uint64_t ret_lr) {
    (void)ret_lr;
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
#endif
    if (t55_atomic_fetch_add32_relaxed(c, rw, 0xffffffffu) == 1u) {
        if (__builtin_expect(t55_atomic_fetch_add32_relaxed(c, rw + 0xa0ull, 0xffffffffu) != 1u, 0)) {
            c->x[0] = rw + 0x58ull;
            t55_call(c, 0x029a3870ull, 0x029a3610ull);
        }
    }
}
#else
#define t55_call_hle(c, fn, target, ret_lr) t55_call((c), (target), (ret_lr))
#define t55_tailcall_hle(c, fn, target)     t55_tailcall((c), (target))

ACNH_ALWAYS_INLINE void t55_rwlock_read_lock(Cpu *c, uint64_t rw, uint64_t ret_lr) {
    c->x[0] = rw;
    t55_call(c, 0x029a3520ull, ret_lr);
}

ACNH_ALWAYS_INLINE void t55_rwlock_read_unlock(Cpu *c, uint64_t rw, uint64_t ret_lr) {
    c->x[0] = rw;
    t55_call(c, 0x029a35d0ull, ret_lr);
}
#endif

// Parameter<T>::ptr() virtual call at vt[+0xf0] — fast-paths #1 PC 0x01050110 (obj + 0x24u)!
ACNH_ALWAYS_INLINE uint64_t t55_call_param_ptr(Cpu *c, uint64_t obj, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint32_t       vt  = t55_ldp32(m, (uint32_t)obj);
    uint64_t       vfn = t55_ld64(m, vt + 0xf0u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x01050110ull, 1)) {
        return obj + 0x24ull;
    }
#endif
    c->x[0] = obj;
    t55_call(c, vfn, ret_lr);
    return c->x[0];
}

// Exact ARM64 fsqrt + NaN check -> bl 0x0320e570 (sqrtf)
ACNH_ALWAYS_INLINE float t55_fsqrt_checked(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
    if (__builtin_expect(isnan(r), 0)) {
        t55_v_setf32(&c->v[0], x);
        t55_call(c, 0x0320e570ull, ret_lr);
        r = t55_v_getf32(&c->v[0]);
    }
    return r;
}

// ============================================================================
// Group 1: 5 Verified 1-Insn `ret` No-Ops in Cold RPLs
// ============================================================================
ACNH_HOT void hle_game_0173b8b0(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_0173b8c0(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02c5ea90(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02c6ae80(Cpu *c) { (void)c; }
ACNH_HOT void hle_game_02129b20(Cpu *c) { (void)c; }

// ============================================================================
// Group 2: eui::ScreenMgr::calcPrePost 7 Callees + 6 Hot eui::Screen Vtable Callees
// ============================================================================

// 6. 0x02da4960: eui::Screen recursive cleanup walk (hot_0_t2_053.c:696)
ACNH_HOT void hle_game_02da4960(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x19 = c->x[0];
    uint64_t       rw  = x19 + 0x110ull;

    t55_rwlock_read_lock(c, rw, 0x02da4988ull);
    uint64_t head = x19 + 0x60ull;
    uint64_t node = t55_ld64(m, (uint32_t)head);
    uint64_t next = t55_ld64(m, (uint32_t)node);
    int64_t  off  = (int64_t)(int32_t)t55_ld32(m, (uint32_t)head + 0x14u);
    t55_rwlock_read_unlock(c, rw, 0x02da49a0ull);

    if (node != head) {
        uint64_t cur = node - (uint64_t)off;
        uint64_t end = head - (uint64_t)off;
        do {
            c->x[0] = cur;
            t55_call_hle(c, hle_game_02da4960, 0x02da4960ull, 0x02da49bcull);

            t55_rwlock_read_lock(c, rw, 0x02da49c4ull);
            cur  = next - (uint64_t)off;
            next = t55_ld64(m, (uint32_t)next);
            t55_rwlock_read_unlock(c, rw, 0x02da49d4ull);
        } while (cur != end);
    }

    uint32_t st = t55_ld32(m, (uint32_t)x19 + 0x48u) - 5u;
    if (st < 3u) {
        c->x[0] = x19;
        t55_tailcall(c, 0x02da43d0ull);
    }
}

// 7. 0x02ef0990: eui pause/mask manager vt[+0x10] thunk (hot_0_t2_053.c:937)
ACNH_HOT void hle_game_02ef0990(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       x0 = c->x[0];
    uint32_t       vt = t55_ldp32(m, (uint32_t)x0);
    uint64_t       fn = (uint64_t)t55_ld32(m, vt + 0x10u);
    c->x[1]           = x0 + 0x8ull;
    c->x[2]           = x0 + 0x10ull;
    c->x[3]           = fn;
    c->x[8]           = (uint64_t)vt;
#ifndef GAME_HOT_HLE_STANDALONE
    if (t55_is_noop_ret_vfn(fn)) {
        return;
    }
#endif
    t55_tailcall(c, fn);
}

// 8. 0x02da4790: eui::Screen recursive active/pause tree walk (hot_0_t2_053.c:630)
ACNH_HOT void hle_game_02da4790(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t w20 = (uint32_t)c->x[1];

    if (t55_ld32(m, (uint32_t)x19 + 0x48u) == 3u) {
        c->x[0] = x19;
        t55_call(c, 0x02da4890ull, 0x02da47c0ull);
    }

    uint64_t flag_va = x19 + 0x50ull;
    if ((w20 & 1u) != 0u) {
        uint32_t g_mgr = t55_ldp32(m, 0x042d0c80u);
        uint32_t mgr   = t55_ldp32(m, g_mgr);
        uint32_t p418  = t55_ldp32(m, mgr + 0x418u);
        uint32_t mask  = t55_ld32(m, p418 + 0x8u);
        uint32_t bits  = t55_ld32(m, (uint32_t)x19 + 0x4cu);
        if ((mask & bits) == 0u) {
            uint32_t st = t55_ld32(m, (uint32_t)x19 + 0x48u);
            t55_st8(m, (uint32_t)flag_va, (st != 3u) ? 1u : 0u);
            if (st != 3u) {
                t55_st32(m, (uint32_t)x19 + 0x54u, t55_ld32(m, (uint32_t)x19 + 0x54u) + 1u);
            }
        } else {
            t55_st8(m, (uint32_t)flag_va, 0u);
        }
    } else {
        t55_st8(m, (uint32_t)flag_va, 0u);
    }

    uint64_t rw = x19 + 0x110ull;
    t55_rwlock_read_lock(c, rw, 0x02da47f8ull);
    uint64_t head = x19 + 0x60ull;
    int64_t  off  = (int64_t)(int32_t)t55_ld32(m, (uint32_t)x19 + 0x74u);
    uint64_t node = t55_ld64(m, (uint32_t)x19 + 0x68u);
    t55_rwlock_read_unlock(c, rw, 0x02da480cull);

    if (node != head) {
        uint64_t cur = node - (uint64_t)off;
        uint64_t end = head - (uint64_t)off;
        do {
            c->x[0] = cur;
            c->x[1] = (uint64_t)t55_ld8(m, (uint32_t)flag_va);
            t55_call_hle(c, hle_game_02da4790, 0x02da4790ull, 0x02da482cull);

            t55_rwlock_read_lock(c, rw, 0x02da4834ull);
            uint64_t nxt = t55_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
            cur = nxt - (uint64_t)off;
            t55_rwlock_read_unlock(c, rw, 0x02da4848ull);
        } while (cur != end);
    }
}

// 9. 0x02d98200: eui input/controller state reset + vt[+0x18] + bitmask pass (hot_0_t2_053.c:526)
ACNH_HOT void hle_game_02d98200(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    int32_t cnt = (int32_t)t55_ld32(m, u19 + 0x8u);
    if (cnt >= 1) {
        uint32_t g_vec = t55_ldp32(m, 0x042d1748u);
        uint64_t idx   = 0ull;
        uint64_t boff  = 0ull;
        do {
            uint64_t base = t55_ld64(m, u19 + 0x10u);
            uint32_t elem = (uint32_t)((idx < (uint64_t)(uint32_t)cnt) ? (base + boff) : base);
            uint32_t v0   = t55_ld32(m, g_vec);
            uint32_t v1   = t55_ld32(m, g_vec + 4u);
            t55_st32(m, elem + 0x00u, 0u);
            t55_st32(m, elem + 0x04u, v0);
            t55_st32(m, elem + 0x08u, v1);
            t55_st32(m, elem + 0x0cu, v0);
            t55_st32(m, elem + 0x10u, v1);
            t55_st32(m, elem + 0x14u, v0);
            t55_st32(m, elem + 0x18u, v1);
            t55_st32(m, elem + 0x1cu, v0);
            t55_st32(m, elem + 0x20u, v1);
            t55_st16(m, elem + 0x24u, 0u);
            t55_st32(m, elem + 0x28u, v0);
            t55_st32(m, elem + 0x2cu, v1);
            t55_st32(m, elem + 0x30u, v0);
            t55_st32(m, elem + 0x34u, v1);
            t55_st8(m,  elem + 0x38u, 0u);
            t55_st8(m,  elem + 0x44u, 0u);
            t55_st64(m, elem + 0x3cu, 0ull);
            cnt  = (int32_t)t55_ld32(m, u19 + 0x8u);
            idx += 1ull;
            boff += 0x48ull;
        } while ((int64_t)idx < (int64_t)cnt);
    }

    {
        uint32_t vt  = t55_ldp32(m, u19);
        uint64_t vfn = t55_ld64(m, vt + 0x18u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t55_is_noop_ret_vfn(vfn)) {
            t55_call(c, vfn, 0x02d98298ull);
        }
#else
        t55_call(c, vfn, 0x02d98298ull);
#endif
    }

    cnt = (int32_t)t55_ld32(m, u19 + 0x8u);
    if (cnt >= 1) {
        uint64_t base = t55_ld64(m, u19 + 0x10u);
        uint32_t mask = 0u;
        uint64_t cur  = base;
        for (int64_t i = 0; i < (int64_t)cnt; i++) {
            uint32_t elem = (uint32_t)(((uint64_t)i < (uint64_t)(uint32_t)cnt) ? cur : base);
            cur += 0x48ull;
            if (t55_ld8(m, elem + 0x38u) != 0u) {
                mask |= (1u << ((uint32_t)i & 31u));
            }
        }
        uint64_t idx  = 0ull;
        uint64_t boff = 0ull;
        do {
            if ((mask & (1u << ((uint32_t)idx & 31u))) != 0u) {
                uint64_t b0 = t55_ld64(m, u19 + 0x10u);
                uint32_t e0 = (uint32_t)((idx < (uint64_t)(uint32_t)cnt) ? (b0 + boff) : b0);
                t55_st32(m, e0 + 0x3cu, 0xffffffffu);

                cnt = (int32_t)t55_ld32(m, u19 + 0x8u);
                uint64_t b1 = t55_ld64(m, u19 + 0x10u);
                uint32_t e1 = (uint32_t)((idx < (uint64_t)(uint32_t)cnt) ? (b1 + boff) : b1);
                t55_st32(m, e1 + 0x40u, 0xffffffffu);

                cnt = (int32_t)t55_ld32(m, u19 + 0x8u);
                uint64_t b2 = t55_ld64(m, u19 + 0x10u);
                uint32_t e2 = (uint32_t)((idx < (uint64_t)(uint32_t)cnt) ? (b2 + boff) : b2);
                t55_st8(m, e2 + 0x44u, 1u);

                cnt = (int32_t)t55_ld32(m, u19 + 0x8u);
            }
            idx  += 1ull;
            boff += 0x48ull;
        } while ((int64_t)idx < (int64_t)cnt);
    }
}

// 13. 0x02da5580 (5i, main_p7): eui::Screen vt[+0x48] (143/143 classes)
ACNH_HOT void hle_game_02da5580(Cpu *c) {
    uint64_t p = t55_ld64(c->mem, (uint32_t)c->x[0] + 0x210u);
    c->x[0] = p;
    if (p == 0ull) {
        return;
    }
    c->x[2] = (uint64_t)((uint32_t)c->x[2] & 1u);
    t55_tailcall(c, 0x02d99010ull);
}

// 14. 0x02da55a0 (5i, main_p7): eui::Screen vt[+0x50] (143/143 classes)
ACNH_HOT void hle_game_02da55a0(Cpu *c) {
    uint64_t p = t55_ld64(c->mem, (uint32_t)c->x[0] + 0x210u);
    c->x[0] = p;
    if (p == 0ull) {
        return;
    }
    c->x[2] = (uint64_t)((uint32_t)c->x[2] & 1u);
    t55_tailcall(c, 0x02d99230ull);
}

// 15. 0x02da55c0 (22i, main_p7): eui::Screen vt[+0x58] (143/143 classes)
ACNH_HOT void hle_game_02da55c0(Cpu *c) {
    const uint8_t *m    = c->mem;
    uint64_t       self = c->x[0];
    uint64_t       head = self + 0x1c8ull;
    uint64_t       node = t55_ld64(m, (uint32_t)self + 0x1d0u);
    if (node == head) {
        return;
    }
    int64_t  off = (int64_t)(int32_t)t55_ld32(m, (uint32_t)self + 0x1dcu);
    uint64_t end = head - (uint64_t)off;
    uint64_t cur = node - (uint64_t)off;
    do {
        c->x[0] = cur;
        t55_call(c, 0x02cb05f0ull, 0x02da55f8ull);
        uint64_t nxt = t55_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
        cur = nxt - (uint64_t)off;
    } while (cur != end);
}

// 17. 0x0266eb30 (36i, main_p5): eui::Screen vt[+0xb8] (141/143 classes)
ACNH_HOT void hle_game_0266eb30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    int32_t  cnt = (int32_t)t55_ld32(m, u19 + 0x510u);
    if (cnt < 1) {
        return;
    }
    uint64_t i = 0ull;
    do {
        uint64_t arr = t55_ld64(m, u19 + 0x518u);
        uint64_t idx = (i < (uint64_t)(uint32_t)cnt) ? i : 0ull;
        if (t55_ld8(m, (uint32_t)(arr + idx)) != 0u) {
            uint64_t fn148 = t55_ld64(m, t55_ldp32(m, u19) + 0x148u);
            c->x[0] = x19;
            c->x[1] = (uint64_t)(uint32_t)i;
            t55_call(c, fn148, 0x0266eb78ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                uint64_t cnt2 = (uint64_t)t55_ld32(m, u19 + 0x510u);
                uint64_t arr2 = t55_ld64(m, u19 + 0x518u);
                uint64_t idx2 = (i < cnt2) ? i : 0ull;
                t55_st8(m, (uint32_t)(arr2 + idx2), 0u);
                uint64_t fn120 = t55_ld64(m, t55_ldp32(m, u19) + 0x120u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)(uint32_t)i;
#ifndef GAME_HOT_HLE_STANDALONE
                if (!t55_is_noop_ret_vfn(fn120)) {
                    t55_call(c, fn120, 0x0266eba4ull);
                }
#else
                t55_call(c, fn120, 0x0266eba4ull);
#endif
            }
        }
        cnt = (int32_t)t55_ld32(m, u19 + 0x510u);
        i  += 1ull;
    } while ((int64_t)i < (int64_t)cnt);
}

// 18. 0x0266ebc0 (37i, main_p5): eui::Screen vt[+0xc0] (141/143 classes)
ACNH_HOT void hle_game_0266ebc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    int32_t  cnt = (int32_t)t55_ld32(m, u19 + 0x520u);
    if (cnt < 1) {
        return;
    }
    uint64_t i = 0ull;
    do {
        uint64_t arr = t55_ld64(m, u19 + 0x528u);
        uint64_t idx = (i < (uint64_t)(uint32_t)cnt) ? i : 0ull;
        if (t55_ld8(m, (uint32_t)(arr + idx)) != 0u) {
            uint64_t fn148 = t55_ld64(m, t55_ldp32(m, u19) + 0x148u);
            c->x[0] = x19;
            c->x[1] = (uint64_t)(uint32_t)i;
            t55_call(c, fn148, 0x0266ec08ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                uint64_t cnt2 = (uint64_t)t55_ld32(m, u19 + 0x520u);
                uint64_t arr2 = t55_ld64(m, u19 + 0x528u);
                uint64_t idx2 = (i < cnt2) ? i : 0ull;
                t55_st8(m, (uint32_t)(arr2 + idx2), 0u);
                uint64_t fn130 = t55_ld64(m, t55_ldp32(m, u19) + 0x130u);
                c->x[0] = x19;
                c->x[1] = 1ull;
                c->x[2] = (uint64_t)(uint32_t)i;
#ifndef GAME_HOT_HLE_STANDALONE
                if (!t55_is_noop_ret_vfn(fn130)) {
                    t55_call(c, fn130, 0x0266ec38ull);
                }
#else
                t55_call(c, fn130, 0x0266ec38ull);
#endif
            }
        }
        cnt = (int32_t)t55_ld32(m, u19 + 0x520u);
        i  += 1ull;
    } while ((int64_t)i < (int64_t)cnt);
}

// 16. 0x0266eca0 (18i, main_p5): eui::Screen vt[+0xa0] (141/143 classes)
ACNH_HOT void hle_game_0266eca0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    {
        uint64_t fn = t55_ld64(m, t55_ldp32(m, u19) + 0xb8u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn == 0x0266eb30ull, 1)) {
            t55_call_hle(c, hle_game_0266eb30, 0x0266eb30ull, 0x0266ecbcull);
        } else if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x0266ecbcull);
        }
#else
        t55_call(c, fn, 0x0266ecbcull);
#endif
    }
    {
        uint64_t fn = t55_ld64(m, t55_ldp32(m, u19) + 0xc0u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(fn == 0x0266ebc0ull, 1)) {
            t55_call_hle(c, hle_game_0266ebc0, 0x0266ebc0ull, 0x0266ecccull);
        } else if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x0266ecccull);
        }
#else
        t55_call(c, fn, 0x0266ecccull);
#endif
    }
    {
        uint64_t fn = t55_ld64(m, t55_ldp32(m, u19) + 0x108u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(!t55_is_noop_ret_vfn(fn), 0)) {
            t55_call(c, fn, 0x0266ecdcull);
        }
#else
        t55_call(c, fn, 0x0266ecdcull);
#endif
    }
    t55_st64(m, u19 + 0x508u, 0ull);
}

// 10. 0x02da4a20: eui::Screen recursive pre-input walk -> tail vt[+0x48] (hot_0_t2_053.c:743)
ACNH_HOT void hle_game_02da4a20(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x20 = c->x[0];
    if (t55_ld32(m, (uint32_t)x20 + 0x48u) == 3u) {
        return;
    }

    uint64_t x19 = c->x[1];
    uint32_t w21;
    if (((uint32_t)c->x[2] & 1u) != 0u) {
        w21 = 1u;
    } else {
        uint32_t g_mgr = t55_ldp32(m, 0x042d0c80u);
        uint32_t mgr   = t55_ldp32(m, g_mgr);
        uint32_t p418  = t55_ldp32(m, mgr + 0x418u);
        uint32_t mask  = t55_ld32(m, p418 + 0x8u);
        uint32_t bits  = t55_ld32(m, (uint32_t)x20 + 0x4cu);
        w21 = ((mask & bits) != 0u) ? 1u : 0u;
    }

    uint64_t rw = x20 + 0x110ull;
    t55_rwlock_read_lock(c, rw, 0x02da4a8cull);
    uint64_t head = x20 + 0x60ull;
    uint64_t node = t55_ld64(m, (uint32_t)head);
    int64_t  off  = (int64_t)(int32_t)t55_ld32(m, (uint32_t)head + 0x14u);
    t55_rwlock_read_unlock(c, rw, 0x02da4aa0ull);

    if (node != head) {
        uint64_t cur = node - (uint64_t)off;
        uint64_t end = head - (uint64_t)off;
        do {
            c->x[0] = cur;
            c->x[1] = x19;
            c->x[2] = (uint64_t)w21;
            t55_call_hle(c, hle_game_02da4a20, 0x02da4a20ull, 0x02da4ac4ull);

            t55_rwlock_read_lock(c, rw, 0x02da4accull);
            uint64_t prev = t55_ld64(m, (uint32_t)(cur + (uint64_t)off));
            cur = prev - (uint64_t)off;
            t55_rwlock_read_unlock(c, rw, 0x02da4adcull);
        } while (cur != end);
    }

    uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x20) + 0x48u);
    c->x[0]      = x20;
    c->x[1]      = x19;
    c->x[2]      = (uint64_t)w21;
    c->x[3]      = vfn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x02da5580ull, 1)) {
        t55_tailcall_hle(c, hle_game_02da5580, 0x02da5580ull);
        return;
    }
    if (t55_is_noop_ret_vfn(vfn)) {
        return;
    }
#endif
    t55_tailcall(c, vfn);
}

// 11. 0x02da4b20: eui::Screen recursive post-input walk -> tail vt[+0x50] (hot_0_t2_053.c:803)
ACNH_HOT void hle_game_02da4b20(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x20 = c->x[0];
    if (t55_ld32(m, (uint32_t)x20 + 0x48u) == 3u) {
        return;
    }

    uint64_t x19 = c->x[1];
    uint32_t w21;
    if (((uint32_t)c->x[2] & 1u) != 0u) {
        w21 = 1u;
    } else {
        uint32_t g_mgr = t55_ldp32(m, 0x042d0c80u);
        uint32_t mgr   = t55_ldp32(m, g_mgr);
        uint32_t p418  = t55_ldp32(m, mgr + 0x418u);
        uint32_t mask  = t55_ld32(m, p418 + 0x8u);
        uint32_t bits  = t55_ld32(m, (uint32_t)x20 + 0x4cu);
        w21 = ((mask & bits) != 0u) ? 1u : 0u;
    }

    uint64_t rw = x20 + 0x110ull;
    t55_rwlock_read_lock(c, rw, 0x02da4b8cull);
    uint64_t head = x20 + 0x60ull;
    uint64_t node = t55_ld64(m, (uint32_t)head);
    int64_t  off  = (int64_t)(int32_t)t55_ld32(m, (uint32_t)head + 0x14u);
    t55_rwlock_read_unlock(c, rw, 0x02da4ba0ull);

    if (node != head) {
        uint64_t cur = node - (uint64_t)off;
        uint64_t end = head - (uint64_t)off;
        do {
            c->x[0] = cur;
            c->x[1] = x19;
            c->x[2] = (uint64_t)w21;
            t55_call_hle(c, hle_game_02da4b20, 0x02da4b20ull, 0x02da4bc4ull);

            t55_rwlock_read_lock(c, rw, 0x02da4bccull);
            uint64_t prev = t55_ld64(m, (uint32_t)(cur + (uint64_t)off));
            cur = prev - (uint64_t)off;
            t55_rwlock_read_unlock(c, rw, 0x02da4bdcull);
        } while (cur != end);
    }

    uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x20) + 0x50u);
    c->x[0]      = x20;
    c->x[1]      = x19;
    c->x[2]      = (uint64_t)w21;
    c->x[3]      = vfn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x02da55a0ull, 1)) {
        t55_tailcall_hle(c, hle_game_02da55a0, 0x02da55a0ull);
        return;
    }
    if (t55_is_noop_ret_vfn(vfn)) {
        return;
    }
#endif
    t55_tailcall(c, vfn);
}

// 12. 0x02da4c20: eui::Screen recursive pre-calc walk -> vt[+0xa0] & vt[+0x58] (hot_0_t2_053.c:863)
ACNH_HOT void hle_game_02da4c20(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x20 = c->x[0];
    if (t55_ld8(m, (uint32_t)x20 + 0x50u) == 0u) {
        return;
    }

    {
        uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x20) + 0xa0u);
        c->x[0] = x20;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(vfn == 0x0266eca0ull, 1)) {
            t55_call_hle(c, hle_game_0266eca0, 0x0266eca0ull, 0x02da4c4cull);
        } else if (!t55_is_noop_ret_vfn(vfn)) {
            t55_call(c, vfn, 0x02da4c4cull);
        }
#else
        t55_call(c, vfn, 0x02da4c4cull);
#endif
    }
    {
        uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x20) + 0x58u);
        c->x[0] = x20;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(vfn == 0x02da55c0ull, 1)) {
            t55_call_hle(c, hle_game_02da55c0, 0x02da55c0ull, 0x02da4c5cull);
        } else if (!t55_is_noop_ret_vfn(vfn)) {
            t55_call(c, vfn, 0x02da4c5cull);
        }
#else
        t55_call(c, vfn, 0x02da4c5cull);
#endif
    }

    uint64_t rw = x20 + 0x110ull;
    t55_rwlock_read_lock(c, rw, 0x02da4c68ull);
    uint64_t head = x20 + 0x60ull;
    int64_t  off  = (int64_t)(int32_t)t55_ld32(m, (uint32_t)x20 + 0x74u);
    uint64_t node = t55_ld64(m, (uint32_t)x20 + 0x68u);
    t55_rwlock_read_unlock(c, rw, 0x02da4c7cull);

    if (node != head) {
        uint64_t cur = node - (uint64_t)off;
        uint64_t end = head - (uint64_t)off;
        do {
            c->x[0] = cur;
            t55_call_hle(c, hle_game_02da4c20, 0x02da4c20ull, 0x02da4c98ull);

            t55_rwlock_read_lock(c, rw, 0x02da4ca0ull);
            uint64_t nxt = t55_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
            cur = nxt - (uint64_t)off;
            t55_rwlock_read_unlock(c, rw, 0x02da4cb4ull);
        } while (cur != end);
    }
}

// ============================================================================
// Group 3: WorldEnvMgr Slow-Chunk HLE Pack (5 PCs)
// ============================================================================

// Slow path for once-initialized C++ static RTTI guard (acquires + runs __cxa_guard_acquire/release).
static __attribute__((noinline, cold)) void t55_ensure_rtti_guard_slow(
    Cpu *c, uint32_t guard_va, uint32_t rtti_va,
    uint64_t vt_val, uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t *m = c->mem;
    if ((t55_ldarb(m, guard_va) & 1u) != 0u) {
        return;
    }
    c->x[0] = (uint64_t)guard_va;
    t55_call(c, 0x0320e3e0ull, lr_acq);
    if ((uint32_t)c->x[0] != 0u) {
        t55_st64(m, rtti_va, vt_val);
        c->x[0] = (uint64_t)guard_va;
        t55_call(c, 0x0320e3f0ull, lr_rel);
    }
}

// Helper: ensure C++ static RTTI guard for ParameterObj::lerp (0x01768dc0)
// Checks once-initialized guard byte with a relaxed load first (0 isyncs on hot path!).
ACNH_ALWAYS_INLINE void t55_ensure_rtti_guard(Cpu *c, uint32_t guard_va, uint32_t rtti_va,
                                              uint64_t vt_val, uint64_t lr_acq, uint64_t lr_rel) {
    uint8_t val = __atomic_load_n(c->mem + guard_va, __ATOMIC_RELAXED);
    if (__builtin_expect((val & 1u) != 0u, 1)) {
        return;
    }
    t55_ensure_rtti_guard_slow(c, guard_va, rtti_va, vt_val, lr_acq, lr_rel);
}

// Helper: virtual checkDerivedRuntimeTypeInfo at vt[+0x10]
ACNH_ALWAYS_INLINE uint32_t t55_check_rtti(Cpu *c, uint64_t obj, uint64_t rtti_va, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint64_t       vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)obj) + 0x10u);
    c->x[0]            = obj;
    c->x[1]            = rtti_va;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x029eb740ull, 0)) {
        t55_call_hle(c, hle_game_029eb740, 0x029eb740ull, ret_lr);
        return (uint32_t)c->x[0] & 1u;
    }
#endif
    t55_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0] & 1u;
}

// 21. 0x01768dc0: ParameterObj::lerp (hot_0_t1_005.c:633)
static void t55_param_obj_lerp_impl(Cpu *c, uint64_t dst_obj, uint64_t src_a_obj,
                                    uint64_t src_b_obj, float t) {
    uint8_t *m   = c->mem;
    uint64_t x19 = t55_ld64(m, (uint32_t)dst_obj + 0x28u);
    if (x19 == 0ull) {
        return;
    }

    float    one_minus_t = 1.0f - t;
    uint64_t vt_param    = t55_ld64(m, 0x042d1888u) + 0x10ull;
    uint64_t vt_pobj     = t55_ld64(m, 0x042d1860u) + 0x10ull;

    uint32_t g_f32  = t55_ldp32(m, 0x042d1c10u); uint32_t r_f32  = t55_ldp32(m, 0x042d1c18u);
    uint32_t g_s32  = t55_ldp32(m, 0x042d2830u); uint32_t r_s32  = t55_ldp32(m, 0x042d2838u);
    uint32_t g_u32  = t55_ldp32(m, 0x042d7c60u); uint32_t r_u32  = t55_ldp32(m, 0x042d7c68u);
    uint32_t g_v2   = t55_ldp32(m, 0x042e7128u); uint32_t r_v2   = t55_ldp32(m, 0x042e7130u);
    uint32_t g_v3   = t55_ldp32(m, 0x042d1890u); uint32_t r_v3   = t55_ldp32(m, 0x042d1898u);
    uint32_t g_v4   = t55_ldp32(m, 0x042d2850u); uint32_t r_v4   = t55_ldp32(m, 0x042d2858u);
    uint32_t g_c4   = t55_ldp32(m, 0x042d2310u); uint32_t r_c4   = t55_ldp32(m, 0x042d2318u);
    uint32_t g_pobj = t55_ldp32(m, 0x042d1850u); uint32_t r_pobj = t55_ldp32(m, 0x042d1858u);

    uint64_t pa_slot = src_a_obj + 0x28ull;
    uint64_t pb_slot = src_b_obj + 0x28ull;

    do {
        uint64_t x20 = t55_ld64(m, (uint32_t)pa_slot);
        uint64_t x21 = t55_ld64(m, (uint32_t)pb_slot);

        // Type 1: float
        t55_ensure_rtti_guard(c, g_f32, r_f32, vt_param, 0x01768f10ull, 0x01768f30ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_f32, 0x01768eb8ull) != 0u) {
            t55_ensure_rtti_guard(c, g_f32, r_f32, vt_param, 0x01768f40ull, 0x01768f68ull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_f32, 0x01768ee8ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_f32, r_f32, vt_param, 0x017690b0ull, 0x017690d8ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_f32, 0x01768f9cull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa  = t55_call_param_ptr(c, ma,  0x01768fbcull);
                uint64_t pb  = t55_call_param_ptr(c, mb,  0x01768fd0ull);
                float    res = (one_minus_t * t55_ldf32(m, (uint32_t)pa)) + (t55_ldf32(m, (uint32_t)pb) * t);
                uint64_t pd  = t55_call_param_ptr(c, x19, 0x01768ff4ull);
                t55_stf32(m, (uint32_t)pd, res);
            }
        }

        // Type 2: int32
        t55_ensure_rtti_guard(c, g_s32, r_s32, vt_param, 0x01769078ull, 0x017690a0ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_s32, 0x01769020ull) != 0u) {
            t55_ensure_rtti_guard(c, g_s32, r_s32, vt_param, 0x017690ecull, 0x01769114ull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_s32, 0x01769050ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_s32, r_s32, vt_param, 0x01769268ull, 0x01769290ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_s32, 0x01769148ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa  = t55_call_param_ptr(c, ma,  0x01769168ull);
                uint64_t pb  = t55_call_param_ptr(c, mb,  0x0176917cull);
                float    fa  = one_minus_t * (float)(int32_t)t55_ld32(m, (uint32_t)pa);
                float    fb  = (float)(int32_t)t55_ld32(m, (uint32_t)pb) * t;
                int32_t  res = t55_fcvtzs_s32(fa + fb);
                uint64_t pd  = t55_call_param_ptr(c, x19, 0x017691acull);
                t55_st32(m, (uint32_t)pd, (uint32_t)res);
            }
        }

        // Type 3: uint32
        t55_ensure_rtti_guard(c, g_u32, r_u32, vt_param, 0x01769230ull, 0x01769258ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_u32, 0x017691d8ull) != 0u) {
            t55_ensure_rtti_guard(c, g_u32, r_u32, vt_param, 0x017692a4ull, 0x017692ccull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_u32, 0x01769208ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_u32, r_u32, vt_param, 0x01769400ull, 0x01769428ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_u32, 0x01769300ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa  = t55_call_param_ptr(c, ma,  0x01769320ull);
                uint64_t pb  = t55_call_param_ptr(c, mb,  0x01769334ull);
                float    fa  = one_minus_t * (float)t55_ld32(m, (uint32_t)pa);
                float    fb  = (float)t55_ld32(m, (uint32_t)pb) * t;
                uint32_t res = t55_fcvtzu_u32(fa + fb);
                uint64_t pd  = t55_call_param_ptr(c, x19, 0x01769364ull);
                t55_st32(m, (uint32_t)pd, res);
            }
        }

        // Type 4: Vec2f
        t55_ensure_rtti_guard(c, g_v2, r_v2, vt_param, 0x017693ccull, 0x017693f0ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_v2, 0x01769388ull) != 0u) {
            t55_ensure_rtti_guard(c, g_v2, r_v2, vt_param, 0x01769438ull, 0x0176945cull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_v2, 0x017693b0ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_v2, r_v2, vt_param, 0x01769584ull, 0x017695a8ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_v2, 0x01769488ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa = t55_call_param_ptr(c, ma,  0x017694a8ull);
                uint64_t pb = t55_call_param_ptr(c, mb,  0x017694bcull);
                float    r0 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0u)) + (t55_ldf32(m, (uint32_t)pb + 0u) * t);
                float    r1 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 4u)) + (t55_ldf32(m, (uint32_t)pb + 4u) * t);
                uint64_t pd = t55_call_param_ptr(c, x19, 0x017694ecull);
                t55_stf32(m, (uint32_t)pd + 0u, r0);
                t55_stf32(m, (uint32_t)pd + 4u, r1);
            }
        }

        // Type 5: Vec3f
        t55_ensure_rtti_guard(c, g_v3, r_v3, vt_param, 0x01769554ull, 0x01769578ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_v3, 0x01769510ull) != 0u) {
            t55_ensure_rtti_guard(c, g_v3, r_v3, vt_param, 0x017695b8ull, 0x017695dcull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_v3, 0x01769538ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_v3, r_v3, vt_param, 0x0176971cull, 0x01769740ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_v3, 0x01769608ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa = t55_call_param_ptr(c, ma,  0x01769628ull);
                uint64_t pb = t55_call_param_ptr(c, mb,  0x0176963cull);
                float    r0 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0u)) + (t55_ldf32(m, (uint32_t)pb + 0u) * t);
                float    r1 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 4u)) + (t55_ldf32(m, (uint32_t)pb + 4u) * t);
                float    r2 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 8u)) + (t55_ldf32(m, (uint32_t)pb + 8u) * t);
                uint64_t pd = t55_call_param_ptr(c, x19, 0x01769680ull);
                t55_stf32(m, (uint32_t)pd + 0u, r0);
                t55_stf32(m, (uint32_t)pd + 4u, r1);
                t55_stf32(m, (uint32_t)pd + 8u, r2);
            }
        }

        // Type 6: Vec4f
        t55_ensure_rtti_guard(c, g_v4, r_v4, vt_param, 0x017696ecull, 0x01769710ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_v4, 0x017696a8ull) != 0u) {
            t55_ensure_rtti_guard(c, g_v4, r_v4, vt_param, 0x01769750ull, 0x01769774ull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_v4, 0x017696d0ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_v4, r_v4, vt_param, 0x017698c0ull, 0x017698e4ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_v4, 0x017697a0ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa = t55_call_param_ptr(c, ma,  0x017697c0ull);
                uint64_t pb = t55_call_param_ptr(c, mb,  0x017697d4ull);
                float    r0 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x0u)) + (t55_ldf32(m, (uint32_t)pb + 0x0u) * t);
                float    r1 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x4u)) + (t55_ldf32(m, (uint32_t)pb + 0x4u) * t);
                float    r2 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x8u)) + (t55_ldf32(m, (uint32_t)pb + 0x8u) * t);
                float    r3 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0xcu)) + (t55_ldf32(m, (uint32_t)pb + 0xcu) * t);
                uint64_t pd = t55_call_param_ptr(c, x19, 0x01769824ull);
                t55_stf32(m, (uint32_t)pd + 0x0u, r0);
                t55_stf32(m, (uint32_t)pd + 0x4u, r1);
                t55_stf32(m, (uint32_t)pd + 0x8u, r2);
                t55_stf32(m, (uint32_t)pd + 0xcu, r3);
            }
        }

        // Type 7: Color4f
        t55_ensure_rtti_guard(c, g_c4, r_c4, vt_param, 0x01769890ull, 0x017698b4ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_c4, 0x0176984cull) != 0u) {
            t55_ensure_rtti_guard(c, g_c4, r_c4, vt_param, 0x017698f4ull, 0x01769918ull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_c4, 0x01769874ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_c4, r_c4, vt_param, 0x01769a5cull, 0x01769a80ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_c4, 0x01769944ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
                uint64_t pa = t55_call_param_ptr(c, ma,  0x01769964ull);
                uint64_t pb = t55_call_param_ptr(c, mb,  0x01769978ull);
                float    r0 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x0u)) + (t55_ldf32(m, (uint32_t)pb + 0x0u) * t);
                float    r1 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x4u)) + (t55_ldf32(m, (uint32_t)pb + 0x4u) * t);
                float    r2 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0x8u)) + (t55_ldf32(m, (uint32_t)pb + 0x8u) * t);
                float    r3 = (one_minus_t * t55_ldf32(m, (uint32_t)pa + 0xcu)) + (t55_ldf32(m, (uint32_t)pb + 0xcu) * t);
                uint64_t pd = t55_call_param_ptr(c, x19, 0x017699c8ull);
                t55_stf32(m, (uint32_t)pd + 0x0u, r0);
                t55_stf32(m, (uint32_t)pd + 0x4u, r1);
                t55_stf32(m, (uint32_t)pd + 0x8u, r2);
                t55_stf32(m, (uint32_t)pd + 0xcu, r3);
            }
        }

        // Type 8: nested ParameterObj (recursive!)
        t55_ensure_rtti_guard(c, g_pobj, r_pobj, vt_pobj, 0x01769a34ull, 0x01769a50ull);
        if (t55_check_rtti(c, x19, (uint64_t)r_pobj, 0x017699f0ull) != 0u) {
            t55_ensure_rtti_guard(c, g_pobj, r_pobj, vt_pobj, 0x01769a90ull, 0x01769ab4ull);
            uint64_t ma = (x20 != 0ull && t55_check_rtti(c, x20, (uint64_t)r_pobj, 0x01769a18ull) != 0u) ? x20 : 0ull;
            t55_ensure_rtti_guard(c, g_pobj, r_pobj, vt_pobj, 0x01768e5cull, 0x01768e80ull);
            uint64_t mb = (x21 != 0ull && t55_check_rtti(c, x21, (uint64_t)r_pobj, 0x01769ae0ull) != 0u) ? x21 : 0ull;
            if (ma != 0ull && mb != 0ull) {
#ifdef GAME_HOT_HLE_STANDALONE
                c->x[0] = x19;
                c->x[1] = ma;
                c->x[2] = mb;
                t55_v_setf32(&c->v[0], t);
                t55_call(c, 0x01768dc0ull, 0x01769b00ull);
#else
                t55_param_obj_lerp_impl(c, x19, ma, mb, t);
#endif
            }
        }

        x19     = t55_ld64(m, (uint32_t)x19 + 0x10u);
        pa_slot = x20 + 0x10ull;
        pb_slot = x21 + 0x10ull;
    } while (x19 != 0ull);
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T55ParamLerpCacheSlot {
    uint64_t dst;
    uint64_t src_a;
    uint64_t src_b;
    uint32_t last_frame;
    uint32_t epoch;
    uint32_t heap_epoch;
    float    last_t;
} T55ParamLerpCacheSlot;

static T55ParamLerpCacheSlot s_t55_pan_cache[8];
static uint32_t              s_t55_pan_epoch = 1u;
static bool                  s_t55_pan_was_dense = false;
#endif

ACNH_HOT void hle_game_01768dc0(Cpu *c) {
    uint64_t dst   = c->x[0];
    uint64_t src_a = c->x[1];
    uint64_t src_b = c->x[2];
    float    t     = t55_v_getf32(&c->v[0]);

#ifndef GAME_HOT_HLE_STANDALONE
    // Preserve Wave Q11 Cut #3a 3Hz/90f top-level cache on steady dense Island (LR != 0x01769b00),
    // Wave R0 hardened with rt_heap_destroy_epoch() against stale-heap UAF/ABA.
    if (c->x[30] != 0x01769b00ull) {
        bool dense = acnh_perf_dense_island_active();
        bool cut   = acnh_perf_is_cam_cut_cooldown();
        if (!dense || cut) {
            if (s_t55_pan_was_dense) {
                s_t55_pan_epoch++;
                if (s_t55_pan_epoch == 0u) s_t55_pan_epoch = 1u;
                s_t55_pan_was_dense = false;
            }
        } else if (dst != 0ull && isfinite(t)) {
            s_t55_pan_was_dense = true;
            uint32_t cur_heap_ep   = rt_heap_destroy_epoch();
            uint32_t fc            = acnh_perf_get_frame_count32();
            bool     is_pan_caller = (c->x[30] == 0x016840b0ull);
            float    t_eps         = is_pan_caller ? 1e-4f : 0.002f;
            uint32_t max_age       = is_pan_caller ? 10u : 90u;
            T55ParamLerpCacheSlot *slot = NULL;
            for (uint32_t i = 0u; i < 8u; i++) {
                if (s_t55_pan_cache[i].epoch == s_t55_pan_epoch &&
                    s_t55_pan_cache[i].heap_epoch == cur_heap_ep &&
                    s_t55_pan_cache[i].dst == dst) {
                    slot = &s_t55_pan_cache[i];
                    break;
                }
            }
            if (slot != NULL &&
                slot->src_a == src_a &&
                slot->src_b == src_b &&
                fabsf(t - slot->last_t) < t_eps &&
                (uint32_t)(fc - slot->last_frame) < max_age) {
                return;
            }
            t55_param_obj_lerp_impl(c, dst, src_a, src_b, t);
            if (rt_heap_destroy_epoch() == cur_heap_ep) {
                if (slot == NULL) {
                    uint32_t victim = 0u;
                    for (uint32_t i = 0u; i < 8u; i++) {
                        if (s_t55_pan_cache[i].epoch != s_t55_pan_epoch ||
                            s_t55_pan_cache[i].heap_epoch != cur_heap_ep) {
                            victim = i;
                            break;
                        }
                        if ((int32_t)(s_t55_pan_cache[i].last_frame - s_t55_pan_cache[victim].last_frame) < 0) {
                            victim = i;
                        }
                    }
                    slot = &s_t55_pan_cache[victim];
                }
                slot->dst        = dst;
                slot->src_a      = src_a;
                slot->src_b      = src_b;
                slot->last_frame = fc;
                slot->epoch      = s_t55_pan_epoch;
                slot->heap_epoch = cur_heap_ep;
                slot->last_t     = t;
            }
            return;
        }
    }
#endif

    t55_param_obj_lerp_impl(c, dst, src_a, src_b, t);
}

#ifndef GAME_HOT_HLE_STANDALONE
typedef struct T55EnvPalCacheSlot {
    uint64_t obj;
    uint32_t sig;
    uint32_t last_frame;
    uint32_t epoch;
    uint32_t heap_epoch;
    float    last_tod;
} T55EnvPalCacheSlot;

static T55EnvPalCacheSlot s_t55_envpal_cache[4];
static uint32_t           s_t55_envpal_epoch = 1u;
static bool               s_t55_envpal_was_dense = false;

static uint32_t t55_envpal_sig(const uint8_t *m, uint32_t obj32) {
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0u; i < 24u; i++) {
        uint32_t p = t55_ld32(m, obj32 + 0x10u + (i << 3));
        h ^= p;
        h = (h << 5) | (h >> 27);
        h *= 0x01000193u;
    }
    return h;
}
#endif

// 20. 0x0174d230: EnvPalette::calc (hot_0_t2_019.c:432)
ACNH_HOT void hle_game_0174d230(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

#ifndef GAME_HOT_HLE_STANDALONE
    // Preserve Phase 2 10-frame (3Hz) EnvPalette cache on steady dense Island,
    // Wave R0 hardened with rt_heap_destroy_epoch() against stale-heap UAF/ABA.
    T55EnvPalCacheSlot *ep_slot       = NULL;
    uint32_t            ep_heap_start = 0u;
    {
        bool dense = acnh_perf_dense_island_active();
        if (!dense) {
            if (s_t55_envpal_was_dense) {
                s_t55_envpal_epoch++;
                if (s_t55_envpal_epoch == 0u) s_t55_envpal_epoch = 1u;
                s_t55_envpal_was_dense = false;
            }
        } else if (x19 != 0ull) {
            float tod_chk = t55_ldf32(m, u19 + 8u);
            if (isfinite(tod_chk) && tod_chk >= 0.0f && tod_chk < 24.0f) {
                s_t55_envpal_was_dense = true;
                uint32_t cur_heap_ep = rt_heap_destroy_epoch();
                uint32_t sig = t55_envpal_sig(m, u19);
                uint32_t fc  = acnh_perf_get_frame_count32();
                T55EnvPalCacheSlot *slot = NULL;
                for (uint32_t i = 0u; i < 4u; i++) {
                    if (s_t55_envpal_cache[i].epoch == s_t55_envpal_epoch &&
                        s_t55_envpal_cache[i].heap_epoch == cur_heap_ep &&
                        s_t55_envpal_cache[i].obj == x19) {
                        slot = &s_t55_envpal_cache[i];
                        break;
                    }
                }
                if (slot != NULL &&
                    slot->sig == sig &&
                    fabsf(tod_chk - slot->last_tod) < 0.002f &&
                    (uint32_t)(fc - slot->last_frame) < 10u) {
                    return;
                }
                if (slot == NULL) {
                    uint32_t victim = 0u;
                    for (uint32_t i = 0u; i < 4u; i++) {
                        if (s_t55_envpal_cache[i].epoch != s_t55_envpal_epoch ||
                            s_t55_envpal_cache[i].heap_epoch != cur_heap_ep) {
                            victim = i;
                            break;
                        }
                        if ((int32_t)(s_t55_envpal_cache[i].last_frame - s_t55_envpal_cache[victim].last_frame) < 0) {
                            victim = i;
                        }
                    }
                    slot = &s_t55_envpal_cache[victim];
                }
                slot->obj        = x19;
                slot->sig        = sig;
                slot->last_frame = fc;
                slot->epoch      = s_t55_envpal_epoch;
                slot->heap_epoch = cur_heap_ep;
                slot->last_tod   = tod_chk;
                ep_slot          = slot;
                ep_heap_start    = cur_heap_ep;
            }
        }
    }
#endif

    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x60ull);
    c->sp = (uint64_t)sp32;

    float s0 = t55_ldf32(m, u19 + 8u);
    if (!(s0 < 24.0f)) {
        s0 = 0.0f;
        t55_st32(m, u19 + 8u, 0u);
    }

    int32_t  w10  = t55_fcvtzs_s32(s0);
    uint64_t base = x19 + 0x10ull;

    int32_t  w9   = -1;
    uint32_t w11  = 1u;
    int32_t  w12  = w10;
    for (;;) {
        int32_t  w13     = (w12 < 0) ? (w12 + 24) : w12;
        uint64_t slot_va = ((uint32_t)w13 < 24u) ? (base + ((uint64_t)(int64_t)w13 << 3)) : base;
        uint64_t ptr     = t55_ld64(m, (uint32_t)slot_va);
        if (ptr != 0ull) {
            w9 = w13;
            break;
        }
        bool cont = (w11 < 24u);
        w11++;
        w12--;
        if (!cont) break;
    }

    int32_t  w12_hi = -1;
    uint32_t w13_c  = 2u;
    for (;;) {
        int32_t  tmp     = w10 + (int32_t)w13_c;
        int32_t  w15     = tmp - 1;
        int32_t  w14     = (w15 > 23) ? (tmp - 25) : w15;
        uint64_t slot_va = ((uint32_t)w14 < 24u) ? (base + ((uint64_t)(int64_t)w14 << 3)) : base;
        uint64_t ptr     = t55_ld64(m, (uint32_t)slot_va);
        if (ptr != 0ull) {
            w12_hi = w14;
            break;
        }
        bool cont = (w13_c < 24u);
        w13_c++;
        if (!cont) break;
    }

    int32_t w10_hi = (w12_hi == -1 && w9 > -1) ? w9 : w12_hi;
    int32_t diff   = w10_hi - w9;
    float   s8     = 0.0f;
    if (diff != 0) {
        float   s1_f  = (float)w9;
        int32_t denom = diff;
        if (diff <= 0) {
            int32_t wrap = 24 - w9;
            denom = w10_hi + wrap;
            if (s0 < s1_f) {
                s0 = s0 + (float)wrap;
            } else {
                s0 = s0 - s1_f;
            }
        } else {
            s0 = s0 - s1_f;
        }
        s8 = s0 / (float)denom;
    }

    uint64_t x20 = ((uint32_t)w9 < 24u)     ? (base + ((uint64_t)(int64_t)w9 << 3))     : base;
    uint64_t x21 = ((uint32_t)w10_hi < 24u) ? (base + ((uint64_t)(int64_t)w10_hi << 3)) : base;

    c->x[0] = x19 + 0xd0ull;
    c->x[1] = t55_ld64(m, (uint32_t)x20);
    c->x[2] = t55_ld64(m, (uint32_t)x21);
    t55_v_setf32(&c->v[0], s8);
    t55_call_hle(c, hle_game_01768dc0, 0x01768dc0ull, 0x0174d384ull);

    uint64_t p0 = t55_ld64(m, (uint32_t)x20);
    uint64_t p1 = t55_ld64(m, (uint32_t)x21);

    uint64_t s_obj0;
    if (p0 != 0ull) {
        s_obj0 = t55_call_param_ptr(c, p0 + 0x158ull, 0x0174d3a0ull);
    } else {
        s_obj0 = (uint64_t)t55_ldp32(m, 0x042d07a8u);
    }
    uint64_t ss_vt = (uint64_t)t55_ldp32(m, 0x042d0668u) + 0x10ull;
    t55_st64(m, sp32 + 0x08u, ss_vt);
    t55_st64(m, sp32 + 0x10u, t55_ld64(m, (uint32_t)s_obj0 + 8u));

    uint64_t s_obj1;
    if (p1 != 0ull) {
        s_obj1 = t55_call_param_ptr(c, p1 + 0x158ull, 0x0174d3d4ull);
    } else {
        s_obj1 = (uint64_t)t55_ldp32(m, 0x042d07a8u);
    }
    t55_st64(m, sp32 + 0x18u, ss_vt);
    t55_st64(m, sp32 + 0x20u, t55_ld64(m, (uint32_t)s_obj1 + 8u));
    t55_stf32(m, sp32 + 0x28u, s8);

    c->x[0] = x19 + 0x1bd0ull;
    c->x[1] = (uint64_t)(sp32 + 0x08u);
    t55_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x0174d408ull);

    c->x[0] = x19 + 0x1be0ull;
    c->x[1] = (uint64_t)(sp32 + 0x18u);
    t55_call_hle(c, hle_game_029904f0, 0x029904f0ull, 0x0174d418ull);

    t55_st32(m, u19 + 0x1bf0u, t55_ld32(m, sp32 + 0x28u));
#ifndef GAME_HOT_HLE_STANDALONE
    if (ep_slot != NULL && rt_heap_destroy_epoch() != ep_heap_start) {
        ep_slot->heap_epoch = 0u;
    }
#endif
    c->sp = saved_sp;
}

// 19. 0x01756540: WorldEnvMgr palette calc wrapper (hot_0_t2_009.c:356)
ACNH_HOT void hle_game_01756540(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t x19  = c->x[0];
    uint32_t u19  = (uint32_t)x19;
    V128     v0_s = c->v[0];
    uint64_t x20  = x19 + 0x1b70ull;

    // 2x SafeString::assureTerminationImpl_ on x20 (vt[+0x18])
    for (int k = 0; k < 2; k++) {
        uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x20) + 0x18u);
        uint64_t lr  = (k == 0) ? 0x01756574ull : 0x01756584ull;
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(!t55_is_noop_ret_vfn(vfn), 0)) {
            c->x[0] = x20;
            t55_call(c, vfn, lr);
        }
#else
        c->x[0] = x20;
        t55_call(c, vfn, lr);
#endif
    }

    uint64_t x21 = (uint64_t)t55_ldp32(m, 0x042d07a8u);
    uint64_t x22 = t55_ld64(m, u19 + 0x1b78u);
    {
        uint64_t vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)x21) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(!t55_is_noop_ret_vfn(vfn), 0)) {
            c->x[0] = x21;
            t55_call(c, vfn, 0x017565a0ull);
        }
#else
        c->x[0] = x21;
        t55_call(c, vfn, 0x017565a0ull);
#endif
    }

    uint64_t s2    = t55_ld64(m, (uint32_t)x21 + 8u);
    bool     equal = true;
    if (x22 != s2) {
        uint64_t s1   = t55_ld64(m, u19 + 0x1b78u);
        uint8_t  term = t55_ld8(m, t55_ldp32(m, 0x042d0660u));
        uint64_t off  = 0ull;
        uint8_t  c1   = t55_ld8(m, (uint32_t)(s1 + off));
        uint8_t  c2   = t55_ld8(m, (uint32_t)(s2 + off));
        if (c1 != c2) {
            equal = false;
        } else {
            for (;;) {
                if (c1 == term) {
                    equal = true;
                    break;
                }
                if ((off + 1ull) > 0x80000ull) {
                    equal = false;
                    break;
                }
                c1 = t55_ld8(m, (uint32_t)(s1 + off + 1ull));
                c2 = t55_ld8(m, (uint32_t)(s2 + off + 1ull));
                if (c1 != c2) {
                    equal = false;
                    break;
                }
                if (c1 == term) {
                    equal = true;
                    break;
                }
                off += 2ull;
                c1 = t55_ld8(m, (uint32_t)(s1 + off));
                c2 = t55_ld8(m, (uint32_t)(s2 + off));
                if (c1 != c2) {
                    equal = false;
                    break;
                }
            }
        }
    }

    if (equal) {
        t55_st32(m, u19 + 0x1c70u, t55_ld32(m, u19));
        c->x[0] = x19 + 0x1c68ull;
        t55_call_hle(c, hle_game_0174d230, 0x0174d230ull, 0x01756630ull);

        t55_st32(m, u19 + 0x3868u, t55_ld32(m, u19));
        c->x[0] = x19 + 0x3860ull;
        t55_call_hle(c, hle_game_0174d230, 0x0174d230ull, 0x01756644ull);

        c->x[0] = x19 + 0x70ull;
        c->x[1] = x19 + 0x1d38ull;
        c->x[2] = x19 + 0x3930ull;
        c->v[0] = v0_s;
        t55_call_hle(c, hle_game_02c86440, 0x02c86440ull, 0x01756660ull);

        t55_st32(m, u19 + 0x1bccu, le_ld32(v0_s.b));
        return;
    }

    uint32_t g_env = t55_ldp32(m, 0x042d0780u);
    uint32_t env   = t55_ldp32(m, g_env);
    uint32_t env70 = t55_ldp32(m, env + 0x70u);
    c->x[0]        = t55_ld64(m, env70 + 0x1b0u);
    c->x[1]        = (uint64_t)t55_ld32(m, u19 + 0x1bc8u);
    c->x[2]        = x20;
    c->x[3]        = x19 + 0x1bc8ull;
    t55_call(c, 0x0174c5c0ull, 0x017566a0ull);
    if (c->x[0] != 0ull) {
        c->x[1] = c->x[0];
        c->x[0] = x19 + 0x70ull;
        t55_tailcall(c, 0x02c863d0ull);
    }
}

// 22. 0x01748f20: WorldEnvMgr per-frame UBO / wind / weather upload (hot_0_t0_000.c:1607)
ACNH_HOT void hle_game_01748f20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x190ull);
    c->sp = (uint64_t)sp32;

    uint64_t x0_in = c->x[0];
    uint64_t x20   = c->x[1];
    uint32_t g_25  = t55_ldp32(m, 0x042e7db8u);
    uint64_t x21   = t55_ld64(m, g_25);
    if (x21 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = x21;
    c->x[1] = x0_in;
    c->x[2] = x20;
    t55_call(c, 0x02b509e0ull, 0x01748f6cull);

    c->x[0] = x21;
    c->x[1] = x20;
    t55_call_hle(c, hle_game_02b50b30, 0x02b50b30ull, 0x01748f78ull);
    uint64_t x22 = c->x[0];
    if (x22 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint32_t w19 = t55_ldp32(m, t55_ldp32(m, 0x042d0780u));
    if (w19 == 0u) {
        c->sp = saved_sp;
        return;
    }

    uint32_t p_c8 = t55_ldp32(m, (uint32_t)x20 + 0xc8u);
    uint32_t w26  = t55_ld32(m, p_c8 + 0x88u);
    uint64_t x23  = t55_ld64(m, w19 + 0x70u);
    if (x23 != 0ull) {
        uint32_t w24 = (w26 == 0u) ? 0u : 1u;
        c->x[0] = x23;
        t55_call(c, 0x0177aba0ull, 0x01748fb0ull);
        float    v0_f = t55_v_getf32(&c->v[0]);
        uint32_t u18  = t55_ldp32(m, (uint32_t)x21 + 0x18u);
        t55_stf32(m, u18 + 0x1960u, v0_f);
        t55_st32(m,  u18 + 0x1964u, 0u);
        t55_st32(m,  u18 + 0x1968u, 0u);
        t55_st32(m,  u18 + 0x196cu, 0u);

        c->x[0] = x23;
        c->x[1] = (uint64_t)w24;
        t55_call(c, 0x0177a0e0ull, 0x01748fccull);
        uint32_t src_v = (uint32_t)c->x[0];
        uint32_t dst18 = t55_ldp32(m, (uint32_t)x21 + 0x18u);
        t55_st32(m, dst18 + 0x1970u, t55_ld32(m, src_v + 0u));
        t55_st32(m, dst18 + 0x1974u, t55_ld32(m, src_v + 4u));
        t55_st32(m, dst18 + 0x1978u, t55_ld32(m, src_v + 8u));
        t55_st32(m, dst18 + 0x197cu, 0u);
    }

    uint64_t wind_mgr = t55_ld64(m, t55_ldp32(m, 0x042d1a38u));
    if (wind_mgr != 0ull) {
        c->x[0] = wind_mgr;
        t55_call(c, 0x01204ad0ull, 0x01749000ull);
        float s10 = t55_v_getf32(&c->v[0]);
        float s9  = t55_v_getf32(&c->v[1]);
        float s8  = t55_v_getf32(&c->v[2]);

        c->x[0] = wind_mgr;
        c->x[1] = 1ull;
        t55_call(c, 0x01204a30ull, 0x01749018ull);
        float s0 = t55_v_getf32(&c->v[0]);

        t55_stf32(m, (uint32_t)x22 + 0x160u, s10);
        t55_stf32(m, (uint32_t)x22 + 0x164u, s9);
        t55_stf32(m, (uint32_t)x22 + 0x168u, s8);
        t55_stf32(m, (uint32_t)x22 + 0x16cu, s0);

        uint64_t g_sc = t55_ld64(m, t55_ldp32(m, 0x042d0c98u));
        if (g_sc != 0ull) {
            uint64_t p330 = t55_ld64(m, (uint32_t)g_sc + 0x330u);
            if (p330 != 0ull) {
                t55_stf32(m, (uint32_t)p330 + 0x90u, s0 * s10);
                t55_stf32(m, (uint32_t)p330 + 0x94u, s0 * s9);
                t55_stf32(m, (uint32_t)p330 + 0x98u, s0 * s8);
                t55_st32(m,  (uint32_t)p330 + 0x9cu, 0u);
            }
        }
    }

    c->x[0] = (uint64_t)w19;
    c->x[1] = 0ull;
    t55_call(c, 0x01795ae0ull, 0x0174906cull);
    t55_st32(m, (uint32_t)x22 + 0x170u, t55_ld32(m, (uint32_t)c->x[0] + 0x514u));

    c->x[0] = (uint64_t)w19;
    c->x[1] = 0ull;
    t55_call(c, 0x01795ae0ull, 0x01749080ull);
    t55_st32(m, (uint32_t)x22 + 0x174u, t55_ld32(m, (uint32_t)c->x[0] + 0x518u));

    if (w26 != 0u) {
        t55_st32(m, (uint32_t)x22 + 0x178u, 0u);
    } else {
        c->x[0] = (uint64_t)w19;
        c->x[1] = 0ull;
        t55_call(c, 0x01795ae0ull, 0x017490a0ull);
        t55_st32(m, (uint32_t)x22 + 0x178u, t55_ld32(m, (uint32_t)c->x[0] + 0x51cu));
    }

    {
        uint64_t p50  = t55_ld64(m, w19 + 0x50u);
        t55_st32(m, sp32 + 0x28u, 0u);
        uint64_t slot = p50 + 0x38ull;
        uint64_t p_e0 = t55_ld64(m, (uint32_t)slot + 0xe0u);
        uint32_t f_u  = 0u;
        if (p_e0 != 0ull) {
            c->x[0] = p_e0;
            t55_call(c, 0x0171d560ull, 0x017490d4ull);
            f_u = le_ld32(c->v[0].b);
        }
        t55_st32(m, (uint32_t)x22 + 0x17cu, f_u);
    }

    c->x[0] = x21;
    c->x[1] = x22;
    t55_call(c, 0x02b50e50ull, 0x017490ecull);

    // x29 = sp32 + 0x180 -> [x29 - 0x70] = sp32 + 0x110; x29 - 0x78 = sp32 + 0x108
    t55_st64(m, sp32 + 0x110u, 0ull);
    t55_st64(m, sp32 + 0x118u, 0ull);
    uint64_t ubo21 = t55_ld64(m, (uint32_t)x21 + 0x18u);
    c->x[0] = ubo21;
    c->x[1] = (uint64_t)(sp32 + 0x108u);
    c->x[2] = 0x80ull;
    t55_call(c, 0x02b41670ull, 0x01749104ull);
    uint64_t buf = t55_ld64(m, sp32 + 0x108u);
    if (buf == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t ctx_a8 = t55_ld64(m, (uint32_t)x20 + 0xa8u);
    {
        uint64_t p50  = t55_ld64(m, w19 + 0x50u);
        t55_st32(m, sp32 + 0x28u, 0u);
        uint64_t p_70 = t55_ld64(m, (uint32_t)(p50 + 0x38ull) + 0x70u);
        if (p_70 != 0ull) {
            c->x[0] = t55_ld64(m, g_25);
            c->x[1] = ctx_a8;
            c->x[2] = 8ull;
            c->x[3] = p_70 + 0x340ull;
            t55_call(c, 0x02b53a30ull, 0x0174914cull);
            memcpy(m + (uint32_t)buf + 0x40u, m + (uint32_t)p_70 + 0x420u, 0x40u);
            t55_st32(m, (uint32_t)buf + 0x2cu, 0x3f800000u);
        } else {
            t55_st32(m, (uint32_t)buf + 0x2cu, 0u);
        }
    }

    {
        uint64_t p50  = t55_ld64(m, w19 + 0x50u);
        t55_st32(m, sp32 + 0x28u, 0u);
        uint32_t w_e0 = t55_ldp32(m, (uint32_t)(p50 + 0x38ull) + 0xe0u);
        if (w_e0 != 0u) {
            uint64_t samp = (uint64_t)(sp32 + 0x28u);
            c->x[0] = samp;
            t55_call(c, 0x029d9af0ull, 0x017491acull);

            uint64_t tex_ptr;
            bool     has_idx = false;
            if (t55_ld8(m, w_e0 + 0x38u) != 0u) {
                uint64_t vfn = t55_ld64(m, t55_ldp32(m, w_e0) + 0xc0u);
                c->x[0] = (uint64_t)w_e0;
                t55_call(c, vfn, 0x017491c4ull);
                has_idx = (((uint32_t)c->x[0] & 1u) != 0u);
            }
            if (has_idx) {
                int64_t  idx  = (int64_t)(int32_t)t55_ld32(m, w_e0 + 0xaf0u);
                uint64_t base = t55_ld64(m, w_e0 + 0xb50u);
                uint32_t lim  = t55_ld32(m, w_e0 + 0xb48u);
                tex_ptr = ((uint32_t)lim > (uint32_t)idx) ? (base + (uint64_t)idx * 0xa0ull) : base;
            } else {
                tex_ptr = t55_ld64(m, w_e0 + 0xb50u);
            }

            c->x[0] = samp;
            c->x[1] = tex_ptr;
            t55_call(c, 0x029d9c00ull, 0x017491f8ull);

            c->x[0] = t55_ld64(m, g_25);
            c->x[1] = ctx_a8;
            c->x[2] = 9ull;
            c->x[3] = samp;
            t55_call(c, 0x02b53a30ull, 0x0174920cull);

            uint32_t g_fld = t55_ldp32(m, 0x042d1ba8u);
            c->x[0] = t55_ld64(m, g_fld);
            c->x[1] = 0ull;
            t55_call(c, 0x01565070ull, 0x01749220ull);
            c->x[0] = c->x[0] + 0x10ull;
            c->x[1] = (uint64_t)(sp32 + 0x18u);
            t55_call(c, 0x0152c6b0ull, 0x0174922cull);

            c->x[0] = t55_ld64(m, g_fld);
            c->x[1] = 0ull;
            t55_call(c, 0x01565070ull, 0x01749238ull);
            c->x[0] = c->x[0] + 0x10ull;
            c->x[1] = (uint64_t)(sp32 + 0x08u);
            t55_call(c, 0x0152c710ull, 0x01749244ull);

            t55_st32(m, (uint32_t)buf + 0x30u, t55_ld32(m, sp32 + 0x18u));
            t55_st32(m, (uint32_t)buf + 0x34u, t55_ld32(m, sp32 + 0x08u));
            float z_min = t55_ldf32(m, sp32 + 0x20u);

            c->x[0] = (uint64_t)w_e0;
            t55_call(c, 0x0171d4e0ull, 0x01749260ull);
            float s_off = t55_v_getf32(&c->v[0]) * (-5.0f);
            t55_stf32(m, (uint32_t)buf + 0x38u, z_min + s_off);
            t55_st32(m,  (uint32_t)buf + 0x3cu, t55_ld32(m, sp32 + 0x10u));
            t55_st32(m,  (uint32_t)buf + 0x28u, 0x3f800000u);

            c->x[0] = samp + 0xdaull;
            t55_call(c, 0x029cc640ull, 0x01749288ull);
            c->x[0] = samp + 0x50ull;
            t55_call(c, 0x029cc130ull, 0x01749290ull);
        } else {
            t55_st32(m, (uint32_t)buf + 0x28u, 0u);
        }
    }

    c->x[0] = ubo21;
    c->x[1] = 0ull;
    c->x[2] = buf;
    c->x[3] = 0x80ull;
    t55_call_hle(c, hle_game_02b41700, 0x02b41700ull, 0x017492acull);

    c->sp = saved_sp;
}

// Helper: UBO alignment vt[+0x20] getter (fast-paths 0x029dad00 -> 0x100u!)
ACNH_ALWAYS_INLINE uint32_t t55_ubo_align20(Cpu *c, uint64_t ubo, uint64_t ret_lr) {
    const uint8_t *m   = c->mem;
    uint64_t       vfn = t55_ld64(m, t55_ldp32(m, (uint32_t)ubo) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vfn == 0x029dad00ull, 1)) {
        return 0x100u;
    }
#endif
    c->x[0] = ubo;
    t55_call(c, vfn, ret_lr);
    return (uint32_t)c->x[0];
}

// Helper: sinf/cosf (exact guest call in standalone for 0-ULP Unicorn parity; native C on Wii U)
ACNH_ALWAYS_INLINE float t55_sinf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t55_v_setf32(&c->v[0], x);
    t55_call(c, 0x0320e580ull, ret_lr);
    return t55_v_getf32(&c->v[0]);
#else
    (void)c; (void)ret_lr;
    return sinf(x);
#endif
}

ACNH_ALWAYS_INLINE float t55_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    t55_v_setf32(&c->v[0], x);
    t55_call(c, 0x0320e590ull, ret_lr);
    return t55_v_getf32(&c->v[0]);
#else
    (void)c; (void)ret_lr;
    return cosf(x);
#endif
}

// 23. 0x01791080: SkyRenderer::draw (hot_0_t1_004.c:6631)
ACNH_HOT void hle_game_01791080(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x280ull);
    uint32_t x29      = sp32 + 0x270u;
    c->sp = (uint64_t)sp32;

    uint64_t x20 = c->x[0];
    uint32_t u20 = (uint32_t)x20;
    uint64_t x19 = c->x[1];
    uint64_t x23 = c->x[3];

    uint64_t rb_ptr  = t55_ld64(m, (uint32_t)x23 + 0x318u);
    uint64_t rb_size = t55_ld64(m, (uint32_t)rb_ptr + 0x18u);
    uint64_t x25     = t55_ld64(m, t55_ldp32(m, u20 + 0x280u) + 8u);

    {
        uint64_t p_res = t55_call_param_ptr(c, x25 + 0x158ull, 0x017910d4ull);
        t55_st32(m, (uint32_t)p_res + 0u, (uint32_t)rb_size);
        t55_st32(m, (uint32_t)p_res + 4u, (uint32_t)(rb_size >> 32));
    }
    t55_st32(m, (uint32_t)x25 + 0x178u, t55_ld32(m, (uint32_t)x25 + 0x178u) | 0x01000000u);

    uint64_t x21 = t55_ld64(m, (uint32_t)x23 + 0x318u);
    c->x[0] = x21;
    c->x[1] = x19;
    t55_call_hle(c, hle_game_029a6140, 0x029a6140ull, 0x017910f4ull);

    uint64_t vp_va = (uint64_t)(x29 - 0xa8u);
    c->x[0] = vp_va;
    c->x[1] = x21;
    t55_call(c, 0x029a9880ull, 0x01791100ull);

    c->x[0] = vp_va;
    c->x[1] = x19;
    c->x[2] = x21;
    t55_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x01791110ull);

    uint64_t gc_va = (uint64_t)(sp32 + 0x150u);
    c->x[0] = gc_va;
    t55_call(c, 0x029a62e0ull, 0x01791118ull);
    t55_st16(m, sp32 + 0x150u, 1u);
    c->x[0] = gc_va;
    c->x[1] = x19;
    t55_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x0179112cull);

    uint32_t g_27 = t55_ldp32(m, 0x042d0780u);
    uint64_t x22  = 0ull;
    {
        uint32_t env  = t55_ldp32(m, g_27);
        uint32_t p40  = t55_ldp32(m, env + 0x40u);
        uint32_t p38  = t55_ldp32(m, p40 + 0x38u);
        if (t55_ld32(m, p38) >= 0x12u) {
            x22 = t55_ld64(m, t55_ldp32(m, p38 + 8u) + 0x88u);
        }
    }

    c->x[0] = x22;
    c->x[1] = x19;
    t55_call(c, 0x029d4d90ull, 0x01791168ull);

    uint64_t samp_va = (uint64_t)(sp32 + 0x70u);
    c->x[0] = samp_va;
    t55_call(c, 0x029d9af0ull, 0x01791170ull);
    c->x[0] = samp_va;
    c->x[1] = x20 + 0x960ull;
    t55_call(c, 0x029d9c00ull, 0x0179117cull);

    uint64_t env_top = t55_ld64(m, g_27);
    uint64_t p50     = t55_ld64(m, (uint32_t)env_top + 0x50u);
    t55_st32(m, sp32 + 0x40u, 0u);
    uint64_t x24_sky = t55_ld64(m, (uint32_t)(p50 + 0x38ull) + 0x80u);

    // Copy 48B identity matrix from [0x042d17b0] to sp+0x40
    {
        uint32_t ident = t55_ldp32(m, 0x042d17b0u);
        memcpy(m + sp32 + 0x40u, m + ident, 0x30u);
    }

    c->x[0] = t55_ld64(m, (uint32_t)env_top + 0x70u);
    t55_call(c, 0x0177b4c0ull, 0x017911ccull);

    // Exact 0-ULP sky dome rotation matrix (ARM64 0x017911cc..0x01791334)
    {
        float k1   = t55_ldf32(m, 0x039d6498u); // 1/24
        float k2   = t55_ldf32(m, 0x039d5db8u); // 2*pi
        float ang1 = (t55_v_getf32(&c->v[0]) * k1) * k2;
        float s9   = t55_sinf(c, ang1, 0x017911ecull);
        float c0   = t55_cosf(c, ang1, 0x017911f8ull);

        float z0   = 0.0f;
        float v_s1 = s9 * z0;
        float v_s5 = s9 + z0;
        float v_s2 = c0 * z0;
        float v_s3 = (v_s1 * z0) + 1.0f;
        float neg9 = -s9;

        // q5 (sp+0x10) = {v_s2, v_s3, v_s1, 0}, q1 (sp+0x20) = {neg9, v_s2, c0, 0}, q6 (sp+0x30) = {c0, v_s1, v_s5, 0}
        float q17[4] = { v_s2, v_s3, v_s1, 0.0f };
        float q7[4]  = { neg9, v_s2, c0,   0.0f };
        float q16[4] = { c0,   v_s1, v_s5, 0.0f };
        for (int k = 0; k < 4; k++) {
            t55_stf32(m, sp32 + 0x10u + (uint32_t)(k << 2), q17[k]);
            t55_stf32(m, sp32 + 0x20u + (uint32_t)(k << 2), q7[k]);
            t55_stf32(m, sp32 + 0x30u + (uint32_t)(k << 2), q16[k]);
        }

        c->x[0] = x24_sky;
        t55_call(c, 0x0178e2d0ull, 0x01791260ull);
        float ang2 = t55_v_getf32(&c->v[0]);

        uint64_t p_ang = t55_call_param_ptr(c, x25 + 0x3b0ull, 0x01791274ull);
        ang2 = ang2 + t55_ldf32(m, (uint32_t)p_ang);

        float s18 = t55_sinf(c, ang2, 0x01791284ull);
        t55_stf32(m, sp32 + 0x00u, s18);
        t55_st32(m,  sp32 + 0x04u, 0u);
        float c2  = t55_cosf(c, ang2, 0x01791290ull);

        // Exact NEON fmul / fmla / fadd sequence (0x01791290..0x01791304)
        float f_z   = 0.0f;
        float f_s2a = c2 * f_z;
        float f_s1a = s18 * f_z;
        float f_s4  = c2 + (f_s1a * f_z);
        float f_s3  = f_s1a - f_s2a;
        float f_s1  = f_s1a + f_s2a;
        float f_s2  = (f_s2a * f_z) - s18;
        float neg0  = t55_u32_to_f32(0x80000000u);

        float r0[4], r1[4], r2[4];
        for (int k = 0; k < 4; k++) {
            // v5 = fmla(fmla(q16, q17, f_s3), q7, f_s1); v1 = 0.0f + v5
            float v5 = fmaf(q7[k], f_s1, fmaf(q17[k], f_s3, q16[k]));
            r0[k] = 0.0f + v5;
            // v3 = fmla(fmla(q16*0.0f, q17, f_s4), q7, f_s2); v2 = 0.0f + v3
            float v3a = fmaf(q7[k], f_s2, fmaf(q17[k], f_s4, q16[k] * 0.0f));
            r1[k] = 0.0f + v3a;
            // v3b = fmla(fmla(q16*(-0.0f), q17, s18), q7, c2); v0 = 0.0f + v3b
            float v3b = fmaf(q7[k], c2, fmaf(q17[k], s18, q16[k] * neg0));
            r2[k] = 0.0f + v3b;
        }
        uint32_t pos_p = t55_ldp32(m, t55_ldp32(m, g_27) + 0x78u);
        uint32_t tx    = t55_ld32(m, pos_p + 0x50u);
        uint32_t ty    = t55_ld32(m, pos_p + 0x54u);
        uint32_t tz    = t55_ld32(m, pos_p + 0x58u);

        t55_stf32(m, sp32 + 0x40u, r0[0]);
        t55_stf32(m, sp32 + 0x44u, r0[1]);
        t55_stf32(m, sp32 + 0x48u, r0[2]);
        t55_st32(m,  sp32 + 0x4cu, tx);
        t55_stf32(m, sp32 + 0x50u, r1[0]);
        t55_stf32(m, sp32 + 0x54u, r1[1]);
        t55_stf32(m, sp32 + 0x58u, r1[2]);
        t55_st32(m,  sp32 + 0x5cu, ty);
        t55_stf32(m, sp32 + 0x60u, r2[0]);
        t55_stf32(m, sp32 + 0x64u, r2[1]);
        t55_stf32(m, sp32 + 0x68u, r2[2]);
        t55_st32(m,  sp32 + 0x6cu, tz);
    }

    // Select per-view UBO slot
    uint32_t view_idx = t55_ld8(m, (uint32_t)x23 + 8u);
    uint64_t ubo_arr  = t55_ld64(m, u20 + 0x408u);
    uint32_t ubo_cnt  = t55_ld32(m, u20 + 0x400u);
    uint64_t ubo      = (ubo_cnt > view_idx) ? (ubo_arr + (uint64_t)view_idx * 0x78ull) : ubo_arr;
    uint32_t ubo32    = (uint32_t)ubo;

    uint8_t  old39 = t55_ld8(m, ubo32 + 0x39u);
    t55_st8(m, ubo32 + 0x39u, (old39 == 0u) ? 1u : 0u);
    uint32_t slot_idx = (old39 == 0u) ? (uint32_t)t55_ld16(m, ubo32 + 0x3au) : 0u;

    uint32_t sz30 = t55_ld32(m, ubo32 + 0x30u);
    uint32_t al0  = t55_ubo_align20(c, ubo, 0x0179137cull);
    uint32_t al1  = t55_ubo_align20(c, ubo, 0x01791394ull);
    uint32_t stride = (sz30 + al0 - 1u) & (0u - al1);
    uint32_t off_b  = t55_ld32(m, ubo32 + 0x18u) + stride * slot_idx;

    uint64_t mem_h  = t55_ld64(m, ubo32 + 0x20u);
    uint64_t mapped = 0ull;
    if (mem_h != 0ull) {
        uint64_t fn_map = t55_ld64(m, t55_ldp32(m, 0x042e7060u));
        c->x[0] = mem_h;
        t55_call(c, fn_map, 0x017913bcull);
        mapped = c->x[0];
    }
    uint64_t dst_va = mapped + (uint64_t)off_b;
    t55_st64(m, ubo32 + 0x10u, dst_va);

    (void)t55_ubo_align20(c, ubo, 0x017913d4ull);
    (void)t55_ubo_align20(c, ubo, 0x017913e4ull);
    c->x[0] = ubo;
    c->x[1] = dst_va;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)(sp32 + 0x40u);
    c->x[4] = 0ull;
    c->x[5] = 3ull;
    t55_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x01791400ull);

    {
        uint64_t cam_mtx = t55_ld64(m, (uint32_t)x23 + 0x18u);
        uint64_t d_va    = t55_ld64(m, ubo32 + 0x10u);
        (void)t55_ubo_align20(c, ubo, 0x01791418ull);
        (void)t55_ubo_align20(c, ubo, 0x01791428ull);
        c->x[0] = ubo;
        c->x[1] = d_va;
        c->x[2] = 1ull;
        c->x[3] = cam_mtx;
        c->x[4] = 0ull;
        c->x[5] = 3ull;
        t55_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x01791444ull);
    }

    {
        uint64_t proj_mtx = t55_ld64(m, (uint32_t)x23 + 0x18u) + 0xc0ull;
        uint64_t d_va     = t55_ld64(m, ubo32 + 0x10u);
        (void)t55_ubo_align20(c, ubo, 0x01791460ull);
        (void)t55_ubo_align20(c, ubo, 0x01791470ull);
        c->x[0] = ubo;
        c->x[1] = d_va;
        c->x[2] = 2ull;
        c->x[3] = proj_mtx;
        c->x[4] = 0ull;
        c->x[5] = 4ull;
        t55_call_hle(c, hle_game_029daa30, 0x029daa30ull, 0x0179148cull);
    }

    {
        uint32_t cur_slot = (uint32_t)t55_ld16(m, ubo32 + 0x3au) * (uint32_t)t55_ld8(m, ubo32 + 0x39u);
        uint32_t sz_f     = t55_ld32(m, ubo32 + 0x30u);
        uint32_t fa0      = t55_ubo_align20(c, ubo, 0x017914acull);
        uint32_t fa1      = t55_ubo_align20(c, ubo, 0x017914c4ull);
        uint32_t f_stride = (sz_f + fa0 - 1u) & (0u - fa1);
        uint32_t f_off    = t55_ld32(m, ubo32 + 0x18u) + cur_slot * f_stride;
        uint32_t flush_va = x29 - 0x80u;
        t55_st32(m, flush_va + 0x00u, f_off);
        t55_st32(m, flush_va + 0x04u, t55_ld32(m, ubo32 + 0x1cu));
        t55_st64(m, flush_va + 0x08u, t55_ld64(m, ubo32 + 0x20u));
        t55_st64(m, flush_va + 0x10u, t55_ld64(m, ubo32 + 0x28u));
        c->x[0] = (uint64_t)flush_va;
        c->x[1] = (uint64_t)t55_ld32(m, ubo32 + 0x30u);
        t55_call_hle(c, hle_game_029c3a70, 0x029c3a70ull, 0x017914ecull);
    }

    // Bind 3 UBOs to shader program x22
    c->x[0] = x22; c->x[1] = x19; c->x[2] = 0ull; c->x[3] = x20 + 0x388ull; c->x[4] = 0ull;
    t55_call(c, 0x01660eb0ull, 0x01791504ull);

    c->x[0] = t55_ld64(m, g_27);
    c->x[1] = 0ull;
    t55_call(c, 0x01795ae0ull, 0x01791510ull);
    c->x[3] = c->x[0] + 0x758ull;
    c->x[0] = x22; c->x[1] = x19; c->x[2] = 1ull; c->x[4] = 0ull;
    t55_call(c, 0x01660eb0ull, 0x01791528ull);

    c->x[0] = x22; c->x[1] = x19; c->x[2] = 2ull; c->x[3] = ubo; c->x[4] = 0ull;
    t55_call(c, 0x01660eb0ull, 0x01791540ull);

    // Atomic program dirty-compile latch on [x22 + 0x14]
    {
        uint64_t lock_va = x22 + 0x14ull;
        uint32_t old     = t55_atomic_fetch_or32(c, lock_va, 0x80000000u);
        if ((old & 0x7fffffffu) != 0u) {
            if ((old & 0x80000000u) == 0u) {
                c->x[0] = x22;
                t55_call(c, 0x029d5320ull, 0x01791568ull);
            } else {
                if ((t55_ld32(m, (uint32_t)lock_va) & 0x80000000u) != 0u) {
                    int64_t freq = (int64_t)t55_ld64(m, t55_ldp32(m, 0x042d1150u));
                    int64_t hi   = t55_smulh64(freq, (int64_t)0x431bde82d7b634dbull);
                    int64_t slp  = (hi >> 18) + (int64_t)((uint64_t)hi >> 63);
                    do {
                        c->x[0] = (uint64_t)slp;
                        t55_call(c, 0x029a2f90ull, 0x017915a4ull);
                    } while ((t55_ld32(m, (uint32_t)lock_va) & 0x80000000u) != 0u);
                }
            }
        }
        t55_atomic_store0_32(c, lock_va);
    }

    c->x[0] = samp_va;
    c->x[1] = x19;
    c->x[2] = t55_ld64(m, (uint32_t)x22 + 0x68u);
    c->x[3] = 0xffffffffull;
    c->x[4] = 0ull;
    t55_call_hle(c, hle_game_029d9dc0, 0x029d9dc0ull, 0x017915d4ull);

    if (t55_ld8(m, u20 + 0x900u) != 0u) {
        uint64_t p8f8 = t55_ld64(m, u20 + 0x8f8u);
        c->x[0] = x20 + 0x500ull;
        c->x[1] = x19;
        c->x[2] = p8f8;
        c->x[3] = (uint64_t)t55_ld32(m, (uint32_t)p8f8 + 0x28u);
        t55_call(c, 0x0179ab60ull, 0x017915f0ull);
    }

    c->x[0] = t55_ld64(m, (uint32_t)x21 + 0x20u);
    c->x[1] = x19;
    t55_call(c, 0x029d1360ull, 0x017915fcull);

    c->x[0] = samp_va + 0xdaull;
    t55_call(c, 0x029cc640ull, 0x01791604ull);
    c->x[0] = samp_va + 0x50ull;
    t55_call(c, 0x029cc130ull, 0x0179160cull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 4: AppSys & Framework Cold Leaves (10 PCs)
// ============================================================================

// 25. 0x026511f0 (8i, main_p5): Sound flag bit0 toggle leaf
ACNH_HOT void hle_game_026511f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t u0 = (uint32_t)c->x[0];
    uint8_t  v  = t55_ld8(m, (uint32_t)c->x[1]);
    uint8_t  b9 = t55_ld8(m, u0 + 9u);
    uint8_t  out = (v == 0u) ? (uint8_t)(b9 | 1u) : (uint8_t)(b9 & 0xfeu);
    t55_st8(m, u0 + 9u, out);
}

// 24. 0x0265dd10 (14i, main_p5): AppSys::PreCalc Sound update wrapper
ACNH_HOT void hle_game_0265dd10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp32;

    uint64_t x19 = c->x[0];
    uint8_t  b   = t55_ld8(m, (uint32_t)c->x[1]);
    t55_st8(m, sp32 + 8u, b);

    c->x[0] = x19 + 0x5f0ull;
    c->x[1] = (uint64_t)(sp32 + 8u);
    t55_call_hle(c, hle_game_026511f0, 0x026511f0ull, 0x0265dd34ull);

    c->x[0] = x19 + 0x8f8ull;
    t55_call_hle(c, hle_game_026598a0, 0x026598a0ull, 0x0265dd3cull);

    c->sp = saved_sp;
}

// 27. 0x02056e00 (27L, hot_0_t2_063): SoundMgr post-calc
ACNH_HOT void hle_game_02056e00(Cpu *c) {
    uint64_t x19 = c->x[0];
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp32;

    t55_st64(m, sp32 + 8u, x19 + 0x152dc0ull);

    c->x[0] = x19 + 0x149a18ull;
    c->x[1] = (uint64_t)(sp32 + 8u);
    t55_call(c, 0x0204a470ull, 0x02056e34ull);

    c->x[0] = x19 + 0x22220ull;
    t55_call_hle(c, hle_game_0201c830, 0x0201c830ull, 0x02056e44ull);

    c->sp = saved_sp;
#else
    // Verified 1-insn `ret` (0xd65f03c0) no-op at 0x0204a470 in ACNH v1.0.0 main NSO.
    c->x[0] = x19 + 0x22220ull;
    t55_call_hle(c, hle_game_0201c830, 0x0201c830ull, 0x02056e44ull);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
__attribute__((weak)) void t51_join_audbg_c2_if_pending(void) {}
#endif

// 26. 0x01096e40 (11i, main_p0): AppSys::PostCalc job wait + tail 0x02056e00
ACNH_HOT void hle_game_01096e40(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    // Ensure Core 2 AcnhAudBgC2 (XLink/AAL + SoundMgr::calc) finished before Core 1 enters
    // AppSys::PostGSys -> 0x010d1f20 (deferred SoundUpdate) & 0x02056e00 (DoubutsugoMgr::sync).
    // On heavy island scenes (25-30ms) Core 2 is already done (single atomic load); on light
    // opening scenes (~79 draws, 2-3ms) this prevents concurrent Doubutsugo/mc::JobPool corruption.
    t51_join_audbg_c2_if_pending();
#endif
    const uint8_t *m = c->mem;
    c->x[0] = t55_ld64(m, t55_ldp32(m, 0x042d3c90u));
    t55_call_hle(c, hle_game_010d1f20, 0x010d1f20ull, 0x01096e58ull);

    c->x[0] = t55_ld64(m, t55_ldp32(m, 0x042d0e18u));
    t55_tailcall_hle(c, hle_game_02056e00, 0x02056e00ull);
}

// 28. 0x01096e70 (19i, main_p0): AppSys ClockMgr tick
ACNH_HOT void hle_game_01096e70(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x19 = t55_ld64(m, t55_ldp32(m, 0x042d1cd0u));
#ifdef GAME_HOT_HLE_STANDALONE
    t55_call(c, 0x02f027b0ull, 0x01096e8cull);
    uint64_t sc = c->x[0];
#else
    uint64_t sm = t55_ld64(m, t55_ldp32(m, 0x042d0c88u));
    uint64_t sc = (sm != 0ull) ? t55_ld64(m, (uint32_t)sm + 0x330u) : 0ull;
#endif
    uint32_t w1 = (sc != 0ull && t55_ld32(m, (uint32_t)sc + 8u) == 4u) ? 1u : 0u;
    c->x[0] = x19;
    c->x[1] = (uint64_t)w1;
    t55_call(c, 0x011fc4f0ull, 0x01096eacull);
    c->x[0] = 1ull;
}

// 29. 0x010cb940 (89i, main_p0): 24-slot vibration/rumble manager loop
ACNH_HOT void hle_game_010cb940(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    float    s8  = t55_ldf32(m, 0x039d6328u); // 0.2f

    for (uint32_t off = 0u; off < 0x6c0u; off += 0x48u) {
        uint64_t x22 = x19 + (uint64_t)off;
        uint32_t u22 = (uint32_t)x22;
        if (t55_ld8(m, u22 + 0x18u) == 0u) {
            continue;
        }
        uint64_t x20 = x22 + 8ull;
        bool     go_stop = false;
        if (t55_ld8(m, u22 + 0x41u) != 0u && t55_ld8(m, u22 + 0x40u) == 0u) {
            go_stop = true;
        } else {
            uint64_t p38 = t55_ld64(m, u22 + 0x38u);
            if (p38 != 0ull) {
                uint64_t p0 = t55_ld64(m, (uint32_t)p38);
                if (p0 == 0ull || t55_ld32(m, (uint32_t)p38 + 8u) != t55_ld32(m, (uint32_t)p0 + 0x34u)) {
                    go_stop = true;
                } else {
                    c->x[0] = p38;
                    t55_call(c, 0x028d4370ull, 0x010cb9acull);
                    uint32_t r0 = (uint32_t)c->x[0];
                    if ((int32_t)t55_ld32(m, r0 + 0x18cu) < 1 || t55_ld8(m, r0 + 0x1cu) == 0u) {
                        go_stop = true;
                    }
                }
            }
        }

        if (go_stop) {
            c->x[0] = x20;
            t55_call(c, 0x02c8d980ull, 0x010cb9c8ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                t55_v_setf32(&c->v[0], s8);
                t55_v_setf32(&c->v[1], 0.0f);
                c->x[0] = x20;
                t55_call(c, 0x02c8d9b0ull, 0x010cb9dcull);
                c->x[0] = x20;
                t55_call(c, 0x02c8d980ull, 0x010cb9e4ull);
                if (((uint32_t)c->x[0] & 1u) == 0u) {
                    t55_st8(m, u22 + 0x18u, 0u);
                }
                continue;
            }
        }

        c->x[0] = x20;
        t55_call(c, 0x02c8da70ull, 0x010cb9f4ull);
        uint32_t cur_state = (uint32_t)c->x[0] & 1u;
        uint32_t want      = (uint32_t)t55_ld8(m, u22 + 0x41u);
        if (cur_state != want) {
            c->x[0] = x20;
            c->x[1] = (want != 0u) ? 1ull : 0ull;
            t55_call(c, 0x02c8daa0ull, 0x010cba14ull);
        }
        c->x[0] = x20;
        t55_call(c, 0x02c8d980ull, 0x010cba1cull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            t55_st8(m, u22 + 0x18u, 0u);
        }
    }

    for (uint32_t off = 0x40u; off <= 0x6b8u; off += 0x48u) {
        t55_st8(m, u19 + off, 0u);
    }
}

// 30. 0x01ed7a90 (23L, hot_0_t2_063): AppSys 30Hz dt push
ACNH_HOT void hle_game_01ed7a90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x20ull);
    c->sp = (uint64_t)sp32;

    uint32_t u19 = (uint32_t)c->x[0];
    t55_st32(m, sp32 + 0x8u, 0x3d088889u); // 1.0f / 30.0f
    t55_st32(m, sp32 + 0xcu, t55_ld32(m, u19 + 0x30u));

    c->x[0] = t55_ld64(m, t55_ldp32(m, 0x042fe4f0u));
    c->x[1] = (uint64_t)(sp32 + 0x8u);
    t55_call(c, 0x031e61a0ull, 0x01ed7ac8ull);

    t55_st32(m, u19 + 0x30u, 0u);
    c->sp = saved_sp;
}

// 32. 0x0297cb30 (79i, hot_0): sead::TaskMgr::beforeCalc body
ACNH_HOT void hle_game_0297cb30(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    c->x[0] = x19 + 0x208ull;
    t55_call(c, 0x0297a1d0ull, 0x0297cb50ull);

    c->x[0] = x19;
    t55_call_hle(c, hle_sead_cs_try_lock, 0x029a25b0ull, 0x0297cb58ull);
    if (((uint32_t)c->x[0] & 1u) == 0u) {
        return;
    }

    uint64_t act_head = x19 + 0x88ull;
    uint64_t act_node = t55_ld64(m, u19 + 0x90u);
    if (act_node != act_head) {
        uint64_t dst_list = x19 + 0xd0ull;
        do {
            uint64_t task = t55_ld64(m, (uint32_t)act_node + 0x10u);
            act_node      = t55_ld64(m, (uint32_t)act_node + 0x8u);
            if ((t55_ld8(m, (uint32_t)task + 0x60u) & 2u) != 0u) {
                c->x[0] = x19;
                c->x[1] = task;
                t55_call(c, 0x0297c850ull, 0x0297cb90ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    c->x[0] = x19;
                    t55_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x0297cb9cull);
                    if (t55_ld32(m, (uint32_t)task + 0xb8u) == 4u) {
                        t55_st32(m, (uint32_t)task + 0xb8u, 6u);
                        uint64_t fn88 = t55_ld64(m, t55_ldp32(m, (uint32_t)task) + 0x88u);
                        c->x[0] = task;
                        t55_call(c, fn88, 0x0297cbbcull);
                        uint64_t fn90 = t55_ld64(m, t55_ldp32(m, (uint32_t)task) + 0x90u);
                        c->x[0] = task;
                        t55_call(c, fn90, 0x0297cbccull);
                        c->x[0] = x19;
                        c->x[1] = dst_list;
                        c->x[2] = task;
                        t55_call(c, 0x0297c640ull, 0x0297cbdcull);
                    }
                    c->x[0] = x19;
                    t55_call_hle(c, hle_sead_cs_unlock, 0x029a25c0ull, 0x0297cbe4ull);
                }
            }
        } while (act_node != act_head);
    }

    uint64_t dst_head = x19 + 0xd0ull;
    uint64_t dst_node = t55_ld64(m, u19 + 0xd8u);
    while (dst_node != dst_head) {
        uint64_t task = t55_ld64(m, (uint32_t)dst_node + 0x10u);
        uint64_t fn88 = t55_ld64(m, t55_ldp32(m, (uint32_t)task) + 0x88u);
        c->x[0] = task;
        t55_call(c, fn88, 0x0297cc10ull);

        uint64_t fn90 = t55_ld64(m, t55_ldp32(m, (uint32_t)task) + 0x90u);
        c->x[0] = task;
        t55_call(c, fn90, 0x0297cc24ull);

        c->x[0] = task + 0x20ull;
        t55_call(c, 0x02968730ull, 0x0297cc2cull);

        c->x[0] = x19;
        c->x[1] = task;
        t55_call(c, 0x0297c740ull, 0x0297cc38ull);

        dst_node = t55_ld64(m, u19 + 0xd8u);
    }

    c->x[0] = x19;
    t55_tailcall_hle(c, hle_sead_cs_unlock, 0x029a25c0ull);
}

// 31. 0x0297ce80 (1i, hot_0): sead::TaskMgr::beforeCalc thunk -> 0x0297cb30
ACNH_HOT void hle_game_0297ce80(Cpu *c) {
    t55_tailcall_hle(c, hle_game_0297cb30, 0x0297cb30ull);
}

// 33. 0x017a1f40 (86L, hot_0_t2_063): Stage-8 DrawList filter + sort/apply/draw
ACNH_HOT void hle_game_017a1f40(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x150ull);
    c->sp = (uint64_t)sp32;

    uint64_t x21 = c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t x19 = c->x[3];

    uint64_t dl0 = t55_ld64(m, (uint32_t)x21 + 0x290u);
    t55_st32(m, (uint32_t)dl0 + 0x3cu, 0u);
    t55_st64(m, (uint32_t)dl0 + 0x1cu, 0ull);

    uint64_t x22 = t55_ld64(m, (uint32_t)x19 + 0x3e8u);
    int32_t  cnt = (int32_t)t55_ld32(m, (uint32_t)x22 + 0x7cu);
    if (cnt >= 1) {
        uint64_t limit = (uint64_t)(uint32_t)cnt;
        for (uint64_t i = 0ull; i < limit; i++) {
            uint64_t arr  = t55_ld64(m, (uint32_t)x22 + 0x68u);
            uint64_t item = t55_ld64(m, (uint32_t)(arr + (i << 3)));
            uint64_t p0   = t55_ld64(m, (uint32_t)item);
            uint64_t p8   = t55_ld64(m, (uint32_t)p0 + 8u);
            if (p8 == 0ull) continue;
            uint64_t p70  = t55_ld64(m, (uint32_t)p8 + 0x70u);
            if (p70 == 0ull) continue;
            uint32_t idx  = (uint32_t)t55_ld16(m, (uint32_t)t55_ld64(m, (uint32_t)item) + 0x16u);
            uint64_t f_ar = t55_ld64(m, (uint32_t)p70 + 0x10u);
            uint32_t flg  = t55_ld32(m, (uint32_t)(f_ar + ((uint64_t)idx << 2)));
            if (((flg >> 18) & 1u) == 0u) continue;

            uint64_t dl   = t55_ld64(m, (uint32_t)x21 + 0x290u);
            uint64_t d_ar = t55_ld64(m, (uint32_t)dl + 0x30u);
            uint32_t pos  = t55_atomic_fetch_add32(c, dl + 0x3cull, 1u);
            t55_st64(m, (uint32_t)(d_ar + ((uint64_t)(int64_t)(int32_t)pos << 3)), item);
        }
    }

    c->x[0] = t55_ld64(m, (uint32_t)x21 + 0x290u);
    t55_call_hle(c, hle_game_02ae3d90, 0x02ae3d90ull, 0x017a1fe8ull);

    uint64_t gc_va = (uint64_t)(sp32 + 0x20u);
    c->x[0] = gc_va;
    t55_call(c, 0x029a62e0ull, 0x017a1ff0ull);

    t55_st16(m, sp32 + 0x20u, 0x0101u);
    t55_st32(m, sp32 + 0x3cu, t55_ld32(m, sp32 + 0x3cu) & 0xfffffff0u);
    t55_st32(m, sp32 + 0x24u, t55_ld32(m, sp32 + 0x24u) & 0xfffffffeu);
    t55_st8(m,  sp32 + 0x85u, 1u);

    c->x[0] = gc_va;
    c->x[1] = x20;
    t55_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x017a2024ull);

    uint64_t ss_vt = (uint64_t)t55_ldp32(m, 0x042d0668u) + 0x10ull;
    t55_st64(m, sp32 + 0x10u, ss_vt);
    t55_st64(m, sp32 + 0x18u, 0x0394b92aull);
    t55_st32(m, sp32 + 0x08u, 0x20000000u);
    t55_st32(m, sp32 + 0x00u, 0x0000ffffu);

    c->x[0] = (uint64_t)(sp32 + 0x98u);
    c->x[1] = (uint64_t)(sp32 + 0x10u);
    c->x[2] = t55_ld64(m, (uint32_t)x21 + 0x290u);
    c->x[3] = (uint64_t)(sp32 + 0x08u);
    c->x[4] = 0ull;
    c->x[5] = 2ull;
    c->x[6] = 0ull;
    c->x[7] = 0x10000ull;
    t55_call(c, 0x02adcf00ull, 0x017a2070ull);

    c->x[0] = x19;
    c->x[1] = x20;
    c->x[2] = (uint64_t)(sp32 + 0x98u);
    t55_call_hle(c, hle_game_02adea80, 0x02adea80ull, 0x017a2080ull);

    c->sp = saved_sp;
}

// ============================================================================
// Group 5: Lp::Net::calc + Siblings (3 PCs)
// ============================================================================

// 36. 0x026c87f0 (5i, main_p6): Lp::Net global singleton getter
ACNH_HOT void hle_game_026c87f0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       g  = t55_ldp32(m, 0x04313cf8u);
    uint32_t       p0 = t55_ldp32(m, g);
    c->x[0]           = t55_ld64(m, p0 + 0x88u);
}

// 35. 0x026d7cc0 (82L, hot_0_t1_009): Lp::Net state machine calc
ACNH_HOT void hle_game_026d7cc0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    {
        uint32_t g   = t55_ldp32(m, 0x04313cf8u);
        uint32_t p0  = t55_ldp32(m, g);
        uint64_t obj = t55_ld64(m, p0 + 0x90u);
        uint64_t fn  = (uint64_t)t55_ld32(m, t55_ldp32(m, (uint32_t)obj) + 0x40u);
        c->x[0] = obj;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x026d7ce4ull);
        }
#else
        t55_call(c, fn, 0x026d7ce4ull);
#endif
    }

    uint32_t flags = t55_ld32(m, u19 + 0xa4u);
    if ((flags & 1u) != 0u) {
        uint64_t fn = (uint64_t)t55_ld32(m, t55_ldp32(m, u19) + 0xf8u);
        c->x[0] = x19;
        t55_call(c, fn, 0x026d7d10ull);
        flags = t55_ld32(m, u19 + 0xa4u) & ~1u;
        t55_st32(m, u19 + 0xa4u, flags);
    }
    if ((flags & 2u) != 0u) {
        uint64_t fn = (uint64_t)t55_ld32(m, t55_ldp32(m, u19) + 0x100u);
        c->x[0] = x19;
        t55_call(c, fn, 0x026d7d4cull);
        flags = t55_ld32(m, u19 + 0xa4u) & ~2u;
        t55_st32(m, u19 + 0xa4u, flags);
    }
    if ((flags & 4u) != 0u) {
        uint64_t fn = (uint64_t)t55_ld32(m, t55_ldp32(m, u19) + 0x108u);
        c->x[0] = x19;
        t55_call(c, fn, 0x026d7d94ull);
        flags = t55_ld32(m, u19 + 0xa4u) & ~4u;
        t55_st32(m, u19 + 0xa4u, flags);
    }

    {
        uint64_t fn = (uint64_t)t55_ld32(m, t55_ldp32(m, u19) + 0xd8u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x026d7dbcull);
        }
#else
        t55_call(c, fn, 0x026d7dbcull);
#endif
    }

    if (t55_ld8(m, u19 + 0xa0u) != 0u) {
        uint64_t sub = t55_ld64(m, u19 + 0x58u);
        uint64_t fn  = t55_ld64(m, t55_ldp32(m, (uint32_t)sub) + 0x18u);
        c->x[0] = sub;
        c->x[1] = fn;
#ifndef GAME_HOT_HLE_STANDALONE
        if (t55_is_noop_ret_vfn(fn)) {
            return;
        }
#endif
        t55_tailcall(c, fn);
    }
}

// 34. 0x02c68990 (24i, main_p7): Lp::Net::calc
ACNH_HOT void hle_game_02c68990(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x19 = c->x[0];
    uint32_t       u19 = (uint32_t)x19;

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q13 / E8: On steady dense Island (warmup == 0) when strictly offline & idle (no pending
    // net transition flags in [p320 + 0xa4]), decimate Lp::Net::calc to 2 Hz (every 15th frame),
    // preserving instant wake whenever [p320 + 0xa4] & 7 != 0.
    if (acnh_perf_dense_island_active()) {
        uint64_t p320 = t55_ld64(m, u19 + 0x320u);
        bool     idle = (p320 == 0ull) || ((t55_ld32(m, (uint32_t)p320 + 0xa4u) & 7u) == 0u);
        if (idle && (acnh_perf_get_frame_count32() % 15u) != 0u) {
            return;
        }
    }
#endif

    t55_call_hle(c, hle_game_026c87f0, 0x026c87f0ull, 0x02c689a4ull);
    c->x[0] = c->x[0] + 0x3a8ull;
    t55_call_hle(c, hle_sead_event_set_signal, 0x029a2810ull, 0x02c689acull);

    c->x[0] = t55_ld64(m, u19 + 0x320u);
    t55_call_hle(c, hle_game_026d7cc0, 0x026d7cc0ull, 0x02c689b4ull);

    {
        uint64_t p3d8 = t55_ld64(m, u19 + 0x3d8u);
        uint64_t fn   = t55_ld64(m, t55_ldp32(m, (uint32_t)p3d8) + 0xb8u);
        c->x[0] = p3d8;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x02c689c4ull);
        }
#else
        t55_call(c, fn, 0x02c689c4ull);
#endif
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = t55_ld64(m, t55_ldp32(m, 0x042f75c0u));
    t55_call(c, 0x02c5ea90ull, 0x02c689d4ull);
#endif
    // Note: 0x02c5ea90 is a verified 1-insn `ret` no-op in ACNH v1.0.0.

    {
        uint64_t p3d0 = t55_ld64(m, u19 + 0x3d0u);
        uint64_t fn   = t55_ld64(m, t55_ldp32(m, (uint32_t)p3d0) + 0x10u);
        c->x[0] = p3d0;
#ifndef GAME_HOT_HLE_STANDALONE
        if (!t55_is_noop_ret_vfn(fn)) {
            t55_call(c, fn, 0x02c689e4ull);
        }
#else
        t55_call(c, fn, 0x02c689e4ull);
#endif
    }

    c->x[0] = t55_ld64(m, u19 + 0x3f0u);
#ifdef GAME_HOT_HLE_STANDALONE
    t55_tailcall(c, 0x02c6ae80ull);
#endif
    // Note: 0x02c6ae80 is a verified 1-insn `ret` no-op in ACNH v1.0.0.
}

// ============================================================================
// Group 6: Wave Q15 (Eng 4) Hot Lifted PCs (4 PCs)
// ============================================================================

// 37. 0x024a09f0 (5i, main_p5, 1.8% PC): nn::ui2d::ResTextureInfo::GetSize (sret in x8)
ACNH_HOT void hle_game_024a09f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x9 = t55_ldp32(m, (uint32_t)c->x[0] + 0x10u);
    uint32_t x8 = (uint32_t)c->x[8];
    uint16_t w  = t55_ld16(m, x9 + 0x24u);
    uint16_t h  = t55_ld16(m, x9 + 0x28u);
    t55_st16(m, x8,      w);
    t55_st16(m, x8 + 2u, h);
}

// 38. 0x029d1110 (26i, main_p7, 1.5% PC): agl::RenderTarget::updateTextureView
//     Calls nvnTextureViewSetDefaults(x0+0xa8), SetLevels(mip, 1), tail SetLayers(layer, 1).
ACNH_HOT void hle_game_029d1110(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    uint64_t x20 = x19 + 0xa8ull;

#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(
            T55_NVN_IS_DIRECT(m, 0x04317c10u, nvnTextureViewSetDefaults) &&
            T55_NVN_IS_DIRECT(m, 0x04317c18u, nvnTextureViewSetLevels) &&
            T55_NVN_IS_DIRECT(m, 0x04318208u, nvnTextureViewSetLayers), 1)) {
        uint8_t  mip   = t55_ld8(m, u19 + 0xd6u);
        uint16_t layer = t55_ld16(m, u19 + 0xd4u);
        uint32_t tv    = u19 + 0xa8u;
        // Exact union of nvnTextureViewSetDefaults + SetLevels(mip, 1) + SetLayers(layer, 1)
        memset(m + tv, 0, 0x28u);
        t55_st32(m, tv + 0x00u, 3u);
        t55_st16(m, tv + 0x04u, (uint16_t)mip);
        t55_st16(m, tv + 0x06u, 1u);
        t55_st16(m, tv + 0x08u, layer);
        t55_st16(m, tv + 0x0au, 1u);
        c->x[0] = x20;
        c->x[1] = (uint64_t)layer;
        c->x[2] = 1ull;
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    c->sp             = saved_sp - 0x20ull;

    // 1. nvnTextureViewSetDefaults(x20) via GOT 0x04317c10
    {
        uint64_t fn1 = t55_ld64(m, t55_ldp32(m, 0x04317c10u));
        c->x[0]      = x20;
        t55_call(c, fn1, 0x029d1138ull);
    }

    // 2. nvnTextureViewSetLevels(x20, [x19+0xd6], 1) via GOT 0x04317c18
    {
        uint64_t fn2 = t55_ld64(m, t55_ldp32(m, 0x04317c18u));
        c->x[0]      = x20;
        c->x[1]      = (uint64_t)t55_ld8(m, u19 + 0xd6u);
        c->x[2]      = 1ull;
        t55_call(c, fn2, 0x029d1154ull);
    }

    // 3. tail nvnTextureViewSetLayers(x20, [x19+0xd4], 1) via GOT 0x04318208
    {
        uint64_t fn3 = t55_ld64(m, t55_ldp32(m, 0x04318208u));
        c->sp        = saved_sp;
        c->x[0]      = x20;
        c->x[1]      = (uint64_t)t55_ld16(m, u19 + 0xd4u);
        c->x[2]      = 1ull;
        c->x[3]      = fn3;
        t55_tailcall(c, fn3);
    }
}

#ifndef GAME_HOT_HLE_STANDALONE
// Exact 0-ULP inlined 0x01a0ead0 (39i, tapered trapezoid containment, calling 0x0152c770)
ACNH_ALWAYS_INLINE uint32_t t55_trap_contains_01a0ead0(const uint8_t *m, uint32_t trap,
                                                       int32_t px, int32_t py) {
    if ((int32_t)t55_ld32(m, trap + 0x10u) > px) return 0u;
    if (px > (int32_t)t55_ld32(m, trap + 0x20u)) return 0u;
    if ((int32_t)t55_ld32(m, trap + 0x14u) > py) return 0u;
    if (py > (int32_t)t55_ld32(m, trap + 0x24u)) return 0u;
    float slope = t55_ldf32(m, trap + 0x28u);
    if (slope == 0.0f) return 1u;
    int32_t dy    = (int32_t)((uint32_t)py - t55_ld32(m, trap + 0x14u));
    int32_t inset = t55_fcvtzs_s32(slope * (float)dy);
    if (inset < 1) return 1u;
    int32_t lo = (int32_t)(t55_ld32(m, trap + 0x10u) + (uint32_t)inset);
    int32_t hi = (int32_t)(t55_ld32(m, trap + 0x20u) - (uint32_t)inset);
    return (lo <= px && px <= hi) ? 1u : 0u;
}
#endif

// 39. 0x014a28f0 (116i, main_p1, 0.9% self): FieldObjSubMgr::updateSpawnGrid
ACNH_HOT void hle_game_014a28f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0xd0ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    // 0x014a290c..0x014a2928: BitFlag::testGlobal(0)
    t55_st32(m, sp32 + 0x40u, 0u);
    c->x[0] = sp + 0x40ull;
    t55_call_hle(c, hle_game_01fe8ab0, 0x01fe8ab0ull, 0x014a291cull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t55_call(c, 0x014a85f0ull, 0x014a2928ull);
        c->sp = saved_sp;
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Lossless 0-ULP native C grid walk:
    //   - Inlines UnitBox copy (0x0152c090), iterator begin/end/inc/cmp/deref (0x0152c950/970/b3a0/960/9b0/9e0),
    //     loaded & priority bitset tests (0x014ac510), tapered trapezoid test (0x01a0ead0), and no-op dtors.
    //   - Skips aligned 32-cell runs where the loaded bitset word == 0xffffffffu in 1 instruction.
    //   - Materializes exact UnitCoord at [sp + 0x30] only when 0x014a7fc0 is actually invoked.
    int32_t min_x = (int32_t)t55_ld32(m, u19 + 0x145d8u);
    int32_t min_y = (int32_t)t55_ld32(m, u19 + 0x145dcu);
    int32_t max_x = (int32_t)t55_ld32(m, u19 + 0x145e8u);
    int32_t max_y = (int32_t)t55_ld32(m, u19 + 0x145ecu);

    int32_t end_x = min_x;
    int32_t end_y = (int32_t)((uint32_t)max_y + 1u);
    int32_t cx    = min_x;
    int32_t cy    = min_y;

    uint32_t x20      = u19 + 0x145f8u;
    uint32_t x21      = u19 + 0x169f8u;
    uint32_t x22      = u19 + 0x14568u;
    uint32_t x23      = u19 + 0x14508u;
    uint64_t coord_vt = 0ull;

    while (cx != end_x || cy != end_y) {
        if ((uint32_t)cx <= 0x11fu && (uint32_t)cy <= 0xffu) {
            uint32_t idx  = (uint32_t)cy * 0x120u + (uint32_t)cx;
            uint32_t bit  = idx & 31u;
            uint32_t word = t55_ld32(m, x20 + ((idx >> 5) << 2));
            if (bit == 0u && word == 0xffffffffu && cy != end_y &&
                cx <= 0x100 && cx + 31 < max_x) {
                cx += 32;
                continue;
            }
            if (((word >> bit) & 1u) == 0u) {
                uint32_t prio = (t55_ld32(m, x21 + ((idx >> 5) << 2)) >> bit) & 1u;
                uint32_t trap = prio ? x23 : x22;
                if (t55_trap_contains_01a0ead0(m, trap, cx, cy) != 0u) {
                    if (__builtin_expect(coord_vt == 0ull, 0)) {
                        coord_vt = t55_ld64(m, 0x042e4368u) + 0x10ull;
                    }
                    t55_st64(m, sp32 + 0x30u, coord_vt);
                    t55_st32(m, sp32 + 0x38u, (uint32_t)cx);
                    t55_st32(m, sp32 + 0x3cu, (uint32_t)cy);
                    c->x[0] = x19;
                    c->x[1] = sp + 0x30ull;
                    c->x[2] = (uint64_t)prio;
                    t55_call(c, 0x014a7fc0ull, 0x014a2a78ull);
                }
            }
        }
        if (cx < max_x) {
            cx = (int32_t)((uint32_t)cx + 1u);
        } else {
            cx = min_x;
            cy = (int32_t)((uint32_t)cy + 1u);
        }
    }

    c->sp = saved_sp;
#else
    // Standalone exact-call path for Unicorn differential verification of all 116 insns
    c->x[0] = sp + 0x40ull;
    c->x[1] = x19 + 0x145c8ull;
    t55_call(c, 0x0152c090ull, 0x014a2940ull);

    t55_st64(m, sp32 + 0x40u, t55_ld64(m, 0x042e2408u) + 0x10ull);
    t55_st32(m, sp32 + 0x68u, t55_ld32(m, u19 + 0x145f0u));

    uint64_t p_min = sp + 0x48ull;
    uint64_t p_max = sp + 0x58ull;

    c->x[0] = sp + 0x20ull;
    c->x[1] = p_min;
    c->x[2] = p_max;
    c->x[3] = p_min;
    t55_call(c, 0x0152c950ull, 0x014a297cull);

    c->x[0] = sp + 0x70ull; // x29 - 0x50
    c->x[1] = p_min;
    c->x[2] = p_max;
    c->x[3] = p_max;
    t55_call(c, 0x0152c950ull, 0x014a2990ull);

    c->x[0] = sp + 0x70ull;
    t55_call(c, 0x0152c970ull, 0x014a2998ull);

    uint64_t r0 = c->x[0];
    t55_st64(m, sp32 + 0x00u, t55_ld64(m, (uint32_t)r0));
    t55_st64(m, sp32 + 0x08u, t55_ld64(m, (uint32_t)r0 + 8u));
    c->x[0] = sp + 0x10ull;
    c->x[1] = r0 + 0x10ull;
    t55_call(c, 0x0152b3a0ull, 0x014a29b4ull);

    c->x[0] = sp + 0x70ull;
    t55_call(c, 0x0152c960ull, 0x014a29bcull);

    c->x[0] = sp + 0x20ull;
    c->x[1] = sp;
    t55_call(c, 0x0152c9b0ull, 0x014a29c8ull);

    if ((c->x[0] & 1ull) != 0ull) {
        uint64_t x20 = x19 + 0x145f8ull;
        uint64_t x21 = x19 + 0x169f8ull;
        uint64_t x22 = x19 + 0x14568ull;
        uint64_t x23 = x19 + 0x14508ull;
        do {
            c->x[0] = sp + 0x20ull;
            t55_call(c, 0x0152c9e0ull, 0x014a2a04ull);
            uint64_t x24 = c->x[0];
            uint32_t u24 = (uint32_t)x24;

            c->x[0] = x20;
            c->x[1] = (uint64_t)t55_ld32(m, u24 + 8u);
            c->x[2] = (uint64_t)t55_ld32(m, u24 + 0xcu);
            c->x[3] = 1ull;
            t55_call(c, 0x014ac510ull, 0x014a2a18ull);

            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = x21;
                c->x[1] = (uint64_t)t55_ld32(m, u24 + 8u);
                c->x[2] = (uint64_t)t55_ld32(m, u24 + 0xcu);
                c->x[3] = 0ull;
                t55_call(c, 0x014ac510ull, 0x014a2a2cull);

                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = x23;
                    c->x[1] = x24;
                    c->x[2] = 0ull;
                    t55_call(c, 0x01a0ead0ull, 0x014a2a40ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = x19;
                        c->x[1] = x24;
                        c->x[2] = 1ull;
                        t55_call(c, 0x014a7fc0ull, 0x014a2a78ull);
                    }
                } else {
                    c->x[0] = x22;
                    c->x[1] = x24;
                    c->x[2] = 0ull;
                    t55_call(c, 0x01a0ead0ull, 0x014a2a64ull);
                    if ((c->x[0] & 1ull) != 0ull) {
                        c->x[0] = x19;
                        c->x[1] = x24;
                        c->x[2] = 0ull;
                        t55_call(c, 0x014a7fc0ull, 0x014a2a78ull);
                    }
                }
            }

            c->x[0] = sp + 0x20ull;
            t55_call(c, 0x0152c970ull, 0x014a2a80ull);
            c->x[0] = sp + 0x20ull;
            c->x[1] = sp;
            t55_call(c, 0x0152c9b0ull, 0x014a2a8cull);
        } while ((c->x[0] & 1ull) != 0ull);
    }

    c->x[0] = sp;
    t55_call(c, 0x0152c960ull, 0x014a2a98ull);
    c->x[0] = sp + 0x20ull;
    t55_call(c, 0x0152c960ull, 0x014a2aa0ull);
    c->x[0] = sp + 0x40ull;
    t55_call(c, 0x0152c0e0ull, 0x014a2aa8ull);
    c->sp = saved_sp;
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
// Exact 0-ULP inlined 0x02ad51b0 (4i leaf)
ACNH_ALWAYS_INLINE void t55_inline_02ad51b0(uint8_t *m, uint64_t obj, int32_t idx, uint32_t val) {
    uint32_t dst = (uint32_t)(obj + (uint64_t)((int64_t)idx * 0x118ll));
    t55_st32(m, dst + 0xbf4u, val);
}

// Exact 0-ULP inlined 0x02ad3de0 (12i leaf)
ACNH_ALWAYS_INLINE void t55_inline_02ad3de0(uint8_t *m, uint64_t obj, int32_t idx,
                                            uint32_t flag, uint32_t src_va) {
    uint32_t dst = (uint32_t)(obj + (uint64_t)((int64_t)idx * 0x118ll));
    uint8_t  b   = t55_ld8(m, dst + 0xd02u);
    b            = (uint8_t)((flag & 1u) ? (b | 1u) : (b & 0xfeu));
    t55_st8(m, dst + 0xd02u, b);
    uint64_t q0 = t55_ld64(m, src_va);
    uint64_t q1 = t55_ld64(m, src_va + 8u);
    t55_st64(m, dst + 0xc00u, q1);
    t55_st64(m, dst + 0xbf8u, q0);
}

// Exact 0-ULP inlined 0x029a9be0 (31i leaf): sead::Viewport::getOnFrameBufferSize
ACNH_ALWAYS_INLINE void t55_inline_029a9be0(uint8_t *m, uint32_t vp, uint32_t out_va, uint32_t fb) {
    float dx = t55_ldf32(m, vp + 0x10u) - t55_ldf32(m, vp + 0x08u);
    float dy = t55_ldf32(m, vp + 0x14u) - t55_ldf32(m, vp + 0x0cu);
    t55_stf32(m, out_va + 0u, dx);
    t55_stf32(m, out_va + 4u, dy);
    uint32_t ori = t55_ld32(m, vp + 0x18u);
    float vx, vy;
    if ((uint32_t)(ori - 1u) <= 1u) {
        vx = dy;
        vy = dx;
        t55_stf32(m, out_va + 0u, dy);
        t55_stf32(m, out_va + 4u, dx);
    } else {
        vx = dx;
        vy = dy;
    }
    vx = vx / t55_ldf32(m, fb + 0x08u);
    t55_stf32(m, out_va + 0u, vx);
    vy = vy / t55_ldf32(m, fb + 0x0cu);
    t55_stf32(m, out_va + 4u, vy);
    vx = vx * (t55_ldf32(m, fb + 0x18u) - t55_ldf32(m, fb + 0x10u));
    t55_stf32(m, out_va + 0u, vx);
    vy = vy * (t55_ldf32(m, fb + 0x1cu) - t55_ldf32(m, fb + 0x14u));
    t55_stf32(m, out_va + 4u, vy);
}

// Exact 0-ULP inlined 0x029a9910 (20i leaf): sead::Viewport::setByFrameBuffer
ACNH_ALWAYS_INLINE void t55_inline_029a9910(uint8_t *m, uint32_t vp, uint32_t fb) {
    uint32_t ori = t55_ld32(m, vp + 0x18u);
    if (ori > 5u) return;
    float s0, s1;
    if (((1u << ori) & 0x39u) != 0u) {
        s0 = t55_ldf32(m, fb + 0x08u);
        s1 = t55_ldf32(m, fb + 0x0cu);
    } else {
        s1 = t55_ldf32(m, fb + 0x08u);
        s0 = t55_ldf32(m, fb + 0x0cu);
    }
    float mn0 = t55_fmin_f32(s0, 0.0f);
    float mx0 = t55_fmaxnm_f32(s0, 0.0f);
    float mn1 = t55_fmin_f32(s1, 0.0f);
    float mx1 = t55_fmaxnm_f32(s1, 0.0f);
    t55_stf32(m, vp + 0x10u, mx0);
    t55_stf32(m, vp + 0x08u, mn0);
    t55_stf32(m, vp + 0x0cu, mn1);
    t55_stf32(m, vp + 0x14u, mx1);
}
#endif

// 40. 0x02b451d0 (427i, main_p7, 1.0% self): gsys::Layer::setupViewBuffer
ACNH_HOT void hle_game_02b451d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x90ull;
    uint32_t sp32     = (uint32_t)sp;
    c->sp             = sp;

    uint64_t x21 = c->x[0];
    uint32_t u21 = (uint32_t)x21;
    uint32_t w1  = (uint32_t)c->x[1];
    uint64_t x2  = c->x[2];
    uint32_t u2  = (uint32_t)x2;
    uint64_t x19 = c->x[3];
    uint32_t u19 = (uint32_t)x19;
    uint32_t w20 = (uint32_t)c->x[4];
    uint64_t x22 = c->x[5];

    // 0x02b451f8..0x02b45210: select view slot x25
    uint32_t cap = t55_ld32(m, u21 + 8u);
    uint64_t x9  = t55_ld64(m, u21 + 0x10u);
    uint64_t x10 = x9 + (uint64_t)((int64_t)(int32_t)w1 * 0x2558ll);
    uint64_t x25 = (cap > w1) ? x10 : x9;
    uint32_t u25 = (uint32_t)x25;

    // 0x02b4520c..0x02b45240: copy frame buffer bounds & clear +0x98
    t55_st32(m, u25 + 0x48u, t55_ld32(m, u2 + 0x10u));
    t55_st32(m, u25 + 0x4cu, t55_ld32(m, u2 + 0x14u));
    t55_st32(m, u25 + 0x50u, t55_ld32(m, u2 + 0x18u));
    t55_st32(m, u25 + 0x54u, t55_ld32(m, u2 + 0x1cu));
    t55_st32(m, u25 + 0x40u, t55_ld32(m, u2 + 0x08u));
    t55_st32(m, u25 + 0x44u, t55_ld32(m, u2 + 0x0cu));
    t55_st64(m, u25 + 0x98u, 0ull);

    // 0x02b45244..0x02b45268: bl 0x01667160(x25+0xa0, [x2+0x20]+8, [x25+0x176], [x25+0x174])
    {
        uint64_t p20 = t55_ld64(m, u2 + 0x20u);
        c->x[0]      = x25 + 0xa0ull;
        c->x[1]      = p20 + 8ull;
        c->x[2]      = (uint64_t)t55_ld8(m, u25 + 0x176u);
        c->x[3]      = (uint64_t)t55_ld16(m, u25 + 0x174u);
        t55_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02b4526cull);
    }

    // 0x02b4526c..0x02b4529c: copy viewport from x19 into x25+0x18..0x33
    t55_st32(m, u25 + 0x18u, t55_ld32(m, u19 + 0x08u));
    t55_st32(m, u25 + 0x1cu, t55_ld32(m, u19 + 0x0cu));
    t55_st32(m, u25 + 0x20u, t55_ld32(m, u19 + 0x10u));
    t55_st32(m, u25 + 0x24u, t55_ld32(m, u19 + 0x14u));
    t55_st64(m, u25 + 0x28u, t55_ld64(m, u19 + 0x18u));
    t55_st32(m, u25 + 0x30u, t55_ld32(m, u19 + 0x20u));

    // 0x02b45298..0x02b45374: propagate flag bits from [x25+4] into [*(x25+0x2110)+0x498/+0xa88] & [x25+8]
    if ((t55_ld32(m, u25 + 4u) & 0x42u) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0x498u, t55_ld32(m, p + 0x498u) | 1u);
    }
    if ((t55_ld32(m, u25 + 4u) & 0x84u) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0x498u, t55_ld32(m, p + 0x498u) | 2u);
    }
    if ((t55_ld32(m, u25 + 4u) & 0x108u) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0x498u, t55_ld32(m, p + 0x498u) | 4u);
    }
    if ((t55_ld32(m, u25 + 4u) & 0x210u) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0x498u, t55_ld32(m, p + 0x498u) | 8u);
    }
    if ((t55_ld32(m, u25 + 4u) & 0x420u) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0x498u, t55_ld32(m, p + 0x498u) | 0x10u);
    }
    if ((t55_ld32(m, u25 + 4u) & (1u << 17)) != 0u) {
        uint32_t p = t55_ldp32(m, u25 + 0x2110u);
        t55_st32(m, p + 0xa88u, t55_ld32(m, p + 0xa88u) | 2u);
    }
    {
        uint32_t f4 = t55_ld32(m, u25 + 4u) & 0x000607feu;
        t55_st32(m, u25 + 8u, t55_ld32(m, u25 + 8u) | f4);
    }

    // 0x02b45378..0x02b453d4: 2x 0x02ad51b0 + 2x 0x02ad3de0
#ifndef GAME_HOT_HLE_STANDALONE
    t55_inline_02ad51b0(m, t55_ld64(m, u25 + 0x2110u), 0, (~(uint32_t)t55_ld16(m, u21 + 0x1au)) & 1u);
    t55_inline_02ad51b0(m, t55_ld64(m, u25 + 0x2110u), 1, 1u & ~(t55_ld32(m, u21 + 0x18u) >> 17));
    t55_inline_02ad3de0(m, t55_ld64(m, u25 + 0x2110u), 0, (t55_ld32(m, u21 + 0x18u) >> 13) & 1u, u21 + 0x88u);
    t55_inline_02ad3de0(m, t55_ld64(m, u25 + 0x2110u), 1, (t55_ld32(m, u21 + 0x18u) >> 14) & 1u, u21 + 0x98u);
#else
    c->x[0] = t55_ld64(m, u25 + 0x2110u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)((~(uint32_t)t55_ld16(m, u21 + 0x1au)) & 1u);
    t55_call(c, 0x02ad51b0ull, 0x02b45390ull);

    c->x[0] = t55_ld64(m, u25 + 0x2110u);
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)(1u & ~(t55_ld32(m, u21 + 0x18u) >> 17));
    t55_call(c, 0x02ad51b0ull, 0x02b453a8ull);

    c->x[0] = t55_ld64(m, u25 + 0x2110u);
    c->x[1] = 0ull;
    c->x[2] = (uint64_t)((t55_ld32(m, u21 + 0x18u) >> 13) & 1u);
    c->x[3] = x21 + 0x88ull;
    t55_call(c, 0x02ad3de0ull, 0x02b453c0ull);

    c->x[0] = t55_ld64(m, u25 + 0x2110u);
    c->x[1] = 1ull;
    c->x[2] = (uint64_t)((t55_ld32(m, u21 + 0x18u) >> 14) & 1u);
    c->x[3] = x21 + 0x98ull;
    t55_call(c, 0x02ad3de0ull, 0x02b453d8ull);
#endif

    // 0x02b453d8..0x02b45400: update [x25]
    {
        uint32_t v0 = t55_ld32(m, u25);
        v0          = ((w20 & 4u) == 0u) ? (v0 & 0xfffffff6u) : ((v0 | 1u) & 0xfffffff7u);
        t55_st32(m, u25, v0);
    }

    // 0x02b45404 & 0x02b45414: viewport size into [x29-0x38 = sp+0x48] and dead pos into [sp+8]
#ifndef GAME_HOT_HLE_STANDALONE
    t55_inline_029a9be0(m, u25 + 0x10u, sp32 + 0x48u, u25 + 0x38u);
    // Note: 0x029a9a80 only writes dead stack slot [sp + 8] (never read in 0x02b451d0).
#else
    c->x[0] = x25 + 0x10ull;
    c->x[1] = sp + 0x48ull;
    c->x[2] = x25 + 0x38ull;
    t55_call(c, 0x029a9be0ull, 0x02b45408ull);

    c->x[0] = x25 + 0x10ull;
    c->x[1] = sp + 8ull;
    c->x[2] = x25 + 0x38ull;
    t55_call(c, 0x029a9a80ull, 0x02b45418ull);
#endif

    // 0x02b45418..0x02b454e8: compute dynamic-res scale & branch decision
    uint32_t w9_sz = t55_ld32(m, sp32 + 0x48u);
    uint32_t w8_sz = t55_ld32(m, sp32 + 0x4cu);
    if ((w20 & 8u) != 0u) {
        w9_sz = 0x41000000u; // 8.0f
        w8_sz = 0x41000000u; // 8.0f
    }
    float s8 = t55_u32_to_f32(w9_sz);
    float s9 = t55_u32_to_f32(w8_sz);

    float fb_w = t55_ldf32(m, u25 + 0x50u) - t55_ldf32(m, u25 + 0x48u);
    float fb_h = t55_ldf32(m, u25 + 0x54u) - t55_ldf32(m, u25 + 0x4cu);
    float s0   = s8 / fb_w;
    float s1   = s9 / fb_h;

    uint32_t rw8 = t55_ld32(m, u25 + 0x2108u);
    uint32_t rw9 = t55_ld32(m, u25 + 0x210cu);
    if (x22 != 0ull && (t55_ld8(m, (uint32_t)x22 + 0x1cu) & 1u) != 0u) {
        uint32_t u22   = (uint32_t)x22;
        int64_t  idx64 = (int64_t)(int32_t)t55_ld32(m, u22 + 0x18u);
        uint64_t base  = t55_ld64(m, u22 + 0x10u);
        uint32_t lim   = t55_ld32(m, u22 + 0x08u);
        uint64_t elem  = (lim > (uint32_t)idx64) ? (base + (uint64_t)(idx64 * 0x588ll)) : base;
        float    sc    = t55_ldf32(m, (uint32_t)elem + 0x28u);
        rw8            = t55_f32_to_u32(sc * t55_u32_to_f32(rw8));
        rw9            = t55_f32_to_u32(sc * t55_u32_to_f32(rw9));
    }

    float f_rw8 = t55_u32_to_f32(rw8);
    float f_rw9 = t55_u32_to_f32(rw9);
    // Preserve exact left-to-right IEEE-754 multiplication order: ((s0 * s1) * f_rw8) * f_rw9
    float s01   = s0 * s1;
    float s012  = s01 * f_rw8;
    float s3    = s012 * f_rw9;

    uint32_t flg18 = t55_ld32(m, u21 + 0x18u);
    bool     ne1   = (s3 != 1.0f);
    uint32_t w10   = ne1 ? (flg18 | 0x80000u) : (flg18 & 0xfff7ffffu);
    t55_st32(m, u21 + 0x18u, w10);

    uint32_t cond = (ne1 ? 1u : 0u) | ((((w10 & 4u) | (w20 & 7u)) != 0u) ? 1u : 0u);

    uint32_t w8_final;
    float    s1_out;
    float    s0_out;

    if (((w10 & 2u) != 0u) && (cond != 0u)) {
        // 0x02b454ec..0x02b455c0: Dynamic-resolution scaling path
        const float c16k = 16384.0f; // 0x039d5ebc = 0x46800000
        float sw_raw = s8 * f_rw8;
        float sh_raw = s9 * f_rw9;
        float sw_min = t55_fmin_f32(sw_raw, c16k);
        float sh_min = t55_fmin_f32(sh_raw, c16k);
        float sw_c   = (sw_raw < 1.0f) ? 1.0f : sw_min;
        float sh_c   = (sh_raw < 1.0f) ? 1.0f : sh_min;

        int32_t iw = t55_fcvtzs_s32(sw_c);
        int32_t ih = t55_fcvtzs_s32(sh_c);
        // Exact ARM64 `fcmp + cset ne; fcmp #0.0 + cset lt` (LT is N!=V -> true for <0 or NaN!)
        if ((sw_c != (float)iw) && !(sw_c >= 0.0f)) {
            iw = (int32_t)((uint32_t)iw - 1u);
        }
        if ((sh_c != (float)ih) && !(sh_c >= 0.0f)) {
            ih = (int32_t)((uint32_t)ih - 1u);
        }
        float fw = (float)iw;
        float fh = (float)ih;

        t55_stf32(m, u25 + 0x318u, s8 / fw);
        t55_stf32(m, u25 + 0x31cu, s9 / fh);
        s8 = fw;
        s9 = fh;

        uint32_t g_zero2 = t55_ldp32(m, 0x042d1748u);
        uint32_t z0      = t55_ld32(m, g_zero2);
        uint32_t z1      = t55_ld32(m, g_zero2 + 4u);

        s1_out = t55_ldf32(m, u19 + 0x10u) - t55_ldf32(m, u19 + 0x08u);
        s0_out = t55_ldf32(m, u19 + 0x14u) - t55_ldf32(m, u19 + 0x0cu);

        t55_st32(m, u25 + 0xb20u, z0);
        t55_stf32(m, u25 + 0x338u, fw);
        t55_stf32(m, u25 + 0x33cu, fh);
        t55_st32(m, u25 + 0xb24u, z1);
        t55_st32(m, u25 + 0x334u, z1);
        t55_st32(m, u25 + 0x330u, z0);
        t55_stf32(m, u25 + 0xb28u, s1_out);
        t55_stf32(m, u25 + 0xb2cu, s0_out);
        t55_stf32(m, u25 + 0x328u, s1_out);
        t55_stf32(m, u25 + 0x32cu, s0_out);

        w8_final = t55_ld32(m, u25) | 2u;
    } else {
        // 0x02b455c4..0x02b45738: Copy-target path
        t55_st32(m, u25 + 0xb20u, t55_ld32(m, u25 + 0x18u));
        t55_st64(m, u25 + 0xb24u, t55_ld64(m, u25 + 0x1cu));
        t55_st32(m, u25 + 0xb2cu, t55_ld32(m, u25 + 0x24u));
        t55_st64(m, u25 + 0xb30u, t55_ld64(m, u25 + 0x28u));
        t55_st32(m, u25 + 0xb38u, t55_ld32(m, u25 + 0x30u));

        uint64_t src_rt = t55_ld64(m, u25 + 0x58u);
        uint32_t u_src  = (uint32_t)src_rt;

        t55_st32(m, u25 + 0x390u, t55_ld32(m, u_src + 0x08u));
        t55_st32(m, u25 + 0x394u, t55_ld32(m, u_src + 0x0cu));
        t55_st64(m, u25 + 0x398u, t55_ld64(m, u_src + 0x10u));
        t55_st64(m, u25 + 0x3a0u, t55_ld64(m, u_src + 0x18u));
        t55_st32(m, u25 + 0x3a8u, t55_ld32(m, u_src + 0x20u));
        t55_st32(m, u25 + 0x3acu, t55_ld32(m, u_src + 0x24u));
        t55_st64(m, u25 + 0x3b0u, t55_ld64(m, u_src + 0x28u));
        t55_st64(m, u25 + 0x3b8u, t55_ld64(m, u_src + 0x30u));
        t55_st64(m, u25 + 0x3c0u, t55_ld64(m, u_src + 0x38u));
        t55_st64(m, u25 + 0x3c8u, t55_ld64(m, u_src + 0x40u));
        t55_st64(m, u25 + 0x3d0u, t55_ld64(m, u_src + 0x48u));
        t55_st64(m, u25 + 0x3d7u, t55_ld64(m, u_src + 0x4fu));

        c->x[0] = x25 + 0x3e0ull;
        t55_call(c, 0x029cc190ull, 0x02b45668ull);

        c->x[0] = x25 + 0x3e0ull;
        c->x[1] = src_rt + 0x58ull;
        t55_call(c, 0x029cc200ull, 0x02b45674ull);

        t55_st64(m, u25 + 0x420u, t55_ld64(m, u_src + 0x98u));
        t55_st32(m, u25 + 0x428u, t55_ld32(m, u_src + 0xa0u));
        t55_atomic_store_32(c, x25 + 0x458ull, 0x7fffffffu);

        uint16_t w3_h = t55_ld16(m, u_src + 0xd4u);
        uint8_t  w2_b = t55_ld8(m, u_src + 0xd6u);
        t55_st16(m, u25 + 0x45cu, w3_h);
        t55_st8(m, u25 + 0x45eu, w2_b);
        t55_st8(m, u25 + 0x45fu, t55_ld8(m, u_src + 0xd7u));

        t55_st64(m, u25 + 0x430u, t55_ld64(m, u_src + 0xa8u));
        t55_st64(m, u25 + 0x438u, t55_ld64(m, u_src + 0xb0u));
        t55_st64(m, u25 + 0x440u, t55_ld64(m, u_src + 0xb8u));
        t55_st64(m, u25 + 0x448u, t55_ld64(m, u_src + 0xc0u));
        t55_st64(m, u25 + 0x450u, t55_ld64(m, u_src + 0xc8u));
        t55_st64(m, u25 + 0x460u, t55_ld64(m, u_src + 0xd8u));
        t55_st32(m, u25 + 0x468u, t55_ld32(m, u_src + 0xe0u));
        t55_st32(m, u25 + 0x46cu, t55_ld32(m, u_src + 0xe4u));
        t55_st64(m, u25 + 0x470u, t55_ld64(m, u_src + 0xe8u));
        t55_st64(m, u25 + 0x478u, t55_ld64(m, u_src + 0xf0u));

        t55_st32(m, u25 + 0x330u, t55_ld32(m, u25 + 0x48u));
        t55_st32(m, u25 + 0x334u, t55_ld32(m, u25 + 0x4cu));
        t55_st32(m, u25 + 0x338u, t55_ld32(m, u25 + 0x50u));
        t55_st32(m, u25 + 0x33cu, t55_ld32(m, u25 + 0x54u));
        t55_st32(m, u25 + 0x328u, t55_ld32(m, u25 + 0x40u));
        t55_st32(m, u25 + 0x32cu, t55_ld32(m, u25 + 0x44u));

        c->x[0] = x25 + 0x388ull;
        c->x[1] = t55_ld64(m, u25 + 0x58u) + 8ull;
        c->x[2] = (uint64_t)w2_b;
        c->x[3] = (uint64_t)w3_h;
        t55_call_hle(c, hle_game_01667160, 0x01667160ull, 0x02b4572cull);

        w8_final = t55_ld32(m, u25) & 0xfffffffdu;
        s1_out   = t55_ldf32(m, u25 + 0xb28u);
        s0_out   = t55_ldf32(m, u25 + 0xb2cu);
    }

    // 0x02b4573c..0x02b45854: store flag & populate 4 half/quarter-res viewports via 0x029a9910
    t55_st32(m, u25, w8_final);

    uint32_t g_zero2 = t55_ldp32(m, 0x042d1748u);
    float    s11     = s8 * 0.5f;
    float    s12     = s9 * 0.5f;
    float    s8_q    = s8 * 0.25f;
    float    s9_q    = s9 * 0.25f;

    // 1/2x viewport #1: [x25+0x1338] from [x25+0xb40]
    {
        uint32_t z0 = t55_ld32(m, g_zero2);
        uint32_t z1 = t55_ld32(m, g_zero2 + 4u);
        t55_stf32(m, u25 + 0xb48u, s1_out * 0.5f);
        t55_stf32(m, u25 + 0xb4cu, s0_out * 0.5f);
        t55_st32(m, u25 + 0xb50u, z0);
        t55_st32(m, u25 + 0xb54u, z1);
        t55_stf32(m, u25 + 0xb58u, s11);
        t55_stf32(m, u25 + 0xb5cu, s12);
#ifndef GAME_HOT_HLE_STANDALONE
        t55_inline_029a9910(m, u25 + 0x1338u, u25 + 0xb40u);
#else
        c->x[0] = x25 + 0x1338ull;
        c->x[1] = x25 + 0xb40ull;
        t55_call(c, 0x029a9910ull, 0x02b45788ull);
#endif
    }

    // 1/4x viewport #2: [x25+0x1b58] from [x25+0x1360]
    {
        float    r0 = t55_ldf32(m, u25 + 0xb28u);
        float    r1 = t55_ldf32(m, u25 + 0xb2cu);
        uint32_t z0 = t55_ld32(m, g_zero2);
        uint32_t z1 = t55_ld32(m, g_zero2 + 4u);
        t55_stf32(m, u25 + 0x1368u, r0 * 0.25f);
        t55_stf32(m, u25 + 0x136cu, r1 * 0.25f);
        t55_st32(m, u25 + 0x1370u, z0);
        t55_st32(m, u25 + 0x1374u, z1);
        t55_stf32(m, u25 + 0x1378u, s8_q);
        t55_stf32(m, u25 + 0x137cu, s9_q);
#ifndef GAME_HOT_HLE_STANDALONE
        t55_inline_029a9910(m, u25 + 0x1b58u, u25 + 0x1360u);
#else
        c->x[0] = x25 + 0x1b58ull;
        c->x[1] = x25 + 0x1360ull;
        t55_call(c, 0x029a9910ull, 0x02b457d4ull);
#endif
    }

    // 1/2x viewport #3: [x25+0x1dc8] from [x25+0x1b80]
    {
        float    r0 = t55_ldf32(m, u25 + 0xb28u);
        float    r1 = t55_ldf32(m, u25 + 0xb2cu);
        uint32_t z0 = t55_ld32(m, g_zero2);
        uint32_t z1 = t55_ld32(m, g_zero2 + 4u);
        t55_stf32(m, u25 + 0x1b88u, r0 * 0.5f);
        t55_stf32(m, u25 + 0x1b8cu, r1 * 0.5f);
        t55_st32(m, u25 + 0x1b90u, z0);
        t55_st32(m, u25 + 0x1b94u, z1);
        t55_stf32(m, u25 + 0x1b98u, s11);
        t55_stf32(m, u25 + 0x1b9cu, s12);
#ifndef GAME_HOT_HLE_STANDALONE
        t55_inline_029a9910(m, u25 + 0x1dc8u, u25 + 0x1b80u);
#else
        c->x[0] = x25 + 0x1dc8ull;
        c->x[1] = x25 + 0x1b80ull;
        t55_call(c, 0x029a9910ull, 0x02b45814ull);
#endif
    }

    // 1/4x viewport #4: [x25+0x2038] from [x25+0x1df0]
    {
        float    r0 = t55_ldf32(m, u25 + 0xb28u);
        float    r1 = t55_ldf32(m, u25 + 0xb2cu);
        uint32_t z0 = t55_ld32(m, g_zero2);
        uint32_t z1 = t55_ld32(m, g_zero2 + 4u);
        t55_stf32(m, u25 + 0x1df8u, r0 * 0.25f);
        t55_stf32(m, u25 + 0x1dfcu, r1 * 0.25f);
        t55_st32(m, u25 + 0x1e00u, z0);
        t55_st32(m, u25 + 0x1e04u, z1);
        t55_stf32(m, u25 + 0x1e08u, s8_q);
        t55_stf32(m, u25 + 0x1e0cu, s9_q);
#ifndef GAME_HOT_HLE_STANDALONE
        t55_inline_029a9910(m, u25 + 0x2038u, u25 + 0x1df0u);
#else
        c->x[0] = x25 + 0x2038ull;
        c->x[1] = x25 + 0x1df0ull;
        t55_call(c, 0x029a9910ull, 0x02b45854ull);
#endif
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 7: Wave Q17 (Eng 4) Winter FgActor / SnowCrystal / SnowBall HLEs (29 PCs)
// ============================================================================

// Shared exact 20-insn 0x014ac570 grid dirty-bit setter (gx=[x1+8], gy=[x1+0xc], val=w2&1)
ACNH_ALWAYS_INLINE void t55_inline_014ac570(uint8_t *m, uint32_t bitset_va,
                                            uint32_t gx, uint32_t gy, uint32_t val) {
    uint32_t idx = gy * 0x120u + gx;
    if ((idx >> 13) > 8u || gx > 0x11fu || gy > 0xffu || idx == 0xffffffffu) {
        return;
    }
    uint32_t mask = 1u << (idx & 31u);
    uint32_t off  = (idx >> 5) << 2;
    uint32_t cur  = t55_ld32(m, bitset_va + off);
    uint32_t nxt  = ((val & 1u) != 0u) ? (cur | mask) : (cur & ~mask);
    t55_st32(m, bitset_va + off, nxt);
}

// 42. 0x01492bc0 (17i, main_p1): FgActor::markGridDirty
// Locks CriticalSection *(0x042e22e0), inlines 20i 0x014ac570 on *(0x042e22e8), tail-unlocks.
ACNH_HOT void hle_game_01492bc0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t u19  = (uint32_t)c->x[0];
    uint64_t x20  = t55_ld64(m, 0x042e22e0u);

    c->x[0] = x20;
    t55_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x01492be0ull);

    uint32_t bitset_va = t55_ldp32(m, 0x042e22e8u);
    uint32_t gx = t55_ld32(m, u19 + 8u);
    uint32_t gy = t55_ld32(m, u19 + 0xcu);
    t55_inline_014ac570(m, bitset_va, gx, gy, 1u);

    c->x[0] = x20;
    t55_tailcall_hle(c, hle_sead_cs_unlock, 0x029a25c0ull);
}

// 41. 0x0148f700 (13i, main_p1): FgActor::calcP3
// Inlines 10i 0x014c0cb0+0x0152b340, direct-calls 0x01492bc0, skips 1i `ret` 0x0152b3e0.
ACNH_HOT void hle_game_0148f700(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t packed   = t55_ld32(m, (uint32_t)c->x[0] + 0x174u);
    uint32_t gx       = packed & 0xfffu;
    uint32_t gy       = (packed >> 12) & 0xfffu;
    uint64_t x20      = t55_ld64(m, 0x042e22e0u);
    uint64_t saved_lr = c->x[30];

    c->x[0] = x20;
    t55_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x01492be0ull);

    uint32_t bitset_va = t55_ldp32(m, 0x042e22e8u);
    t55_inline_014ac570(m, bitset_va, gx, gy, 1u);

    c->x[0]  = x20;
    c->x[30] = 0x0148f720ull;
    t55_tailcall_hle(c, hle_sead_cs_unlock, 0x029a25c0ull);
    c->x[30] = saved_lr;
}

// 43. 0x018be3c0 (1i, main_p2): SnowCrystal::calcP2 thunk -> tail 0x01885a70
ACNH_HOT void hle_game_018be3c0(Cpu *c) {
    t55_tailcall_hle(c, hle_game_01885a70, 0x01885a70ull);
}

// 44. 0x018be3d0 (1i, main_p2): SnowCrystal::calcP3 thunk -> tail 0x01885b50
ACNH_HOT void hle_game_018be3d0(Cpu *c) {
    t55_tailcall_hle(c, hle_game_01885b50, 0x01885b50ull);
}

// 46. 0x01197f70 (5i, main_p0): InsectComp::calcAngleToTarget -> tail 0x0101c780
ACNH_HOT void hle_game_01197f70(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x9 = t55_ld64(m, (uint32_t)x0 + 0x300u) + 0x278ull;
    c->x[1] = x0 + 0x328ull;
    c->x[0] = x9;
    t55_tailcall_hle(c, hle_game_0101c780, 0x0101c780ull);
}

// 47. 0x019f4240 (20i, main_p2): SnowCrystal::checkGridFlag20
ACNH_HOT void hle_game_019f4240(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x30ull;
    uint64_t pos_va   = c->x[0];
    c->sp = frame;

    t55_st64(m, (uint32_t)frame + 0x18u, 0x20ull);
    c->x[0] = frame;
    c->x[1] = pos_va;
    t55_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x019f4264ull);

    c->x[0] = frame;
    c->x[1] = frame + 0x18ull;
    t55_call(c, 0x0118b2f0ull, 0x019f4270ull);
    uint32_t w19 = (uint32_t)c->x[0];

    // 0x019f4278: bl 0x0152b3e0 is a verified 1-insn `ret` no-op (skipped).
    c->x[0] = (uint64_t)(w19 & 1u);
    c->sp   = saved_sp;
}

// 48. 0x019f4060 (28i, main_p2): SnowCrystal::calcTurnSpeed
ACNH_HOT void hle_game_019f4060(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x30ull;
    uint32_t f32      = (uint32_t)frame;
    float    s9       = t55_v_getf32(&c->v[0]);
    float    s8       = t55_v_getf32(&c->v[1]);
    uint32_t w1       = t55_ld32(m, (uint32_t)c->x[0]);
    uint32_t w2       = t55_ld32(m, (uint32_t)c->x[1]);
    c->sp = frame;

    t55_st32(m, f32 + 8u, 0u);
    c->x[0] = frame + 8ull;
    c->x[1] = (uint64_t)w1;
    c->x[2] = (uint64_t)w2;
    t55_call_hle(c, hle_game_0101c640, 0x0101c640ull, 0x019f4090ull);

    float s0 = (float)t55_ld32(m, f32 + 8u);
    s0 = (s0 * t55_ldf32(m, 0x039d63ccu)) / t55_ldf32(m, 0x039d5b98u);
    float s1 = s9 - s8;
    s0 = s0 * s0;
    float res = (s1 * s0) + s8;
    t55_v_setf32(&c->v[0], res);
    c->sp = saved_sp;
}

// 51. 0x02eff3d0 (29i, main_p7): sead::Math::dampFloat (exact IEEE f32)
ACNH_HOT void hle_game_02eff3d0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t u0  = (uint32_t)c->x[0];
    float    s0  = t55_v_getf32(&c->v[0]);
    float    s1  = t55_v_getf32(&c->v[1]);
    float    s2  = t55_v_getf32(&c->v[2]);
    float    s3  = t55_v_getf32(&c->v[3]);
    float    s4  = t55_ldf32(m, u0);

    if (s4 == s0) {
        c->x[0] = 1ull;
        return;
    }
    float s5 = s0 - s4;
    // fneg s6, s5; fcmp s5, #0.0; fcsel s6, s6, s5, lt (LT = N!=V, true for s5 < 0 OR NaN)
    float s6 = (s5 < 0.0f || isnan(s5)) ? (-s5) : s5;
    if (s6 <= s3) {
        t55_stf32(m, u0, s0);
        c->x[0] = 1ull;
        return;
    }
    float s7 = -s3;
    bool  gt = (s5 > 0.0f);
    float st = s5 * s1;
    float ns2 = -s2;
    float hi = gt ? s2 : s7;
    float lo = gt ? s3 : ns2;
    float c1 = (st > hi) ? hi : st;
    float d  = (st < lo) ? lo : c1;
    float nxt = s4 + d;
    t55_stf32(m, u0, nxt);
    c->x[0] = (nxt == s0) ? 1ull : 0ull;
}

// 50. 0x019f3fd0 (33i, main_p2): SnowCrystal::dampFloatInit -> tail 0x02eff3d0
ACNH_HOT void hle_game_019f3fd0(Cpu *c) {
    uint8_t *m = c->mem;
    if (__builtin_expect((__atomic_load_n(m + 0x044e1a48u, __ATOMIC_RELAXED) & 1u) == 0u, 0) &&
        (t55_ldarb(m, 0x044e1a48u) & 1u) == 0u) {
        uint64_t saved_sp = c->sp;
        uint64_t saved_x0 = c->x[0];
        float    s0 = t55_v_getf32(&c->v[0]);
        float    s1 = t55_v_getf32(&c->v[1]);
        float    s2 = t55_v_getf32(&c->v[2]);
        c->sp = saved_sp - 0x30ull;

        c->x[0] = 0x044e1a48ull;
        t55_call(c, 0x0320e3e0ull, 0x019f401cull);
        if ((uint32_t)c->x[0] != 0u) {
            t55_st32(m, 0x044e1a10u, 0x3c800000u);
            c->x[0] = 0x044e1a48ull;
            t55_call(c, 0x0320e3f0ull, 0x019f4044ull);
        }

        c->sp   = saved_sp;
        c->x[0] = saved_x0;
        t55_v_setf32(&c->v[0], s0);
        t55_v_setf32(&c->v[1], s1);
        t55_v_setf32(&c->v[2], s2);
    }
    t55_v_setf32(&c->v[3], t55_ldf32(m, 0x044e1a10u));
    t55_tailcall_hle(c, hle_game_02eff3d0, 0x02eff3d0ull);
}

// 49. 0x019efd50 (44i, main_p2): SnowCrystal::calcOscOffset
ACNH_HOT void hle_game_019efd50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    uint32_t w1  = (uint32_t)c->x[1];
    float    s2  = t55_ldf32(m, u19 + 4u);

    if (s2 == 0.0f) {
        t55_v_setf32(&c->v[0], 0.0f);
        return;
    }

    float s0_in = ((w1 & 1u) != 0u) ? 0.0f : t55_ldf32(m, u19 + 0xcu);
    float s1_in = t55_ldf32(m, 0x039d64c8u);
    c->x[0] = x19 + 8ull;
    t55_v_setf32(&c->v[0], s0_in);
    t55_v_setf32(&c->v[1], s1_in);
    t55_v_setf32(&c->v[2], s2);
    t55_call_hle(c, hle_game_019f3fd0, 0x019f3fd0ull,
                 ((w1 & 1u) != 0u) ? 0x019efd90ull : 0x019efdacull);

    if (((uint32_t)c->x[0] & 1u) != 0u) {
        float s8 = t55_ldf32(m, u19);
        float s9 = s8 + s8;
        c->x[0] = (uint64_t)t55_ld32(m, t55_ldp32(m, 0x042d2b68u));
        t55_call(c, 0x0320e5c0ull, 0x019efdc4ull);
        t55_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x019efdccull);
        uint32_t fbits = 0x3f800000u | ((uint32_t)c->x[0] >> 9);
        float    r     = t55_u32_to_f32(fbits) + (-1.0f);
        float    nv    = (s9 * r) - s8;
        t55_stf32(m, u19 + 0xcu, nv);
    }
    t55_v_setf32(&c->v[0], t55_ldf32(m, u19 + 8u));
}

// 53. 0x019f40d0 (29i, main_p2): SnowCrystal::getGroundHeight
ACNH_HOT void hle_game_019f40d0(Cpu *c) {
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x60ull;
    uint64_t x19      = c->x[0];
    c->sp = frame;

    c->x[0] = x19;
    c->x[1] = 1ull;
    t55_call(c, 0x017263f0ull, 0x019f40f0ull);
    float s8 = t55_v_getf32(&c->v[0]);

    c->x[0] = frame + 8ull;
    c->x[1] = x19;
    t55_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x019f4100ull);

    c->x[0] = frame + 0x18ull;
    t55_call_hle(c, hle_game_01a13760, 0x01a13760ull, 0x019f4108ull);

    c->x[0] = frame + 0x18ull;
    c->x[1] = frame + 8ull;
    t55_call(c, 0x019f1e20ull, 0x019f4114ull);
    float s9 = t55_v_getf32(&c->v[0]);

    c->x[0] = frame + 0x18ull;
    t55_call_hle(c, hle_game_01a13820, 0x01a13820ull, 0x019f4120ull);

    // 0x019f4128: bl 0x0152b3e0 is a verified 1-insn `ret` no-op (skipped).
    t55_v_setf32(&c->v[0], s8 + s9);
    c->sp = saved_sp;
}

// 52. 0x01886d40 (37i, main_p2): InsectMoveBase::approachHeight
ACNH_HOT void hle_game_01886d40(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    float    s9  = t55_v_getf32(&c->v[0]);
    float    s8  = t55_v_getf32(&c->v[1]);

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x01886d60ull);
    t55_call_hle(c, hle_game_019f40d0, 0x019f40d0ull, 0x01886d64ull);

    float s0 = t55_v_getf32(&c->v[0]) + s9;
    float s1 = t55_ldf32(m, u19 + 0x338u);
    if (s1 < s0) {
        float    s2 = s1 + s8;
        uint32_t w8 = (s2 >= s0) ? 1u : 0u;
        uint32_t w9 = (s2 < s1)  ? 1u : 0u;
        uint32_t w0 = w8 | w9;
        t55_stf32(m, u19 + 0x338u, (w0 != 0u) ? s0 : s2);
        c->x[0] = (uint64_t)w0;
    } else if (s1 > s0) {
        float    s2 = s1 - s8;
        uint32_t w8 = (s2 <= s0) ? 1u : 0u;
        uint32_t w9 = (s1 < s2)  ? 1u : 0u;
        uint32_t w0 = w8 | w9;
        t55_stf32(m, u19 + 0x338u, (w0 != 0u) ? s0 : s2);
        c->x[0] = (uint64_t)w0;
    } else {
        // s1 == s0 OR NaN (b.le taken -> returns 1 without storing)
        c->x[0] = 1ull;
    }
}

// 54. 0x019f1a20 (2i, main_p2): SnowCrystal::getConst10
ACNH_HOT void hle_game_019f1a20(Cpu *c) {
    t55_v_setf32(&c->v[0], 10.0f);
}

// 55. 0x019f4230 (2i, main_p2): SnowCrystal::getWaterHeightThunk
ACNH_HOT void hle_game_019f4230(Cpu *c) {
    c->x[1] = 1ull;
    t55_tailcall(c, 0x017263f0ull);
}

// 56. 0x018a49c0 (30i, main_p2): InsectMoveBase::scaleSpeedByDist
ACNH_HOT void hle_game_018a49c0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       u0  = (uint32_t)c->x[0];
    float          s8  = t55_v_getf32(&c->v[0]);
    float          s1  = t55_v_getf32(&c->v[1]);
    uint32_t       u8  = t55_ldp32(m, u0 + 0x300u);

    float s0   = s1 * s1;
    float dx   = t55_ldf32(m, u8 + 0x278u) - t55_ldf32(m, u0 + 0x328u);
    float dz   = t55_ldf32(m, u8 + 0x280u) - t55_ldf32(m, u0 + 0x330u);
    float dsq  = (dx * dx) + (dz * dz);
    if (dsq > s0) {
        float ratio = dsq / s0;
        float sq    = t55_fsqrt_checked(c, ratio, 0x018a4a1cull);
        s8 = t55_fmin_f32(sq * s8, 3.0f);
    }
    t55_v_setf32(&c->v[0], s8);
}

// 59. 0x01197d40 (11i, main_p0): InsectComp::calcDistSqXZ
ACNH_HOT void hle_game_01197d40(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       u0 = (uint32_t)c->x[0];
    uint32_t       u8 = t55_ldp32(m, u0 + 0x300u);
    float          dx = t55_ldf32(m, u8 + 0x278u) - t55_ldf32(m, u0 + 0x328u);
    float          dz = t55_ldf32(m, u8 + 0x280u) - t55_ldf32(m, u0 + 0x330u);
    t55_v_setf32(&c->v[0], (dx * dx) + (dz * dz));
}

// 58. 0x018d92a0 (11i, main_p2): InsectMoveBase::isWithinGoalDist
ACNH_HOT void hle_game_018d92a0(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint32_t       u19 = (uint32_t)c->x[0];
    t55_call_hle(c, hle_game_01197d40, 0x01197d40ull, 0x018d92b4ull);
    float s0 = t55_v_getf32(&c->v[0]);
    float s1 = t55_ldf32(m, u19 + 0x3acu);
    c->x[0] = (s0 <= s1) ? 1ull : 0ull;
}

// 57. 0x018bdd80 (69i, main_p2): SnowCrystal::updateAltitude
ACNH_HOT void hle_game_018bdd80(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;

    c->x[0] = x19 + 0x328ull;
    t55_call_hle(c, hle_game_019f4230, 0x019f4230ull, 0x018bdd9cull);
    float s8 = t55_v_getf32(&c->v[0]);
    float s0 = t55_ldf32(m, u19 + 0x338u);

    if (s8 > s0) {
        uint64_t p498 = t55_ld64(m, u19 + 0x498u);
        uint64_t pa   = t55_call_param_ptr(c, p498 + 0x248ull, 0x018bddc0ull);
        s8 = s8 + t55_ldf32(m, (uint32_t)pa);
        uint64_t p498b = t55_ld64(m, u19 + 0x498u);
        uint64_t pb    = t55_call_param_ptr(c, p498b + 0x1e8ull, 0x018bdddcull);

        float cur  = t55_ldf32(m, u19 + 0x338u);
        float step = t55_ldf32(m, (uint32_t)pb);
        if (cur < s8) {
            float nxt = step + cur;
            if ((nxt < s8) && !(nxt < cur)) {
                t55_stf32(m, u19 + 0x338u, nxt);
            } else {
                t55_stf32(m, u19 + 0x338u, s8);
            }
        } else if (cur > s8) {
            float nxt = cur - step;
            bool  hi  = (nxt > s8) || isnan(nxt) || isnan(s8);
            if (hi && !(cur < nxt)) {
                t55_stf32(m, u19 + 0x338u, nxt);
            } else {
                t55_stf32(m, u19 + 0x338u, s8);
            }
        }
        return;
    }

    uint64_t p498  = t55_ld64(m, u19 + 0x498u);
    uint64_t pa    = t55_call_param_ptr(c, p498 + 0x248ull, 0x018bde24ull);
    float    h_off = t55_ldf32(m, (uint32_t)pa);
    uint64_t p498b = t55_ld64(m, u19 + 0x498u);
    uint64_t pb    = t55_call_param_ptr(c, p498b + 0x1e8ull, 0x018bde3cull);
    float    h_spd = t55_ldf32(m, (uint32_t)pb);

    c->x[0] = x19;
    t55_v_setf32(&c->v[0], h_off);
    t55_v_setf32(&c->v[1], h_spd);
    t55_tailcall_hle(c, hle_game_01886d40, 0x01886d40ull);
}

// 45. 0x018bd6f0 (170i, main_p2): SnowCrystal::stateCalc
ACNH_HOT void hle_game_018bd6f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x40ull;
    uint32_t f32      = (uint32_t)frame;
    uint64_t x19      = c->x[0];
    uint32_t u19      = (uint32_t)x19;
    c->sp = frame;

    uint32_t w21 = 0x05000000u;
    c->x[0] = x19;
    t55_call_hle(c, hle_game_01885de0, 0x01885de0ull, 0x018bd710ull);
    uint32_t w20 = (uint32_t)c->x[0];

    c->x[8] = frame + 8ull;
    c->x[0] = x19;
    t55_call_hle(c, hle_game_01197f70, 0x01197f70ull, 0x018bd720ull);

    uint64_t p498 = t55_ld64(m, u19 + 0x498u);
    uint64_t p2a8 = t55_call_param_ptr(c, p498 + 0x2a8ull, 0x018bd734ull);
    float    s0   = t55_ldf32(m, (uint32_t)p2a8) * t55_ldf32(m, 0x039d6388u);
    uint32_t w22  = (uint32_t)(uint64_t)t55_fcvtzs_s64(s0);

    if (t55_ld8(m, u19 + 0x471u) == 0u) {
        c->x[0] = x19;
        t55_call_hle(c, hle_game_01197d10, 0x01197d10ull, 0x018bd758ull);
        t55_call_hle(c, hle_game_019f4240, 0x019f4240ull, 0x018bd75cull);
        uint32_t w8_g = t55_ld32(m, t55_ldp32(m, 0x042d73f0u));
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            w21 = w8_g;
        }
    }

    uint32_t w8_u = t55_fcvtzu_u32((float)w22);
    uint32_t ang_target = t55_ld32(m, f32 + 8u);
    c->x[0] = x19 + 0x320ull;
    c->x[1] = (uint64_t)ang_target;
    c->x[2] = (uint64_t)(w21 + w8_u);
    t55_call_hle(c, hle_game_0101caa0, 0x0101caa0ull, 0x018bd78cull);
    uint32_t w22_done = (uint32_t)c->x[0];
    t55_st8(m, u19 + 0x470u, (uint8_t)((~w22_done) & 1u));

    uint64_t p498b = t55_ld64(m, u19 + 0x498u);
    uint64_t p158  = t55_call_param_ptr(c, p498b + 0x158ull, 0x018bd7b0ull);
    float    s8    = t55_ldf32(m, (uint32_t)p158);
    if ((w22_done & 1u) == 0u) {
        c->x[0] = x19 + 0x320ull;
        c->x[1] = frame + 8ull;
        t55_v_setf32(&c->v[0], 0.0f);
        t55_v_setf32(&c->v[1], s8);
        t55_call_hle(c, hle_game_019f4060, 0x019f4060ull, 0x018bd7ccull);
        s8 = t55_v_getf32(&c->v[0]);
    }

    float cur_spd = t55_ldf32(m, u19 + 0x308u);
    if (!(cur_spd == s8)) {
        uint64_t p498c = t55_ld64(m, u19 + 0x498u);
        uint64_t p218  = t55_call_param_ptr(c, p498c + 0x218ull, 0x018bd7f0ull);
        float    c0    = t55_ldf32(m, u19 + 0x308u);
        float    step  = t55_ldf32(m, (uint32_t)p218);
        if (c0 < s8) {
            float nxt = step + c0;
            if ((nxt < s8) && !(nxt < c0)) {
                t55_stf32(m, u19 + 0x308u, nxt);
            } else {
                t55_stf32(m, u19 + 0x308u, s8);
            }
        } else if (c0 > s8) {
            float nxt = c0 - step;
            bool  hi  = (nxt > s8) || isnan(nxt) || isnan(s8);
            if (hi && !(c0 < nxt)) {
                t55_stf32(m, u19 + 0x308u, nxt);
            } else {
                t55_stf32(m, u19 + 0x308u, s8);
            }
        }
    }

    if ((w20 & 1u) != 0u) {
        c->x[0] = x19 + 0x4a0ull;
        c->x[1] = 0ull;
        t55_call_hle(c, hle_game_019efd50, 0x019efd50ull, 0x018bd844ull);
        t55_stf32(m, u19 + 0x344u, t55_v_getf32(&c->v[0]));

        uint64_t p498d = t55_ld64(m, u19 + 0x498u);
        uint64_t p248  = t55_call_param_ptr(c, p498d + 0x248ull, 0x018bd85cull);
        float    h_off = t55_ldf32(m, (uint32_t)p248);
        uint64_t p498e = t55_ld64(m, u19 + 0x498u);
        uint64_t p1e8  = t55_call_param_ptr(c, p498e + 0x1e8ull, 0x018bd874ull);
        float    h_spd = t55_ldf32(m, (uint32_t)p1e8);

        c->x[0] = x19;
        t55_v_setf32(&c->v[0], h_off);
        t55_v_setf32(&c->v[1], h_spd);
        t55_call_hle(c, hle_game_01886d40, 0x01886d40ull, 0x018bd884ull);

        c->x[0] = x19;
        t55_call_hle(c, hle_game_01886ee0, 0x01886ee0ull, 0x018bd88cull);
        if (((uint32_t)c->x[0] & 1u) != 0u) {
            c->x[0] = x19 + 0x278ull;
            c->x[1] = 0ull;
            t55_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x018bd89cull);
            c->sp = saved_sp;
            return;
        }

        uint8_t  b4c4 = t55_ld8(m, u19 + 0x4c4u);
        uint32_t vt4b = t55_ldp32(m, u19 + 0x4b0u);
        uint64_t vfn  = t55_ld64(m, vt4b + ((b4c4 != 0u) ? 8u : 0u));
        c->x[0] = x19 + 0x4b0ull;
        t55_call(c, vfn, 0x018bd918ull);
        t55_st32(m, u19 + 0x4b8u, (uint32_t)c->x[0]);

        c->x[0] = x19;
        t55_call_hle(c, hle_game_018d92a0, 0x018d92a0ull, 0x018bd924ull);
        if (((uint32_t)c->x[0] & 1u) == 0u &&
            t55_ld32(m, u19 + 0x4b8u) != t55_ld32(m, u19 + 0x4c0u)) {
            c->sp = saved_sp;
            return;
        }

        t55_st64(m, u19 + 0x4d8u, x19);
        t55_st64(m, u19 + 0x4e0u, t55_ld64(m, 0x042ebd20u));
        uint32_t st3e4 = t55_ld32(m, u19 + 0x3e4u);
        t55_st64(m, u19 + 0x4e8u, 0ull);
        if (st3e4 == 0u) {
            t55_st32(m, u19 + 0x3e4u, 1u);
        } else if ((st3e4 | 1u) == 3u) {
            t55_st32(m, u19 + 0x4b8u, t55_ld32(m, u19 + 0x4bcu));
            if (st3e4 == 3u) {
                c->x[0] = x19 + 0x278ull;
                c->x[1] = 1ull;
                t55_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x018bd89cull);
            } else {
                c->x[0] = x19;
                t55_call_hle(c, hle_game_018d8c70, 0x018d8c70ull, 0x018bd980ull);
                c->x[1] = (uint64_t)(uint32_t)c->x[0];
                c->x[0] = x19;
                t55_call_hle(c, hle_game_018857a0, 0x018857a0ull, 0x018bd98cull);
                t55_st32(m, u19 + 0x3e4u, 0u);
            }
        }
        c->sp = saved_sp;
        return;
    }

    if (t55_ld8(m, u19 + 0x470u) == 0u) {
        t55_call_hle(c, hle_game_019f1a20, 0x019f1a20ull, 0x018bd8ccull);
        float s1_sc = t55_v_getf32(&c->v[0]) * 4.0f;
        c->x[0] = x19;
        t55_v_setf32(&c->v[0], s8);
        t55_v_setf32(&c->v[1], s1_sc);
        t55_call_hle(c, hle_game_018a49c0, 0x018a49c0ull, 0x018bd8e0ull);
        t55_stf32(m, u19 + 0x308u, t55_v_getf32(&c->v[0]));
    }

    c->x[0] = x19 + 0x4a0ull;
    c->x[1] = 0ull;
    t55_call_hle(c, hle_game_019efd50, 0x019efd50ull, 0x018bd8f0ull);
    t55_stf32(m, u19 + 0x344u, t55_v_getf32(&c->v[0]));

    c->x[0] = x19;
    t55_call_hle(c, hle_game_018bdd80, 0x018bdd80ull, 0x018bd8fcull);
    c->sp = saved_sp;
}

// 65. 0x01029ae0 (5i, main_p0): Actor::getStateMachinePtr
ACNH_HOT void hle_game_01029ae0(Cpu *c) {
    uint64_t x8 = t55_ld64(c->mem, (uint32_t)c->x[0] + 0x70u);
    c->x[0] = (x8 != 0ull) ? (x8 + 0x278ull) : 0ull;
}

// 66. 0x01029ac0 (5i, main_p0): Actor::getStateMachinePtr2
ACNH_HOT void hle_game_01029ac0(Cpu *c) {
    uint64_t x8 = t55_ld64(c->mem, (uint32_t)c->x[0] + 0x70u);
    c->x[0] = (x8 != 0ull) ? (x8 + 0x278ull) : 0ull;
}

// 64. 0x0101c7c0 (27i, main_p0): Angle::fromPitchDiff (sret in x8)
ACNH_HOT void hle_game_0101c7c0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t u20 = (uint32_t)c->x[0];
    uint32_t u21 = (uint32_t)c->x[1];
    uint32_t u19 = (uint32_t)c->x[8];

    float dx = t55_ldf32(m, u21)      - t55_ldf32(m, u20);
    float dz = t55_ldf32(m, u21 + 8u) - t55_ldf32(m, u20 + 8u);
    float xz = t55_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x0101c810ull);
    float dy = -(t55_ldf32(m, u21 + 4u) - t55_ldf32(m, u20 + 4u));

    t55_v_setf32(&c->v[0], dy);
    t55_v_setf32(&c->v[1], xz);
    t55_call_hle(c, hle_game_0101c520, 0x0101c520ull, 0x0101c828ull);
    t55_st32(m, u19, (uint32_t)c->x[0]);
}

// 67. 0x01e77570 (34i, main_p3): GetActivePlayerPosPtr
ACNH_HOT void hle_game_01e77570(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x30ull;
    uint32_t w20      = (uint32_t)c->x[0];
    c->sp = frame;

    c->x[8] = frame + 8ull;
    t55_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01e7758cull);

    c->x[0] = frame + 8ull;
    t55_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01e77594ull);

    uint64_t x19 = 0ull;
    if (((uint32_t)c->x[0] & 1u) != 0u && t55_ld8(m, (uint32_t)frame + 8u) <= 7u) {
        c->x[0] = frame + 8ull;
        t55_call(c, 0x01e6f6b0ull, 0x01e775b0ull);
        uint64_t p = c->x[0];
        if (t55_ld8(m, (uint32_t)p + 0x54u) != 0u) {
            uint16_t h_p = t55_ld16(m, (uint32_t)p);
            uint16_t h_g = t55_ld16(m, t55_ldp32(m, 0x042d7b20u));
            if (h_p == h_g) {
                c->x[0] = (uint64_t)t55_ld32(m, (uint32_t)p + 4u);
                c->x[1] = (uint64_t)(w20 & 1u);
                t55_call(c, 0x01dad500ull, 0x01e775e0ull);
                if (((uint32_t)c->x[0] & 1u) != 0u) {
                    x19 = p;
                }
            }
        }
    }
    c->x[0] = (x19 != 0ull) ? (x19 + 8ull) : 0ull;
    c->sp   = saved_sp;
}

// 68. 0x01e71010 (12i, main_p3): GetPlayerRadius
ACNH_HOT void hle_game_01e71010(Cpu *c) {
    const uint8_t *m = c->mem;
    c->x[0] = (uint64_t)t55_ld32(m, t55_ldp32(m, 0x042d8b28u));
    t55_call_hle(c, hle_game_01e70ea0, 0x01e70ea0ull, 0x01e71028ull);
    uint64_t ptr = t55_call_param_ptr(c, c->x[0] + 0x210ull, 0x01e7103cull);
    t55_v_setf32(&c->v[0], t55_ldf32(m, (uint32_t)ptr));
}

// 69. 0x01e788b0 (6i, main_p3): IsNotActivePlayerFlag
ACNH_HOT void hle_game_01e788b0(Cpu *c) {
    t55_call(c, 0x01e77ed0ull, 0x01e788bcull);
    c->x[0] = (uint64_t)((~(uint32_t)c->x[0]) & 1u);
}

// SnowBall bitset helpers for [x19 + 0x29c] (valid indices 0..0x18)
ACNH_ALWAYS_INLINE bool t55_sb_bit_test(const uint8_t *m, uint32_t u19, uint32_t bit) {
    return (t55_ld8(m, u19 + 0x29cu + (bit >> 3)) & (uint8_t)(1u << (bit & 7u))) != 0u;
}
ACNH_ALWAYS_INLINE void t55_sb_bit_set(uint8_t *m, uint32_t u19, uint32_t bit) {
    uint32_t a = u19 + 0x29cu + (bit >> 3);
    t55_st8(m, a, (uint8_t)(t55_ld8(m, a) | (uint8_t)(1u << (bit & 7u))));
}
ACNH_ALWAYS_INLINE void t55_sb_bit_clr(uint8_t *m, uint32_t u19, uint32_t bit) {
    uint32_t a = u19 + 0x29cu + (bit >> 3);
    t55_st8(m, a, (uint8_t)(t55_ld8(m, a) & (uint8_t)~(1u << (bit & 7u))));
}

// 61. 0x01d66de0 (270i, main_p3): ObjectSnowBallActor::checkSnowmanMerge
ACNH_HOT void hle_game_01d66de0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x40ull;
    uint32_t f32      = (uint32_t)frame;
    uint64_t x19      = c->x[0];
    uint32_t u19      = (uint32_t)x19;
    c->sp = frame;

    c->x[0] = frame;
    c->x[1] = t55_ld64(m, 0x042df998u);
    c->x[2] = 0ull;
    t55_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x01d66e0cull);

    uint64_t mgr = t55_ld64(m, f32);
    if (mgr == 0ull) goto epilogue;

    {
        uint32_t g_df = t55_ldp32(m, 0x042df9a0u);
        if (__builtin_expect((__atomic_load_n(m + g_df, __ATOMIC_RELAXED) & 1u) == 0u, 0) &&
            (t55_ldarb(m, g_df) & 1u) == 0u) {
            c->x[0] = t55_ld64(m, 0x042df9a0u);
            t55_call(c, 0x0320e3e0ull, 0x01d671dcull);
            if ((uint32_t)c->x[0] != 0u) {
                t55_st64(m, t55_ldp32(m, 0x042df9a8u), t55_ld64(m, 0x042d1620u) + 0x10ull);
                c->x[0] = t55_ld64(m, 0x042df9a0u);
                t55_call(c, 0x0320e3f0ull, 0x01d6720cull);
            }
        }
    }

    {
        uint64_t vfn20 = t55_ld64(m, t55_ldp32(m, (uint32_t)mgr) + 0x20u);
        c->x[0] = mgr;
        c->x[1] = t55_ld64(m, 0x042df9a8u);
        t55_call(c, vfn20, 0x01d66e38ull);
        if (((uint32_t)c->x[0] & 1u) == 0u) {
            t55_st8(m, f32 + 9u, 0u);
        }
    }

    mgr = t55_ld64(m, f32);
    if (mgr == 0ull || t55_ld8(m, f32 + 8u) == 0u || t55_ld8(m, f32 + 9u) == 0u) {
        goto epilogue;
    }

    if (t55_sb_bit_test(m, u19, 0x12u)) {
        uint32_t w8 = t55_ld32(m, u19 + 0x2a8u);
        if ((w8 - 1u) < 4u || (w8 - 5u) < 4u) {
            uint32_t w9 = t55_ld32(m, u19 + 0x6d0u) + 1u;
            t55_st32(m, u19 + 0x6d0u, w9);
            if (t55_sb_bit_test(m, u19, 0x13u)) {
                t55_st32(m, u19 + 0x2a4u, w8);
                uint32_t new_st = ((w8 - 1u) < 4u) ? 3u : 5u;
                c->x[0] = x19;
                t55_call_hle(c, hle_game_01029ac0, 0x01029ac0ull,
                             (new_st == 3u) ? 0x01d66f4cull : 0x01d66ef4ull);
                if (c->x[0] != 0ull) {
                    c->x[1] = (uint64_t)new_st;
                    t55_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01d66f58ull);
                }
                t55_sb_bit_clr(m, u19, 0x13u);
                t55_sb_bit_clr(m, u19, 0x12u);
                goto epilogue;
            }
            if ((int32_t)w9 < (int32_t)t55_ld32(m, u19 + 0x6d4u)) {
                goto epilogue;
            }
            t55_st32(m, u19 + 0x6d0u, 0u);
            t55_st32(m, u19 + 0x2a8u, 0u);
            t55_sb_bit_clr(m, u19, 0x13u);
            t55_sb_bit_clr(m, u19, 0x12u);
            uint32_t def_v = t55_ld32(m, t55_ldp32(m, 0x042d1c88u));
            uint32_t u_mgr = (uint32_t)mgr;
            t55_st32(m, u_mgr + 0x29cu, 9u);
            t55_st32(m, u_mgr + 0x298u, def_v);
            t55_st32(m, u_mgr + 0x2a0u, def_v);
            t55_st64(m, u_mgr + 0x2a4u, 0xffffffff00000009ull);
            t55_st8(m,  u_mgr + 0x2acu, 0u);
            if (t55_ld32(m, u19 + 0x2a4u) != 0u) goto epilogue;
            goto check_merge;
        }
        if (w8 == 0u) {
            t55_st32(m, u19 + 0x2a4u, 0u);
            t55_sb_bit_clr(m, u19, 0x13u);
            t55_sb_bit_clr(m, u19, 0x12u);
        }
    }

    if (t55_ld32(m, u19 + 0x2a4u) != 0u) goto epilogue;

check_merge:
    {
        uint32_t idx1 = t55_ld32(m, u19 + 0x2a0u);
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t u_mgr = (uint32_t)mgr;
        if (__builtin_expect(t55_ld32(m, u_mgr + 0x304u) == 0u ||
                             t55_ld32(m, u_mgr + 0x33cu) == 0u ||
                             idx1 > 1u, 1)) {
            goto epilogue;
        }
#endif
        c->x[0] = mgr;
        c->x[1] = (uint64_t)idx1;
        t55_v_setf32(&c->v[0], t55_ldf32(m, u19 + 0x318u));
        t55_v_setf32(&c->v[1], t55_ldf32(m, u19 + 0x31cu));
        t55_v_setf32(&c->v[2], t55_ldf32(m, u19 + 0x320u));
        t55_call(c, 0x01d700e0ull, 0x01d670dcull);
        if (((uint32_t)c->x[0] & 1u) == 0u) goto epilogue;

        int32_t sidx = (int32_t)t55_ld32(m, u19 + 0x2a0u);
        if ((uint32_t)sidx > 1u) goto epilogue;
        uint32_t m_cur = t55_ldp32(m, f32);
        uint32_t m_st  = t55_ld32(m, m_cur + (uint32_t)((int64_t)sidx << 3) + 0x29cu);
        if ((m_st - 5u) < 4u) {
            t55_st32(m, u19 + 0x2a8u, m_st);
            t55_st32(m, u19 + 0x6d0u, 0u);
            t55_sb_bit_set(m, u19, 0x12u);
            c->x[8] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01d67184ull);
            c->x[0] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01da4020, 0x01da4020ull, 0x01d67190ull);
            uint8_t pid_b = (((uint32_t)c->x[0] & 1u) != 0u) ? t55_ld8(m, f32 + 0x18u) : 0xffu;
            t55_st8(m, u19 + 0x36cu, pid_b);
            c->x[0] = x19;
            c->x[1] = x19 + 0x36cull;
            t55_call(c, 0x011ef2a0ull, 0x01d671acull);
        } else if ((m_st - 1u) <= 3u) {
            t55_st32(m, u19 + 0x2a8u, m_st);
            t55_st32(m, u19 + 0x6d0u, 0u);
            t55_sb_bit_set(m, u19, 0x12u);
        }
    }

epilogue:
    c->x[0] = frame;
    t55_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x01d671b4ull);
    c->sp = saved_sp;
}

// 62. 0x01d67220 (438i, main_p3): ObjectSnowBallActor::updateSlopeAndRoll
ACNH_HOT void hle_game_01d67220(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x80ull;
    uint32_t f32      = (uint32_t)frame;
    uint64_t x19      = c->x[0];
    uint32_t u19      = (uint32_t)x19;
    c->sp = frame;

    t55_sb_bit_clr(m, u19, 0x10u);

    static const uint64_t k_skip_attr_mask = 0x0000080000001022ull;
    if (!t55_sb_bit_test(m, u19, 3u) && !t55_sb_bit_test(m, u19, 4u)) {
        uint64_t x20 = t55_ld64(m, t55_ldp32(m, 0x042d0de8u)) + 0x28ull;
        float vx = t55_ldf32(m, u19 + 0x318u);
        float vz = t55_ldf32(m, u19 + 0x320u);
        float spd = t55_fsqrt_checked(c, (vx * vx) + (vz * vz), 0x01d6731cull);
        if (spd <= 0.25f) {
            uint64_t xy = t55_ld64(m, u19 + 0x2dcu);
            uint32_t zz = t55_ld32(m, u19 + 0x2e4u);
            t55_st64(m, f32 + 0x30u, xy);
            t55_st32(m, f32 + 0x38u, zz);
            t55_st64(m, f32 + 0x20u, xy);
            t55_st32(m, f32 + 0x28u, zz);
            t55_st32(m, f32 + 0x18u, 0u);
            t55_st32(m, f32 + 0x10u, 0u);
            t55_stf32(m, f32 + 0x30u, t55_ldf32(m, f32 + 0x30u) + t55_ldf32(m, 0x039d5efcu));
            t55_stf32(m, f32 + 0x20u, t55_ldf32(m, f32 + 0x20u) + t55_ldf32(m, 0x039d6074u));

            c->x[0] = x20;
            c->x[1] = frame + 0x30ull;
            c->x[2] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d6738cull);
            float h1 = t55_v_getf32(&c->v[0]);

            c->x[0] = x20;
            c->x[1] = frame + 0x20ull;
            c->x[2] = frame + 0x10ull;
            t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d673a0ull);
            float h2 = t55_v_getf32(&c->v[0]);

            uint32_t a1 = t55_ld32(m, f32 + 0x18u);
            uint32_t a2 = t55_ld32(m, f32 + 0x10u);
            bool skip1 = (a1 <= 0x2bu) && (((1ull << a1) & k_skip_attr_mask) != 0ull);
            bool skip2 = (a2 <= 0x2bu) && (((1ull << a2) & k_skip_attr_mask) != 0ull);
            if (!skip1 && !skip2) {
                if (!(h1 == h2)) {
                    t55_sb_bit_set(m, u19, 0x10u);
                }
                if (!t55_sb_bit_test(m, u19, 0x14u)) {
                    float ah1 = (h1 < 0.0f || isnan(h1)) ? (-h1) : h1;
                    float ah2 = (h2 < 0.0f || isnan(h2)) ? (-h2) : h2;
                    float df  = ah1 - ah2;
                    float adf = (df < 0.0f || isnan(df)) ? (-df) : df;
                    if (!(adf < 0.5f)) {
                        if (h1 > h2) goto slope_p2_minus_p1;
                        if (h1 < h2) goto slope_p1_minus_p2;
                    }
                }
            }
        }

        // Second axis (Z +/- 1.9)
        float vx2  = t55_ldf32(m, u19 + 0x318u);
        float vz2  = t55_ldf32(m, u19 + 0x320u);
        float spd2 = t55_fsqrt_checked(c, (vx2 * vx2) + (vz2 * vz2), 0x01d673f8ull);
        if (spd2 <= 0.25f) {
            uint64_t xy = t55_ld64(m, u19 + 0x2dcu);
            uint32_t zz = t55_ld32(m, u19 + 0x2e4u);
            t55_st64(m, f32 + 0x30u, xy);
            t55_st32(m, f32 + 0x38u, zz);
            t55_st64(m, f32 + 0x20u, xy);
            t55_st32(m, f32 + 0x28u, zz);
            t55_st32(m, f32 + 0x18u, 0u);
            t55_st32(m, f32 + 0x10u, 0u);
            t55_stf32(m, f32 + 0x38u, t55_ldf32(m, f32 + 0x38u) + t55_ldf32(m, 0x039d5efcu));
            t55_stf32(m, f32 + 0x28u, t55_ldf32(m, f32 + 0x28u) + t55_ldf32(m, 0x039d6074u));

            c->x[0] = x20;
            c->x[1] = frame + 0x30ull;
            c->x[2] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d67460ull);
            float h1 = t55_v_getf32(&c->v[0]);

            c->x[0] = x20;
            c->x[1] = frame + 0x20ull;
            c->x[2] = frame + 0x10ull;
            t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d67474ull);
            float h2 = t55_v_getf32(&c->v[0]);

            uint32_t a1 = t55_ld32(m, f32 + 0x18u);
            uint32_t a2 = t55_ld32(m, f32 + 0x10u);
            bool skip1 = (a1 <= 0x2bu) && (((1ull << a1) & k_skip_attr_mask) != 0ull);
            bool skip2 = (a2 <= 0x2bu) && (((1ull << a2) & k_skip_attr_mask) != 0ull);
            if (!skip1 && !skip2) {
                if (!(h1 == h2)) {
                    t55_sb_bit_set(m, u19, 0x10u);
                }
                if (!t55_sb_bit_test(m, u19, 0x14u)) {
                    float ah1 = (h1 < 0.0f || isnan(h1)) ? (-h1) : h1;
                    float ah2 = (h2 < 0.0f || isnan(h2)) ? (-h2) : h2;
                    float df  = ah1 - ah2;
                    float adf = (df < 0.0f || isnan(df)) ? (-df) : df;
                    if (!(adf < 0.5f)) {
                        if (h1 > h2) goto slope_p2_minus_p1;
                        if (h1 < h2) goto slope_p1_minus_p2;
                    }
                }
            }
        }
    }
    goto after_slope;

slope_p2_minus_p1:
    {
        float sx = t55_ldf32(m, f32 + 0x20u) - t55_ldf32(m, f32 + 0x30u);
        float sy = t55_ldf32(m, f32 + 0x24u) - t55_ldf32(m, f32 + 0x34u);
        float sz = t55_ldf32(m, f32 + 0x28u) - t55_ldf32(m, f32 + 0x38u);
        float ln = t55_fsqrt_checked(c, ((sx * sx) + (sy * sy)) + (sz * sz), 0x01d67850ull);
        if (ln > 0.0f) {
            float sc = t55_ldf32(m, 0x039d6068u) / ln;
            sx *= sc;
            sy *= sc;
            sz *= sc;
        }
        t55_stf32(m, u19 + 0x318u, sx + t55_ldf32(m, u19 + 0x318u));
        t55_stf32(m, u19 + 0x31cu, sy + t55_ldf32(m, u19 + 0x31cu));
        t55_stf32(m, u19 + 0x320u, sz + t55_ldf32(m, u19 + 0x320u));
        goto after_slope;
    }

slope_p1_minus_p2:
    {
        float sx = t55_ldf32(m, f32 + 0x30u) - t55_ldf32(m, f32 + 0x20u);
        float sy = t55_ldf32(m, f32 + 0x34u) - t55_ldf32(m, f32 + 0x24u);
        float sz = t55_ldf32(m, f32 + 0x38u) - t55_ldf32(m, f32 + 0x28u);
        float ln = t55_fsqrt_checked(c, ((sx * sx) + (sy * sy)) + (sz * sz), 0x01d67850ull);
        if (ln > 0.0f) {
            float sc = t55_ldf32(m, 0x039d6068u) / ln;
            sx *= sc;
            sy *= sc;
            sz *= sc;
        }
        t55_stf32(m, u19 + 0x318u, sx + t55_ldf32(m, u19 + 0x318u));
        t55_stf32(m, u19 + 0x31cu, sy + t55_ldf32(m, u19 + 0x31cu));
        t55_stf32(m, u19 + 0x320u, sz + t55_ldf32(m, u19 + 0x320u));
    }

after_slope:
    {
        int32_t w8 = (int32_t)t55_ld32(m, u19 + 0x6d8u);
        if (w8 < 2) {
            t55_st32(m, u19 + 0x6d8u, (uint32_t)(w8 + 1));
            float s0 = t55_ldf32(m, u19 + 0x330u);
            float s1 = t55_ldf32(m, u19 + 0x288u);
            if (s0 > s1) goto zero_vel;
        } else {
            t55_sb_bit_clr(m, u19, 0x14u);
            float s0 = t55_ldf32(m, u19 + 0x330u);
            float s1 = t55_ldf32(m, u19 + 0x288u);
            if (s0 > s1) goto zero_vel;
        }

        float s0 = t55_ldf32(m, u19 + 0x330u);
        float s1 = t55_ldf32(m, 0x039d605cu);
        if (s0 <= s1 && !(s0 == 0.0f)) {
            int32_t cnt = (int32_t)t55_ld32(m, u19 + 0x638u);
            t55_st32(m, u19 + 0x638u, (uint32_t)(cnt + 1));
            if (cnt >= 0xa) goto zero_vel;
        }

        uint32_t zv = t55_ldp32(m, 0x042d06b0u);
        if (t55_ldf32(m, u19 + 0x318u) == t55_ldf32(m, zv) &&
            t55_ldf32(m, u19 + 0x31cu) == t55_ldf32(m, zv + 4u) &&
            t55_ldf32(m, u19 + 0x320u) == t55_ldf32(m, zv + 8u)) {
            c->sp = saved_sp;
            return;
        }

        c->x[0] = x19;
        t55_call(c, 0x01d6b790ull, 0x01d67550ull);
        float s8 = t55_v_getf32(&c->v[0]);
        float dy = t55_ldf32(m, u19 + 0x328u);
        float h  = t55_ldf32(m, u19 + 0x330u);
        float l3 = t55_fsqrt_checked(c, (dy * dy) + (h * h), 0x01d6757cull);
        if (!(l3 == 0.0f)) {
            float ratio = t55_ldf32(m, u19 + 0x330u) / l3;
            float scaled = s8 * ratio;
            if (!(ratio == 1.0f)) s8 = scaled;
        }

        uint64_t pa0 = t55_ld64(m, u19 + 0xa0u);
        uint32_t nva = (pa0 != 0ull) ? ((uint32_t)pa0 + 0x4fe0u) : t55_ldp32(m, 0x042e5f18u);
        float    s6  = t55_ldf32(m, 0x039d5e88u);
        float    nx  = t55_ldf32(m, nva)      * s6;
        float    ny  = t55_ldf32(m, nva + 4u) * s6;
        float    nz  = t55_ldf32(m, nva + 8u) * s6;
        float    nvx = nx + (s8 * t55_ldf32(m, u19 + 0x318u));
        float    nvy = ny + (s8 * t55_ldf32(m, u19 + 0x31cu));
        float    nvz = nz + (s8 * t55_ldf32(m, u19 + 0x320u));
        t55_stf32(m, u19 + 0x318u, nvx);
        t55_stf32(m, u19 + 0x31cu, nvy);
        t55_stf32(m, u19 + 0x320u, nvz);
        t55_stf32(m, u19 + 0x2dcu, nvx + t55_ldf32(m, u19 + 0x2dcu));
        t55_stf32(m, u19 + 0x2e0u, nvy + t55_ldf32(m, u19 + 0x2e0u));
        t55_stf32(m, u19 + 0x2e4u, nvz + t55_ldf32(m, u19 + 0x2e4u));

        uint64_t p68 = t55_ld64(m, u19 + 0x68u);
        uint64_t vf  = t55_ld64(m, t55_ldp32(m, (uint32_t)p68) + 0x100u);
        c->x[0] = p68;
        c->x[1] = x19 + 0x2dcull;
        t55_call(c, vf, 0x01d67654ull);
        c->sp = saved_sp;
        return;
    }

zero_vel:
    {
        uint32_t zv = t55_ldp32(m, 0x042d06b0u);
        t55_st32(m, u19 + 0x318u, t55_ld32(m, zv));
        t55_st32(m, u19 + 0x31cu, t55_ld32(m, zv + 4u));
        t55_st32(m, u19 + 0x320u, t55_ld32(m, zv + 8u));
        c->sp = saved_sp;
    }
}

// 63. 0x01d67fe0 (324i, main_p3): ObjectSnowBallActor::checkWaterBridgeWall
ACNH_HOT void hle_game_01d67fe0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0xc0ull;
    uint32_t f32      = (uint32_t)frame;
    uint64_t x19      = c->x[0];
    uint32_t u19      = (uint32_t)x19;
    c->sp = frame;

    // 4x state checks matching 0x01d68004..0x01d680cc (st == 5 or st == 3 exits)
    static const uint32_t k_chk_st[4] = { 5u, 3u, 5u, 3u };
    static const uint64_t k_chk_lr[4] = {
        0x01d68018ull, 0x01d6804cull, 0x01d6807cull, 0x01d680b0ull
    };
    for (int i = 0; i < 4; i++) {
        c->x[0] = x19;
        t55_call_hle(c, hle_game_01029ae0, 0x01029ae0ull, k_chk_lr[i]);
        uint32_t st = (c->x[0] != 0ull) ? t55_ld32(m, (uint32_t)c->x[0] + 8u) : 0u;
        if (st == k_chk_st[i]) {
            c->sp = saved_sp;
            return;
        }
    }

    t55_st32(m, f32 + 0x48u, 0u);
    float s9  = t55_ldf32(m, u19 + 0x324u);
    float s10 = t55_ldf32(m, u19 + 0x328u);
    float s8  = t55_ldf32(m, u19 + 0x32cu);
    float s11 = t55_ldf32(m, u19 + 0x2ccu);
    uint64_t x20_gnd = t55_ld64(m, t55_ldp32(m, 0x042d0de8u)) + 0x28ull;

    float len1 = t55_fsqrt_checked(c, ((s9 * s9) + (s10 * s10)) + (s8 * s8), 0x01d6811cull);
    if (len1 > 0.0f) {
        float sc = (s11 * t55_ldf32(m, 0x039d5dbcu)) / len1;
        s9  *= sc;
        s10 *= sc;
        s8  *= sc;
    }

    t55_stf32(m, f32 + 0x30u, s9  + t55_ldf32(m, u19 + 0x2dcu));
    t55_stf32(m, f32 + 0x34u, s10 + t55_ldf32(m, u19 + 0x2e0u));
    t55_stf32(m, f32 + 0x38u, s8  + t55_ldf32(m, u19 + 0x2e4u));
    c->x[0] = x20_gnd;
    c->x[1] = frame + 0x30ull;
    c->x[2] = frame + 0x48ull;
    t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d68170ull);

    if (t55_ld32(m, f32 + 0x48u) == 0x2au) {
        c->x[0] = x19;
        t55_call_hle(c, hle_game_01029ac0, 0x01029ac0ull, 0x01d6818cull);
        if (c->x[0] != 0ull) {
            c->x[1] = 2ull;
            t55_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01d68198ull);
        }
        c->sp = saved_sp;
        return;
    }

    if (t55_ldf32(m, u19 + 0x2ccu) < 5.0f) {
        float len2 = t55_fsqrt_checked(c, ((s9 * s9) + (s10 * s10)) + (s8 * s8), 0x01d681d8ull);
        if (len2 > 0.0f) {
            float sc = 5.5f / len2;
            s9  *= sc;
            s10 *= sc;
            s8  *= sc;
        }
    }

    t55_st32(m, f32 + 0x44u, 0u);
    c->x[0] = frame + 0x30ull;
    c->x[1] = x19 + 0x2dcull;
    t55_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01d68204ull);

    t55_stf32(m, f32 + 0x10u, s9  + t55_ldf32(m, u19 + 0x2dcu));
    t55_stf32(m, f32 + 0x14u, s10 + t55_ldf32(m, u19 + 0x2e0u));
    t55_stf32(m, f32 + 0x18u, s8  + t55_ldf32(m, u19 + 0x2e4u));
    c->x[0] = frame + 0x20ull;
    c->x[1] = frame + 0x10ull;
    t55_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x01d68230ull);

    c->x[0] = frame + 0x30ull;
    t55_call_hle(c, hle_game_011875b0, 0x011875b0ull, 0x01d68238ull);
    uint32_t w21 = 0u;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        c->x[0] = x19 + 0x2dcull;
        c->x[1] = 0ull;
        t55_call(c, 0x0154c8f0ull, 0x01d6824cull);
        w21 = 1u;
        t55_st32(m, f32 + 0x44u, (uint32_t)c->x[0]);
    }

    c->x[0] = frame + 0x20ull;
    t55_call_hle(c, hle_game_011875b0, 0x011875b0ull, 0x01d6825cull);
    bool do_bridge_cmp = false;
    if (((uint32_t)c->x[0] & 1u) != 0u) {
        t55_stf32(m, f32 + 0x10u, s9  + t55_ldf32(m, u19 + 0x2dcu));
        t55_stf32(m, f32 + 0x14u, s10 + t55_ldf32(m, u19 + 0x2e0u));
        t55_stf32(m, f32 + 0x18u, s8  + t55_ldf32(m, u19 + 0x2e4u));
        c->x[0] = frame + 0x10ull;
        c->x[1] = 0ull;
        t55_call(c, 0x0154c8f0ull, 0x01d6828cull);
        t55_st32(m, f32 + 0x44u, (uint32_t)c->x[0]);
        do_bridge_cmp = true;
    } else if (w21 != 0u) {
        do_bridge_cmp = true;
    }

    if (do_bridge_cmp) {
        uint32_t b_fwd = t55_ld32(m, f32 + 0x44u);
        t55_stf32(m, f32 + 0x10u, t55_ldf32(m, u19 + 0x2dcu) - s9);
        t55_stf32(m, f32 + 0x14u, t55_ldf32(m, u19 + 0x2e0u) - s10);
        t55_stf32(m, f32 + 0x18u, t55_ldf32(m, u19 + 0x2e4u) - s8);
        c->x[0] = frame + 0x10ull;
        c->x[1] = 0ull;
        t55_call(c, 0x0154c8f0ull, 0x01d682c8ull);
        if (b_fwd != (uint32_t)c->x[0]) {
            int32_t old_cnt = (int32_t)t55_ld32(m, u19 + 0x6dcu);
            t55_st32(m, u19 + 0x6dcu, (uint32_t)(old_cnt + 1));
            if (old_cnt >= 0) {
                c->x[0] = x19;
                t55_call_hle(c, hle_game_01029ac0, 0x01029ac0ull, 0x01d682f8ull);
                if (c->x[0] != 0ull) {
                    c->x[1] = 2ull;
                    t55_call_hle(c, hle_game_02f068d0, 0x02f068d0ull, 0x01d68304ull);
                }
                goto cleanup;
            }
        }
    }

    c->x[0] = x19 + 0x30cull;
    c->x[1] = x19 + 0x2dcull;
    c->x[8] = frame + 8ull;
    t55_call_hle(c, hle_game_0101c7c0, 0x0101c7c0ull, 0x01d68318ull);

    {
        uint32_t hit = 0u;
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t pa0 = t55_ld64(m, u19 + 0xa0u);
        if (__builtin_expect(pa0 != 0ull && (int32_t)t55_ld32(m, (uint32_t)pa0 + 0x2ef4u) >= 1, 0)) {
            c->x[0] = x19;
            c->x[1] = frame + 0x10ull;
            t55_call(c, 0x01d6b490ull, 0x01d68324ull);
            hit = (uint32_t)c->x[0] & 1u;
        }
#else
        c->x[0] = x19;
        c->x[1] = frame + 0x10ull;
        t55_call(c, 0x01d6b490ull, 0x01d68324ull);
        hit = (uint32_t)c->x[0] & 1u;
#endif
        if (hit == 0u) goto cleanup;
    }

    {
        uint32_t pitch = t55_ld32(m, f32 + 8u);
        if (pitch != 0u && !t55_sb_bit_test(m, u19, 0x16u)) {
            goto cleanup;
        }
        uint64_t lr_vf = (pitch != 0u) ? 0x01d683b8ull : 0x01d6844cull;
        uint64_t lr_ga = (pitch != 0u) ? 0x01d683e0ull : 0x01d68474ull;
        uint64_t lr_gr = (pitch != 0u) ? 0x01d683f0ull : 0x01d68484ull;

        uint64_t head = x19 + 0xa8ull;
        uint64_t node = t55_ld64(m, u19 + 0xb0u);
        if (node != head) {
            uint64_t guard_va = t55_ld64(m, 0x042d3a48u);
            uint64_t rtti_va  = t55_ld64(m, 0x042d3a50u);
            uint64_t rtti_vt  = t55_ld64(m, 0x042d17e8u) + 0x10ull;
            int64_t  off_n    = (int64_t)(int32_t)t55_ld32(m, u19 + 0xbcu);
            uint64_t end_obj  = head - (uint64_t)off_n;
            uint64_t cur_obj  = node - (uint64_t)off_n;
            do {
                if (__builtin_expect((__atomic_load_n(m + (uint32_t)guard_va, __ATOMIC_RELAXED) & 1u) == 0u, 0) &&
                    (t55_ldarb(m, (uint32_t)guard_va) & 1u) == 0u) {
                    c->x[0] = guard_va;
                    t55_call(c, 0x0320e3e0ull, lr_ga);
                    if ((uint32_t)c->x[0] != 0u) {
                        t55_st64(m, (uint32_t)rtti_va, rtti_vt);
                        c->x[0] = guard_va;
                        t55_call(c, 0x0320e3f0ull, lr_gr);
                    }
                }
                uint64_t vfn10 = t55_ld64(m, t55_ldp32(m, (uint32_t)cur_obj) + 0x10u);
                c->x[0] = cur_obj;
                c->x[1] = rtti_va;
                t55_call(c, vfn10, lr_vf);
                if (cur_obj != 0ull && ((uint32_t)c->x[0] & 1u) != 0u) {
                    uint32_t u_obj = (uint32_t)cur_obj;
                    t55_st8(m,  u_obj + 0x2e0u, 1u);
                    t55_st32(m, u_obj + 0x2e4u, t55_ld32(m, f32 + 0x10u));
                    t55_st32(m, u_obj + 0x2e8u, t55_ld32(m, f32 + 0x14u));
                    t55_st32(m, u_obj + 0x2ecu, t55_ld32(m, f32 + 0x18u));
                    break;
                }
                uint64_t nxt_node = t55_ld64(m, (uint32_t)(cur_obj + (uint64_t)off_n) + 8u);
                cur_obj = nxt_node - (uint64_t)off_n;
            } while (cur_obj != end_obj);
        }

        c->x[0] = x19;
        t55_call_hle(c, hle_game_01029ac0, 0x01029ac0ull, 0x01d684b0ull);
        c->x[1] = 2ull;
        t55_call_hle(c, hle_game_02f067b0, 0x02f067b0ull, 0x01d684b8ull);
    }

cleanup:
    // 0x01d684bc & 0x01d684c4: 2x bl 0x0152b3e0 are verified 1-insn `ret` no-ops (skipped).
    c->sp = saved_sp;
}

// 60. 0x01d66580 (280i, main_p3): ObjectSnowBallActor::calcP1
ACNH_HOT void hle_game_01d66580(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x40ull;
    uint32_t f32      = (uint32_t)frame;
    uint64_t x19      = c->x[0];
    uint32_t u19      = (uint32_t)x19;
    c->sp = frame;

    if (t55_sb_bit_test(m, u19, 0x17u)) {
        c->x[0] = x19;
        t55_call(c, 0x01d66c40ull, 0x01d665d0ull);
        t55_sb_bit_clr(m, u19, 0x17u);
    }

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01029ae0, 0x01029ae0ull, 0x01d66604ull);
    if (c->x[0] != 0ull) {
        uint32_t st = t55_ld32(m, (uint32_t)c->x[0] + 8u);
        if (st <= 8u && (((1u << st) & 0x184u) != 0u)) {
            c->sp = saved_sp;
            return;
        }
    }

    c->x[0] = 0ull;
    t55_call_hle(c, hle_game_01e77570, 0x01e77570ull, 0x01d66630ull);
    if (c->x[0] != 0ull) {
        uint32_t p32 = (uint32_t)c->x[0];
        float dx = t55_ldf32(m, u19 + 0x2dcu) - t55_ldf32(m, p32);
        float dz = t55_ldf32(m, u19 + 0x2e4u) - t55_ldf32(m, p32 + 8u);
        float s8 = t55_fsqrt_checked(c, (dx * dx) + (dz * dz), 0x01d66668ull);
        float s9 = t55_ldf32(m, u19 + 0x2ccu);
        t55_call_hle(c, hle_game_01e71010, 0x01e71010ull, 0x01d66674ull);
        float thresh = (s9 + t55_v_getf32(&c->v[0])) + 0.5f;
        if (s8 <= thresh) {
            c->x[8] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01e712f0, 0x01e712f0ull, 0x01d666a0ull);
            c->x[0] = frame + 0x18ull;
            t55_call_hle(c, hle_game_01e788b0, 0x01e788b0ull, 0x01d666a8ull);
            if (((uint32_t)c->x[0] & 1u) == 0u) {
                t55_sb_bit_clr(m, u19, 3u);
            }
        }
    }

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01d66de0, 0x01d66de0ull, 0x01d666e4ull);

    {
        uint32_t p68  = t55_ldp32(m, u19 + 0x68u);
        uint32_t px_u = t55_ld32(m, p68 + 0x278u);
        uint32_t py_u = t55_ld32(m, p68 + 0x27cu);
        uint32_t pz_u = t55_ld32(m, p68 + 0x280u);
        float    px   = t55_u32_to_f32(px_u);
        float    py   = t55_u32_to_f32(py_u);
        float    pz   = t55_u32_to_f32(pz_u);

        float old_x = t55_ldf32(m, u19 + 0x30cu);
        float old_y = t55_ldf32(m, u19 + 0x310u);
        float old_z = t55_ldf32(m, u19 + 0x314u);

        t55_st32(m,  u19 + 0x2dcu, px_u);
        t55_st32(m,  u19 + 0x2e0u, py_u);
        t55_st32(m,  u19 + 0x2e4u, pz_u);
        t55_st32(m,  u19 + 0x2e8u, px_u);
        t55_stf32(m, u19 + 0x2ecu, t55_ldf32(m, u19 + 0x2d4u) + py);
        t55_st32(m,  u19 + 0x2f0u, pz_u);
        t55_st32(m,  u19 + 0x2f4u, px_u);
        t55_stf32(m, u19 + 0x2f8u, t55_ldf32(m, u19 + 0x2ccu) + py);
        t55_st32(m,  u19 + 0x2fcu, pz_u);
        t55_st32(m,  u19 + 0x300u, t55_ld32(m, p68 + 0x2b0u));
        t55_st32(m,  u19 + 0x304u, t55_ld32(m, p68 + 0x2b4u));
        t55_st32(m,  u19 + 0x308u, t55_ld32(m, p68 + 0x2b8u));
        t55_stf32(m, u19 + 0x324u, px - old_x);
        t55_stf32(m, u19 + 0x328u, py - old_y);
        t55_stf32(m, u19 + 0x32cu, pz - old_z);

        float vx = t55_ldf32(m, u19 + 0x318u);
        float vz = t55_ldf32(m, u19 + 0x320u);
        t55_stf32(m, u19 + 0x330u, t55_fsqrt_checked(c, (vx * vx) + (vz * vz), 0x01d66798ull));
    }

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01d67220, 0x01d67220ull, 0x01d667a4ull);

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01029ae0, 0x01029ae0ull, 0x01d667b8ull);
    uint32_t st1 = (c->x[0] != 0ull) ? t55_ld32(m, (uint32_t)c->x[0] + 8u) : 0u;
    if (st1 == 1u) {
        c->x[0] = x19;
        t55_call(c, 0x01d66c40ull, 0x01d667d0ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // 0x01d67940 returns immediately with zero side effects when bit 2 is clear or [x19+0xa0] == 0.
    if (__builtin_expect(t55_sb_bit_test(m, u19, 2u) && t55_ld64(m, u19 + 0xa0u) != 0ull, 0)) {
        c->x[0] = x19;
        t55_call(c, 0x01d67940ull, 0x01d667d8ull);
    }
#else
    c->x[0] = x19;
    t55_call(c, 0x01d67940ull, 0x01d667d8ull);
#endif

    c->x[0] = x19;
    t55_call_hle(c, hle_game_01d67fe0, 0x01d67fe0ull, 0x01d667e0ull);

    t55_sb_bit_clr(m, u19, 0x16u);
    if (t55_sb_bit_test(m, u19, 3u)) {
        t55_sb_bit_set(m, u19, 4u);
    } else {
        t55_sb_bit_clr(m, u19, 4u);
    }

    if (t55_sb_bit_test(m, u19, 5u)) {
        c->x[0] = x19 + 0x30cull;
        c->x[1] = x19 + 0x2dcull;
        c->x[8] = frame + 0x18ull;
        t55_call_hle(c, hle_game_0101c7c0, 0x0101c7c0ull, 0x01d668e4ull);
        if (t55_ldf32(m, u19 + 0x330u) <= t55_ldf32(m, 0x039d605cu)) {
            uint32_t zv = t55_ldp32(m, 0x042d06b0u);
            t55_st32(m, u19 + 0x330u, 0u);
            t55_st32(m, u19 + 0x318u, t55_ld32(m, zv));
            t55_st32(m, u19 + 0x31cu, t55_ld32(m, zv + 4u));
            t55_st32(m, u19 + 0x320u, t55_ld32(m, zv + 8u));
            t55_st32(m, u19 + 0x6c4u, 0x3f19999au);
            t55_sb_bit_clr(m, u19, 5u);
            t55_st32(m, u19 + 0x6c8u, 0u);
        }
    }

    c->x[0] = x19 + 0x30cull;
    c->x[1] = x19 + 0x2dcull;
    c->x[8] = frame + 0x18ull;
    t55_call_hle(c, hle_game_0101c7c0, 0x0101c7c0ull, 0x01d66964ull);

    {
        float    cur_y  = t55_ldf32(m, u19 + 0x2e0u);
        float    dy     = t55_ldf32(m, u19 + 0x6bcu) - cur_y;
        float    abs_dy = (dy < 0.0f || isnan(dy)) ? (-dy) : dy;
        if (abs_dy > 1.0f || t55_ld32(m, f32 + 0x18u) == 0u) {
            t55_st32(m,  u19 + 0x6b8u, t55_ld32(m, u19 + 0x2dcu));
            t55_stf32(m, u19 + 0x6bcu, cur_y);
            t55_st32(m,  u19 + 0x6c0u, t55_ld32(m, u19 + 0x2e4u));
        }

        float    sz   = t55_ldf32(m, u19 + 0x2c8u);
        uint32_t tier = 0u;
        if (sz < 0.5f) {
            tier = 0u;
        } else if (sz < t55_ldf32(m, 0x039d5e28u)) {
            tier = 1u;
        } else if (sz < t55_ldf32(m, 0x039d5ed0u)) {
            tier = 2u;
        } else if (sz < t55_ldf32(m, 0x039d5e8cu)) {
            tier = 3u;
        } else if (sz < 1.0f) {
            tier = 4u;
        } else if (sz < t55_ldf32(m, 0x039d5ee4u)) {
            tier = 5u;
        } else if (!isnan(sz)) {
            tier = 6u;
        }
        t55_st32(m,  u19 + 0x2d8u, tier);
        t55_st32(m,  u19 + 0x30cu, t55_ld32(m, u19 + 0x2dcu));
        t55_stf32(m, u19 + 0x310u, cur_y);
        t55_st32(m,  u19 + 0x314u, t55_ld32(m, u19 + 0x2e4u));

        uint32_t p68 = t55_ldp32(m, u19 + 0x68u);
        t55_st32(m, p68 + 0x294u, t55_ld32(m, u19 + 0x318u));
        t55_st32(m, p68 + 0x298u, t55_ld32(m, u19 + 0x31cu));
        t55_st32(m, p68 + 0x29cu, t55_ld32(m, u19 + 0x320u));
        t55_st8(m,  p68 + 0x2c8u, 0u);
    }

    if (t55_sb_bit_test(m, u19, 0x11u)) {
        uint64_t x21 = t55_ld64(m, u19 + 0x90u);
        if (x21 != 0ull) {
            {
                uint32_t g_6d = t55_ldp32(m, 0x042d6d90u);
                if (__builtin_expect((__atomic_load_n(m + g_6d, __ATOMIC_RELAXED) & 1u) == 0u, 0) &&
                    (t55_ldarb(m, g_6d) & 1u) == 0u) {
                    c->x[0] = t55_ld64(m, 0x042d6d90u);
                    t55_call(c, 0x0320e3e0ull, 0x01d66c14ull);
                    if ((uint32_t)c->x[0] != 0u) {
                        t55_st64(m, t55_ldp32(m, 0x042d6d98u), t55_ld64(m, 0x042d6da0u) + 0x10ull);
                        c->x[0] = t55_ld64(m, 0x042d6d90u);
                        t55_call(c, 0x0320e3f0ull, 0x01d66c3cull);
                    }
                }
            }
            uint64_t vfn10 = t55_ld64(m, t55_ldp32(m, (uint32_t)x21) + 0x10u);
            c->x[0] = x21;
            c->x[1] = t55_ld64(m, 0x042d6d98u);
            t55_call(c, vfn10, 0x01d66a80ull);
            if (((uint32_t)c->x[0] & 1u) != 0u) {
                c->x[0] = x21;
                t55_call(c, 0x01033df0ull, 0x01d66a8cull);
            }
        }
    }

    t55_sb_bit_clr(m, u19, 0x15u);
    {
        float    s8_y = t55_ldf32(m, u19 + 0x2e0u);
        uint64_t gnd  = t55_ld64(m, t55_ldp32(m, 0x042d0de8u)) + 0x28ull;
        c->x[0] = gnd;
        c->x[1] = x19 + 0x2dcull;
        c->x[2] = 0ull;
        t55_call_hle(c, hle_game_01157270, 0x01157270ull, 0x01d66adcull);
        if (s8_y == t55_v_getf32(&c->v[0])) {
            t55_sb_bit_set(m, u19, 0x15u);
        }
    }

    if (!t55_sb_bit_test(m, u19, 0xau)) {
        float s0 = t55_ldf32(m, u19 + 0x6c4u);
        float s1 = t55_ldf32(m, 0x039d5dbcu);
        if (s0 > s1) {
            double d = (double)s0 + t55_ldf64(m, 0x039d4f00u);
            t55_stf32(m, u19 + 0x6c4u, (float)d);
        } else if (s0 < s1) {
            double d = (double)s0 + t55_ldf64(m, 0x039d4f28u);
            t55_stf32(m, u19 + 0x6c4u, (float)d);
        }
    }

    c->sp = saved_sp;
}

// ============================================================================
// Group 8: Wave R3 Eng 8 — SnowBall P2/P3, [p1-sm-top] #1 SM, HumanPartsTool & ActorCol P2/P3
// ============================================================================

// 70. 0x01d685a0 (1i, main_p3): ObjectSnowBallActor::calcP3 (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_01d685a0(Cpu *c) { (void)c; }

// 71. 0x01d68590 (1i, main_p3): ObjectSnowBallActor::calcP2 (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_01d68590(Cpu *c) { (void)c; }

// 72. 0x017fab70 (1i, main_p2): HumanPartsTool SM exec (#1 [p1-sm-top], 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_017fab70(Cpu *c) { (void)c; }

// 73. 0x017fab60 (1i, main_p2): HumanPartsTool SM enter (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_017fab60(Cpu *c) { (void)c; }

// 74. 0x017fab80 (1i, main_p2): HumanPartsTool SM leave (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_017fab80(Cpu *c) { (void)c; }

// 75. 0x017faf80 (1i, main_p2): HumanPartsTool vt[+0x128] (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_017faf80(Cpu *c) { (void)c; }

// 76. 0x017faf90 (1i, main_p2): HumanPartsTool vt[+0x130] (verified 0xD65F03C0 `ret` no-op)
ACNH_HOT void hle_game_017faf90(Cpu *c) { (void)c; }

// 77. 0x017faa60 (11i, main_p2): HumanPartsTool::calcPhase1 (direct 017f95b0 + tail vt[+0x128])
ACNH_HOT void hle_game_017faa60(Cpu *c) {
    const uint8_t *m   = c->mem;
    uint64_t       x19 = c->x[0];
    c->x[0] = x19;
    t55_call_hle(c, hle_game_017f95b0, 0x017f95b0ull, 0x017faa74ull);
    uint64_t vt = t55_ld64(m, (uint32_t)x19);
    uint64_t fn = t55_ld64(m, (uint32_t)vt + 0x128u);
    c->x[0] = x19;
    c->x[1] = fn;
    c->x[8] = vt;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t55_is_noop_ret_vfn(fn), 1)) return;
#endif
    t55_tailcall(c, fn);
}

// 78. 0x017faaa0 (3i, main_p2): HumanPartsTool::calcPhase3 (tail vt[+0x130])
ACNH_HOT void hle_game_017faaa0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       vt = t55_ld64(m, (uint32_t)c->x[0]);
    uint64_t       fn = t55_ld64(m, (uint32_t)vt + 0x130u);
    c->x[8] = vt;
    c->x[1] = fn;
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(t55_is_noop_ret_vfn(fn), 1)) return;
#endif
    t55_tailcall(c, fn);
}

// 79. 0x017fabb0 (6i, hot_0): EquipItem::setScale (tail [x0+0x68]->vt[+0x180])
ACNH_HOT void hle_game_017fabb0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t       x0 = t55_ld64(m, (uint32_t)c->x[0] + 0x68u);
    c->x[0] = x0;
    if (x0 == 0ull) return;
    uint64_t vt = t55_ld64(m, (uint32_t)x0);
    uint64_t fn = t55_ld64(m, (uint32_t)vt + 0x180u);
    c->x[8] = vt;
    c->x[2] = fn;
    t55_tailcall(c, fn);
}

// 84. 0x01154ec0 (10i, hot_0): ActorMoveComp::setPushbackDelta (pure 3-word leaf)
ACNH_HOT void hle_game_01154ec0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t dst = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    t55_st32(m, dst + 0x5078u, t55_ld32(m, src + 0u));
    t55_st32(m, dst + 0x507cu, t55_ld32(m, src + 4u));
    t55_st32(m, dst + 0x5080u, t55_ld32(m, src + 8u));
}

// 83. 0x010342a0 (18i, hot_0): ActorColComp::getTransformTarget
ACNH_HOT void hle_game_010342a0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint32_t       u0 = (uint32_t)c->x[0];
    if (t55_ld8(m, u0 + 0x288u) == 0u) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t p48 = t55_ld64(m, u0 + 0x48u);
    if (p48 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t p68 = t55_ld64(m, (uint32_t)p48 + 0x68u);
    uint64_t fn  = t55_ld64(m, t55_ldp32(m, (uint32_t)p68) + 0xe8u);
    c->x[0] = p68;
    c->x[1] = (uint64_t)t55_ld32(m, u0 + 0x284u);
    t55_call(c, fn, 0x010342d0ull);
}

// 82. 0x01155ab0 (26i, hot_0): ActorColComp::calcP2 (SnowBall/Player/Villager P2)
ACNH_HOT void hle_game_01155ab0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    if ((t55_ld8(m, u19 + 0x2a8u) & 4u) != 0u) return;

    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x30ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    c->x[0] = x19;
    t55_call_hle(c, hle_game_010342a0, 0x010342a0ull, 0x01155ad0ull);
    uint64_t obj = c->x[0];
    if (obj != 0ull) {
        uint64_t fn130 = t55_ld64(m, t55_ldp32(m, (uint32_t)obj) + 0x130u);
        c->x[0] = obj;
        t55_call(c, fn130, 0x01155ae0ull);
        uint32_t pos = (uint32_t)c->x[0];
        t55_st64(m, f32 + 0u, t55_ld64(m, pos));
        t55_st32(m, f32 + 8u, t55_ld32(m, pos + 8u));

        uint64_t fnf8 = t55_ld64(m, t55_ldp32(m, u19) + 0xf8u);
        c->x[0] = x19;
        c->x[1] = frame;
        c->x[2] = (uint64_t)t55_ld32(m, u19 + 0x284u);
        t55_call(c, fnf8, 0x01155b08ull);
    }
    c->sp = saved_sp;
}

// 81. 0x01034150 (80i, hot_0): ActorColComp::calcP3Impl (SnowBall/Player/Villager P3)
ACNH_HOT void hle_game_01034150(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = t55_ld64(m, t55_ldp32(m, 0x042d0de8u));
    if (x20 == 0ull) return;
    uint64_t x19 = c->x[0];
    uint32_t u19 = (uint32_t)x19;
    if ((t55_ld8(m, u19 + 0x178u) & 1u) == 0u) return;

    uint64_t saved_sp = c->sp;
    uint64_t frame    = saved_sp - 0x30ull;
    uint32_t f32      = (uint32_t)frame;
    c->sp = frame;

    {
        uint64_t p278 = t55_ld64(m, u19 + 0x278u);
        uint64_t fn60 = t55_ld64(m, t55_ldp32(m, (uint32_t)p278) + 0x60u);
        c->x[0] = p278;
        t55_call(c, fn60, 0x0103418cull);
    }
    if (t55_ld8(m, u19 + 0x289u) == 0u) {
        c->sp = saved_sp;
        return;
    }

    c->x[0] = x20 + 8ull;
    c->x[1] = t55_ld64(m, u19 + 0x278u);
    t55_call_hle(c, hle_game_0118d8f0, 0x0118d8f0ull, 0x010341a0ull);

    if ((t55_ld8(m, t55_ldp32(m, u19 + 0x278u) + 0x18u) & 2u) == 0u ||
        t55_ld8(m, u19 + 0x288u) == 0u) {
        c->sp = saved_sp;
        return;
    }
    uint64_t p48 = t55_ld64(m, u19 + 0x48u);
    if (p48 == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t p68  = t55_ld64(m, (uint32_t)p48 + 0x68u);
    uint64_t fne8 = t55_ld64(m, t55_ldp32(m, (uint32_t)p68) + 0xe8u);
    c->x[0] = p68;
    c->x[1] = (uint64_t)t55_ld32(m, u19 + 0x284u);
    t55_call(c, fne8, 0x010341d0ull);
    uint64_t obj = c->x[0];
    if (obj == 0ull) {
        c->sp = saved_sp;
        return;
    }

    uint64_t fn130 = t55_ld64(m, t55_ldp32(m, (uint32_t)obj) + 0x130u);
    c->x[0] = obj;
    t55_call(c, fn130, 0x010341e4ull);
    uint32_t pos = (uint32_t)c->x[0];
    t55_st64(m, f32 + 0u, t55_ld64(m, pos));
    t55_st32(m, f32 + 8u, t55_ld32(m, pos + 8u));

    uint64_t dptr = t55_ld64(m, u19 + 0x278u) + 0x1cull;
    uint32_t dp32 = (uint32_t)dptr;
    float    nx   = t55_ldf32(m, f32 + 0u) + t55_ldf32(m, dp32 + 0u);
    float    ny   = t55_ldf32(m, f32 + 4u) + t55_ldf32(m, dp32 + 4u);
    float    nz   = t55_ldf32(m, f32 + 8u) + t55_ldf32(m, dp32 + 8u);
    t55_stf32(m, f32 + 0u, nx);
    t55_stf32(m, f32 + 4u, ny);
    t55_stf32(m, f32 + 8u, nz);

    if ((t55_f32_to_u32(nx) & 0x7fffffffu) > 0x7f800000u ||
        (t55_f32_to_u32(ny) & 0x7fffffffu) > 0x7f800000u ||
        (t55_f32_to_u32(nz) & 0x7fffffffu) > 0x7f800000u) {
        c->sp = saved_sp;
        return;
    }

    uint64_t p48_2 = t55_ld64(m, u19 + 0x48u);
    if (p48_2 != 0ull) {
        uint64_t pa0 = t55_ld64(m, (uint32_t)p48_2 + 0xa0u);
        if (pa0 != 0ull) {
            c->x[0] = pa0;
            c->x[1] = dptr;
            t55_call_hle(c, hle_game_01154ec0, 0x01154ec0ull, 0x0103426cull);
            c->sp = saved_sp;
            return;
        }
    }

    uint64_t fn128 = t55_ld64(m, t55_ldp32(m, (uint32_t)obj) + 0x128u);
    c->x[0] = obj;
    c->x[1] = frame;
    t55_call(c, fn128, 0x01034290ull);
    c->sp = saved_sp;
}

// 80. 0x01155b20 (1i, hot_0): ActorColComp::calcP3 thunk -> tail direct hle_game_01034150
ACNH_HOT void hle_game_01155b20(Cpu *c) {
    t55_tailcall_hle(c, hle_game_01034150, 0x01034150ull);
}

// ============================================================================
// Registration table (84 PCs)
// ============================================================================
static const GameHotHleEntry g_t55_wave_q13_table[] = {
    // Group 1: Verified 1-insn `ret` no-ops (5)
    { 0x0173b8b0u, hle_game_0173b8b0, "game_0173b8b0_cold_ret_noop" },
    { 0x0173b8c0u, hle_game_0173b8c0, "game_0173b8c0_cold_ret_noop" },
    { 0x02c5ea90u, hle_game_02c5ea90, "game_02c5ea90_cold_ret_noop" },
    { 0x02c6ae80u, hle_game_02c6ae80, "game_02c6ae80_cold_ret_noop" },
    { 0x02129b20u, hle_game_02129b20, "game_02129b20_eui_Screen_ret_noop" },
    // Group 2: eui::ScreenMgr::calcPrePost 7 callees + 6 hot eui::Screen vtable leaves (13)
    { 0x02da4960u, hle_game_02da4960, "game_02da4960_eui_Screen_cleanupWalk" },
    { 0x02ef0990u, hle_game_02ef0990, "game_02ef0990_eui_PauseMgr_thunk" },
    { 0x02da4790u, hle_game_02da4790, "game_02da4790_eui_Screen_activeWalk" },
    { 0x02d98200u, hle_game_02d98200, "game_02d98200_eui_CtrlInput_reset" },
    { 0x02da4a20u, hle_game_02da4a20, "game_02da4a20_eui_Screen_preInputWalk" },
    { 0x02da4b20u, hle_game_02da4b20, "game_02da4b20_eui_Screen_postInputWalk" },
    { 0x02da4c20u, hle_game_02da4c20, "game_02da4c20_eui_Screen_preCalcWalk" },
    { 0x02da5580u, hle_game_02da5580, "game_02da5580_eui_Screen_vt48" },
    { 0x02da55a0u, hle_game_02da55a0, "game_02da55a0_eui_Screen_vt50" },
    { 0x02da55c0u, hle_game_02da55c0, "game_02da55c0_eui_Screen_vt58" },
    { 0x0266eca0u, hle_game_0266eca0, "game_0266eca0_eui_Screen_vtA0" },
    { 0x0266eb30u, hle_game_0266eb30, "game_0266eb30_eui_Screen_vtB8" },
    { 0x0266ebc0u, hle_game_0266ebc0, "game_0266ebc0_eui_Screen_vtC0" },
    // Group 3: WorldEnvMgr slow-chunk HLE pack (5)
    { 0x01756540u, hle_game_01756540, "game_01756540_WorldEnvMgr_calcPalette" },
    { 0x0174d230u, hle_game_0174d230, "game_0174d230_EnvPalette_calc" },
    { 0x01768dc0u, hle_game_01768dc0, "game_01768dc0_ParameterObj_lerp" },
    { 0x01748f20u, hle_game_01748f20, "game_01748f20_WorldEnvMgr_uploadUBO" },
    { 0x01791080u, hle_game_01791080, "game_01791080_SkyRenderer_draw" },
    // Group 4: AppSys & Framework cold leaves (10)
    { 0x0265dd10u, hle_game_0265dd10, "game_0265dd10_AppSys_soundPreCalc" },
    { 0x026511f0u, hle_game_026511f0, "game_026511f0_Sound_setFlagBit0" },
    { 0x01096e40u, hle_game_01096e40, "game_01096e40_AppSys_postCalc" },
    { 0x02056e00u, hle_game_02056e00, "game_02056e00_SoundMgr_postCalc" },
    { 0x01096e70u, hle_game_01096e70, "game_01096e70_AppSys_clockTick" },
    { 0x010cb940u, hle_game_010cb940, "game_010cb940_RumbleMgr_calc" },
    { 0x01ed7a90u, hle_game_01ed7a90, "game_01ed7a90_AppSys_pushDt30Hz" },
    { 0x0297ce80u, hle_game_0297ce80, "game_0297ce80_TaskMgr_beforeCalcThunk" },
    { 0x0297cb30u, hle_game_0297cb30, "game_0297cb30_TaskMgr_beforeCalc" },
    { 0x017a1f40u, hle_game_017a1f40, "game_017a1f40_Stage8_drawListPass" },
    // Group 5: Lp::Net::calc + siblings (3)
    { 0x02c68990u, hle_game_02c68990, "game_02c68990_LpNet_calc" },
    { 0x026d7cc0u, hle_game_026d7cc0, "game_026d7cc0_LpNet_stateCalc" },
    { 0x026c87f0u, hle_game_026c87f0, "game_026c87f0_LpNet_getSingleton" },
    // Group 6: Wave Q15 Eng 4 hot lifted PCs (4)
    { 0x024a09f0u, hle_game_024a09f0, "game_024a09f0_ui2d_ResTexInfo_getSize" },
    { 0x029d1110u, hle_game_029d1110, "game_029d1110_RenderTarget_updateTexView" },
    { 0x014a28f0u, hle_game_014a28f0, "game_014a28f0_FieldObjSubMgr_updateSpawnGrid" },
    { 0x02b451d0u, hle_game_02b451d0, "game_02b451d0_gsys_Layer_setupViewBuffer" },
    // Group 7: Wave Q17 Eng 4 Winter FgActor / SnowCrystal / SnowBall HLEs (29)
    { 0x0148f700u, hle_game_0148f700, "game_0148f700_FgActor_calcP3" },
    { 0x01492bc0u, hle_game_01492bc0, "game_01492bc0_FgActor_markGridDirty" },
    { 0x018be3c0u, hle_game_018be3c0, "game_018be3c0_SnowCrystal_calcP2Thunk" },
    { 0x018be3d0u, hle_game_018be3d0, "game_018be3d0_SnowCrystal_calcP3Thunk" },
    { 0x018bd6f0u, hle_game_018bd6f0, "game_018bd6f0_SnowCrystal_stateCalc" },
    { 0x01197f70u, hle_game_01197f70, "game_01197f70_InsectComp_calcAngleToTarget" },
    { 0x019f4240u, hle_game_019f4240, "game_019f4240_SnowCrystal_checkGridFlag20" },
    { 0x019f4060u, hle_game_019f4060, "game_019f4060_SnowCrystal_calcTurnSpeed" },
    { 0x019efd50u, hle_game_019efd50, "game_019efd50_SnowCrystal_calcOscOffset" },
    { 0x019f3fd0u, hle_game_019f3fd0, "game_019f3fd0_SnowCrystal_dampFloatInit" },
    { 0x02eff3d0u, hle_game_02eff3d0, "game_02eff3d0_seadMath_dampFloat" },
    { 0x01886d40u, hle_game_01886d40, "game_01886d40_InsectMoveBase_approachHeight" },
    { 0x019f40d0u, hle_game_019f40d0, "game_019f40d0_SnowCrystal_getGroundHeight" },
    { 0x019f1a20u, hle_game_019f1a20, "game_019f1a20_SnowCrystal_getConst10" },
    { 0x019f4230u, hle_game_019f4230, "game_019f4230_SnowCrystal_getWaterHeightThunk" },
    { 0x018a49c0u, hle_game_018a49c0, "game_018a49c0_InsectMoveBase_scaleSpeedByDist" },
    { 0x018bdd80u, hle_game_018bdd80, "game_018bdd80_SnowCrystal_updateAltitude" },
    { 0x018d92a0u, hle_game_018d92a0, "game_018d92a0_InsectMoveBase_isWithinGoalDist" },
    { 0x01197d40u, hle_game_01197d40, "game_01197d40_InsectComp_calcDistSqXZ" },
    { 0x01d66580u, hle_game_01d66580, "game_01d66580_ObjectSnowBallActor_calcP1" },
    { 0x01d66de0u, hle_game_01d66de0, "game_01d66de0_ObjectSnowBallActor_checkSnowmanMerge" },
    { 0x01d67220u, hle_game_01d67220, "game_01d67220_ObjectSnowBallActor_updateSlopeAndRoll" },
    { 0x01d67fe0u, hle_game_01d67fe0, "game_01d67fe0_ObjectSnowBallActor_checkWaterBridgeWall" },
    { 0x0101c7c0u, hle_game_0101c7c0, "game_0101c7c0_Angle_fromPitchDiff" },
    { 0x01029ae0u, hle_game_01029ae0, "game_01029ae0_Actor_getStateMachinePtr" },
    { 0x01029ac0u, hle_game_01029ac0, "game_01029ac0_Actor_getStateMachinePtr2" },
    { 0x01e77570u, hle_game_01e77570, "game_01e77570_GetActivePlayerPosPtr" },
    { 0x01e71010u, hle_game_01e71010, "game_01e71010_GetPlayerRadius" },
    { 0x01e788b0u, hle_game_01e788b0, "game_01e788b0_IsNotActivePlayerFlag" },
    // Group 8: Wave R3 Eng 8 — SnowBall P2/P3, [p1-sm-top] #1 SM, HumanPartsTool & ActorCol P2/P3 (15)
    { 0x01d685a0u, hle_game_01d685a0, "game_01d685a0_ObjectSnowBallActor_calcP3" },
    { 0x01d68590u, hle_game_01d68590, "game_01d68590_ObjectSnowBallActor_calcP2" },
    { 0x017fab70u, hle_game_017fab70, "game_017fab70_HumanPartsTool_smExec_noop" },
    { 0x017fab60u, hle_game_017fab60, "game_017fab60_HumanPartsTool_smEnter_noop" },
    { 0x017fab80u, hle_game_017fab80, "game_017fab80_HumanPartsTool_smLeave_noop" },
    { 0x017faf80u, hle_game_017faf80, "game_017faf80_HumanPartsTool_vt128_noop" },
    { 0x017faf90u, hle_game_017faf90, "game_017faf90_HumanPartsTool_vt130_noop" },
    { 0x017faa60u, hle_game_017faa60, "game_017faa60_HumanPartsTool_calcPhase1" },
    { 0x017faaa0u, hle_game_017faaa0, "game_017faaa0_HumanPartsTool_calcPhase3" },
    { 0x017fabb0u, hle_game_017fabb0, "game_017fabb0_EquipItem_setScale" },
    { 0x01155b20u, hle_game_01155b20, "game_01155b20_ActorColComp_calcP3Thunk" },
    { 0x01034150u, hle_game_01034150, "game_01034150_ActorColComp_calcP3Impl" },
    { 0x01155ab0u, hle_game_01155ab0, "game_01155ab0_ActorColComp_calcP2" },
    { 0x010342a0u, hle_game_010342a0, "game_010342a0_ActorColComp_getXformTarget" },
    { 0x01154ec0u, hle_game_01154ec0, "game_01154ec0_ActorMoveComp_setPushbackDelta" },
};

const GameHotHleEntry *game_hot_hle_t55_wave_q13_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t55_wave_q13_table) / sizeof(g_t55_wave_q13_table[0]));
    }
    return g_t55_wave_q13_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t55_wave_q13_register(void) {
#define T55_CACHE_NVN(name) \
    do { \
        HostFn _fn        = nvn_lookup_proc(#name); \
        s_t55_va_##name   = (_fn != NULL) ? (uint32_t)hle_register(#name, _fn) : 0u; \
        s_t55_slot_##name = 0u; \
    } while (0);
    T55_NVN_PROCS(T55_CACHE_NVN)
#undef T55_CACHE_NVN

    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t55_wave_q13_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}
#endif
