// Toggleable Automated Gameplay Bot for Animal Crossing: New Horizons (acnh-wiiu).
// STRICTLY OFF by default:
//   - Host runner (build/acnh_host): enabled only when env var ACNH_BOT=1 (non-zero).
//   - Wii U / Cemu (acnh.rpx):       enabled only when /vol/external01/acnh_bot.txt exists (and != '0').
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Lifecycle & toggle query (safe to call from any thread; idempotent)
void        acnh_bot_init(void);
bool        acnh_bot_enabled(void);
const char *acnh_bot_phase_name(void);
bool        acnh_bot_should_dump_watermarks(void);

// State-observer hooks (no-ops when bot is disabled)
void        acnh_bot_on_present(uint64_t frame, uint32_t frame_draws);
void        acnh_bot_on_eventflow(const char *ev_name);
void        acnh_bot_on_stage_change(const char *stage_name);
void        acnh_bot_on_heap_create(const char *heap_name, uint64_t req_bytes);
void        acnh_bot_on_player_heap(uint64_t heap_ga);
void        acnh_bot_on_npc_heap(uint64_t heap_ga);
void        acnh_bot_set_save_ptrs(uint64_t main_ptr, uint64_t pers_ptr);

// Synthetic controller & touch injection (no-ops when bot is disabled)
void        acnh_bot_apply_npad(uint64_t *buttons, int32_t *lx, int32_t *ly,
                                int32_t *rx, int32_t *ry);
void        acnh_bot_apply_touch(bool *down, int32_t *x, int32_t *y);

#ifdef __cplusplus
}
#endif
