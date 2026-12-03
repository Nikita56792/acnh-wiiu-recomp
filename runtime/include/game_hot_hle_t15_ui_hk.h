// Native C HLE implementations of Tier-15 (Wave 20) nn::ui2d + Havok/Phive + aal Worker hotspots:
//
// Group A — nn::ui2d Core-1 & eui Worker Cluster:
//   - 0x0292f060: nn::ui2d::Pane::CalculateMtx           (pure leaf, 3 rotation modes, native BE float math)
//   - 0x0292a500: nn::ui2d::Material::CalculateColors    (pure leaf + rare tail-calls 0x0292b950/0x0292bf40)
//   - 0x0292a1c0: nn::ui2d::Material::CalculateTexCoords (inline UV SRT + memset elision + tail-call 0x0292a8e0)
//   - 0x02929e10: nn::ui2d::Material::SetupConstantBuffer (direct C calls to 0x0292a1c0 & 0x0292a500 + inlined 0x02916e60/0x0294a180)
//
// Group B — Havok / Phive Cluster:
//   - 0x0311cc80: Havok cloth inverse-transpose matrix loop (inlined 0x02fcbfd0 + 0x0301aeb0, zero per-iter dispatch)
//   - 0x02f57ac0: phive skeleton bone-transform getter    (direct C tail-call to hle_game_02f57b20)
//
// Group C — aal / Audio Worker Cluster:
//   - 0x02b87da0: aal param combine                       (pure leaf, elides no-op 0x02b82140)
//   - 0x02b91690: aal::System::calcAudioFrame             (direct C calls to 0x02b92ad0/0x02b91780 + inlined 0x02b92b40/0x02b92b90)
//   - 0x02b91780: aal::drainCmdQueue                      (inline memmove, elides no-op 0x02b92be0/0x02b92bf0)
//   - 0x02b92ad0: aal elapsed audio frame updater         (uses out-of-line lda64/stl64/stl32)
//   - 0x02bd5320: aal sound priority comparator           (inlined 0x02b89ee0 fast-path)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. or __atomic_*_8 emitted in this TU,
// and Unicorn AArch64 0-ULP bit-exact differential verified across all 11 functions.
#pragma once
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T15_UI_HK_ADDRS \
    0x0292f060u, 0x0292a500u, 0x0292a1c0u, 0x02929e10u, \
    0x0311cc80u, 0x02f57ac0u, \
    0x02b87da0u, 0x02b91690u, 0x02b91780u, 0x02b92ad0u, 0x02bd5320u

// Exported table & count for integrator registration.
extern const GameHotHleEntry g_game_hot_hle_t15_ui_hk_table[];
extern const uint32_t        g_game_hot_hle_t15_ui_hk_count;

// Returns static table of all Tier-15 nn::ui2d + Havok/Phive + aal HLE entries.
const GameHotHleEntry *game_hot_hle_t15_ui_hk_entries(uint32_t *out_count);

// Registers all Tier-15 HLEs via hle_override().
void game_hot_hle_t15_ui_hk_register(void);

// ---- Group A: nn::ui2d
void hle_game_0292f060(Cpu *c);
void hle_game_0292a500(Cpu *c);
void hle_game_0292a1c0(Cpu *c);
void hle_game_02929e10(Cpu *c);

// ---- Group B: Havok / Phive
void hle_game_0311cc80(Cpu *c);
void hle_game_02f57ac0(Cpu *c);

// ---- Group C: aal / Audio Worker
void hle_game_02b87da0(Cpu *c);
void hle_game_02b91690(Cpu *c);
void hle_game_02b91780(Cpu *c);
void hle_game_02b92ad0(Cpu *c);
void hle_game_02bd5320(Cpu *c);

#ifdef __cplusplus
}
#endif
