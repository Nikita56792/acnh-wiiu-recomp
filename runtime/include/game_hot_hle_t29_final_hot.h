// Native C HLE implementations of Tier-29 (W30) ACNH v1.0.0 Final Outdoor Island
// Hotspot HLE Pack — 14 registered PCs:
//
//   Group A — gsys::ModelScene::drawView (6.65% incl = 2.9 ms/f on Title & Island) + 6 direct callees:
//    1. 0x02af14d0: gsys::ModelScene::drawView (101i, 6.65% incl — inlines 0x02ade800 & 0x02ade820,
//                   direct native calls to 02b1d9e0 / 02affd70 / 02b25fe0 / 02b193c0 / 02b1afb0 / 02b1ea30)
//    2. 0x02affd70: gsys::ModelScene::isShadowDepthReady (23i — inlines 0x02b08c20, pure 0-call leaf)
//    3. 0x02b193c0: gsys::ModelScene::drawVfxOrPost (11i — conditional tail-call to 0x02a7a290)
//    4. 0x02b1d9e0: gsys::ModelScene::drawShadowDepth (40i — shadow depth pass loop)
//    5. 0x02b1ea30: gsys::ModelScene::drawEnvPost (55i — ldarb-free guard + conditional tail-call 0x02b205a0)
//    6. 0x02b1afb0: gsys::ModelScene::drawBatch (88i — direct weak C call to hle_game_029a6380)
//    7. 0x02b25fe0: gsys::ModelScene::drawShadowCaster (90i — 6 FP bounds checks + caster pass)
//
//   Group B — P3 grp #4 singleton (0.18-0.28 ms/f on Title & Island) + leaf callee:
//    8. 0x010d6e30: Actor::syncParentVisFlag (49i — direct weak C hle_game_0103fef0, skips 2x 0x01040040
//                   no-op, direct native call to hle_game_01045ad0)
//    9. 0x01045ad0: ModelComponent::setPartBit40All (64i — inlines 0x0175e230, pure 0-call leaf)
//
//   Group C — Player/Human Sub-Chain (w28_prof top incl: 2.80% + 2.69% + 2.00%):
//   10. 0x01da7ef0: Player::updateAction (251i, 2.80% incl — direct native hle_game_01dabc30)
//   11. 0x01dabc30: Player::tryStartInteraction (284i, 2.69% incl — direct native 2x hle_game_01e13cc0)
//   12. 0x01e13cc0: Player::tryStartClimbOrJump (196i, 2.00% incl — direct weak C hle_game_01da3fc0 & 01da4020)
//
//   Group D — Remaining Top Island Rendering/World Hotspots:
//   13. 0x017493b0: WorldField::updateEnvUBO (443i, 0.39% self Island — eliminates 4 ldarb barriers)
//   14. 0x02b23f30: gsys::ModelSceneShadow::calcView (494i, 0.30% self — direct weak C hle_game_01058f00 &
//                   hle_game_029a6c70, skips 0x029a6c50 no-op, eliminates ldarb barrier)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// ZERO 64-bit atomics, ZERO __thread/TLS, pure replacement HLEs (ZERO own-PC fallback),
// and Unicorn AArch64 0-ULP bit-exact differential verified across ALL 14 PCs.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T29_FINAL_HOT_ADDRS \
    0x02af14d0u, 0x02affd70u, 0x02b193c0u, 0x02b1d9e0u, \
    0x02b1ea30u, 0x02b1afb0u, 0x02b25fe0u, 0x010d6e30u, \
    0x01045ad0u, 0x01da7ef0u, 0x01dabc30u, 0x01e13cc0u, \
    0x017493b0u, 0x02b23f30u

// Exported static table & count of all Tier-29 Final Outdoor Island Hotspot HLE entries.
extern const GameHotHleEntry g_game_hot_hle_t29_final_hot_table[];
extern const uint32_t        g_game_hot_hle_t29_final_hot_count;

// Returns static table of all Tier-29 Final Outdoor Island Hotspot HLE entries.
const GameHotHleEntry *game_hot_hle_t29_final_hot_entries(uint32_t *out_count);

// Registers all Tier-29 Final Outdoor Island Hotspot HLEs via hle_override().
void game_hot_hle_t29_final_hot_register(void);

// Tier-29 Final Outdoor Island Hotspot HLE functions
void hle_game_02af14d0(Cpu *c);
void hle_game_02affd70(Cpu *c);
void hle_game_02b193c0(Cpu *c);
void hle_game_02b1d9e0(Cpu *c);
void hle_game_02b1ea30(Cpu *c);
void hle_game_02b1afb0(Cpu *c);
void hle_game_02b25fe0(Cpu *c);
void hle_game_010d6e30(Cpu *c);
void hle_game_01045ad0(Cpu *c);
void hle_game_01da7ef0(Cpu *c);
void hle_game_01dabc30(Cpu *c);
void hle_game_01e13cc0(Cpu *c);
void hle_game_017493b0(Cpu *c);
void hle_game_02b23f30(Cpu *c);

#ifdef __cplusplus
}
#endif
