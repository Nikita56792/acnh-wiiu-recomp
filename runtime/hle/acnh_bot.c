// Toggleable State-Observing Gameplay Bot for Animal Crossing: New Horizons (acnh-wiiu).
// Drives Cold Boot -> Title / Airport Registration Counter (Timmy & Tommy) ->
// Name (in-game UISwkb) / Birthday (DateInput) / Appearance (CharaMake) / Hemisphere /
// 4-Island Selection (CharaMakeMap) -> Opening Movie -> Island Landing & Arrival ->
// Tom Nook Orientation -> Tent Placement -> Campfire (Island Name) -> K.K. Dream ->
// Day 1 Free Island Roaming + Save verification.
//
// STRICTLY OFF by default unless:
//   - Non-Wii U host: ACNH_BOT=1 (or any non-'0' value) in environment
//   - Wii U / Cemu:   /vol/external01/acnh_bot.txt exists and does not begin with '0'
#include "acnh_bot.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_mem.h"
#include "rt.h"
#include "wiiu_platform.h"

// Switch Npad button bit positions (must match input_wiiu.c)
enum {
    BOT_BTN_A      = 0,
    BOT_BTN_B      = 1,
    BOT_BTN_X      = 2,
    BOT_BTN_Y      = 3,
    BOT_BTN_L      = 6,
    BOT_BTN_R      = 7,
    BOT_BTN_ZL     = 8,
    BOT_BTN_ZR     = 9,
    BOT_BTN_PLUS   = 10,
    BOT_BTN_MINUS  = 11,
    BOT_BTN_LEFT   = 12,
    BOT_BTN_UP     = 13,
    BOT_BTN_RIGHT  = 14,
    BOT_BTN_DOWN   = 15,
};

#define BTN_MASK(b) (1ull << (b))

typedef enum {
    PHASE_BOOT_WAIT = 0,
    PHASE_TITLE_SCREEN,
    PHASE_AIRPORT_REG,
    PHASE_MOVIE_AND_LANDING,
    PHASE_ISLAND_ARRIVAL,
    PHASE_ISLAND_ORIENTATION,
    PHASE_TENT_PLACEMENT,
    PHASE_CAMPFIRE_AND_TKK,
    PHASE_DAY1_FREE_ROAM,
    PHASE_SAVE_AND_EXIT,
    PHASE_DONE
} BotPhase;

typedef enum {
    UI_NONE = 0,
    UI_SWKBD,
    UI_DATE,
    UI_CHARAMAKE,
    UI_MAP_SELECT
} BotUiOverlay;

typedef struct {
    bool         inited;
    bool         enabled;
    BotPhase     phase;
    BotUiOverlay ui_overlay;
    uint64_t     frame;
    uint32_t     last_draws;
    uint64_t     phase_start_frame;
    uint64_t     ui_start_frame;
    uint64_t     last_ev_frame;
    uint32_t     scene_count;
    uint32_t     ev_count;
    uint32_t     swkbd_count;
    bool         saw_airport_board;
    bool         saw_main_field;
    bool         saw_campfire;
    bool         saw_tkk_dream;
    bool         saw_day1_free;
    bool         saw_save_close;
    bool         want_wm_dump;
    char         last_ev[96];
    char         last_layout[96];
    uint64_t     player_heap_ga;
    uint64_t     player_actor_ga;
    uint64_t     npc_heaps[16];
    uint64_t     npc_actors[16];
    bool         npc_visited[16];
    uint32_t     npc_count;
    uint32_t     npc_visit_idx;
    uint32_t     active_target_npc;
    uint64_t     npc_visit_start;
    uint64_t     save_main_ptr;
    uint64_t     save_pers_ptr;
    uint64_t     field_grid_ga;
    bool         got_tent_kit;
    bool         placed_player_tent;
    bool         talked_an;
    bool         talked_ha;
    bool         saw_housing_kit_ev;
    bool         saw_orientation3;
    bool         started_campfire_quest;
    bool         talked_rco_post_campfire;
    bool         dumped_field_items;
    float        player_tent_x;
    float        player_tent_z;
    float        last_px;
    float        last_pz;
    uint32_t     picked_branches;
    uint32_t     picked_fruits;
    int32_t      tgt_tile_x;
    int32_t      tgt_tile_z;
    uint16_t     tgt_tile_id;
    uint64_t     tgt_tile_start;
    uint32_t     bl_tiles[128];
    uint32_t     bl_count;
    float        last_check_x;
    float        last_check_z;
    uint64_t     last_check_frame;
    uint32_t     stuck_count;
    bool         prev_ev_active;
    uint32_t     tent_spot_idx;
    uint64_t     tent_try_start;
    bool         tent_trying_place;
    uint64_t     campfire_free_start;
    uint64_t     tent_indoor_start;
    uint64_t     campbed_placed_frame;
    float        campbed_x;
    float        campbed_z;
    bool         in_player_tent;
    bool         placed_campbed;
    uint64_t     day1_roam_start;
    uint64_t     day1_outdoor_free_start;
    bool         day1_roam_started;
    bool         day1_saw_rco_outdoor;
    float        day1_start_x;
    float        day1_start_z;
    // Active synthetic input state (published every present frame)
    uint64_t     out_buttons;
    int32_t      out_lx;
    int32_t      out_ly;
    int32_t      out_rx;
    int32_t      out_ry;
    bool         out_touch_down;
    int32_t      out_touch_x;
    int32_t      out_touch_y;
    WiiuMutex   *lock;
} AcnhBotState;

static AcnhBotState g_bot;

static const char *phase_to_str(BotPhase p) {
    switch (p) {
    case PHASE_BOOT_WAIT:          return "BOOT_WAIT";
    case PHASE_TITLE_SCREEN:       return "TITLE_SCREEN";
    case PHASE_AIRPORT_REG:        return "AIRPORT_REG";
    case PHASE_MOVIE_AND_LANDING:  return "MOVIE_AND_LANDING";
    case PHASE_ISLAND_ARRIVAL:     return "ISLAND_ARRIVAL";
    case PHASE_ISLAND_ORIENTATION: return "ISLAND_ORIENTATION";
    case PHASE_TENT_PLACEMENT:     return "TENT_PLACEMENT";
    case PHASE_CAMPFIRE_AND_TKK:   return "CAMPFIRE_AND_TKK";
    case PHASE_DAY1_FREE_ROAM:     return "DAY1_FREE_ROAM";
    case PHASE_SAVE_AND_EXIT:      return "SAVE_AND_EXIT";
    case PHASE_DONE:               return "DONE";
    default:                       return "UNKNOWN";
    }
}

static void set_phase_locked(BotPhase next, const char *reason) {
    if (g_bot.phase == next) return;
    LOG("[bot] PHASE %s -> %s at frame=%llu (draws=%u, scene=%u, reason=%s)\n",
        phase_to_str(g_bot.phase), phase_to_str(next),
        (unsigned long long)g_bot.frame, (unsigned)g_bot.last_draws,
        (unsigned)g_bot.scene_count, reason ? reason : "?");
    g_bot.phase = next;
    g_bot.phase_start_frame = g_bot.frame;
    g_bot.ui_overlay = UI_NONE;
    g_bot.want_wm_dump = true;
}

static void set_ui_locked(BotUiOverlay ui, const char *tag) {
    if (g_bot.ui_overlay == ui) return;
    g_bot.ui_overlay = ui;
    g_bot.ui_start_frame = g_bot.frame;
    LOG("[bot] UI overlay -> %d (%s) at frame=%llu (phase=%s)\n",
        (int)ui, tag ? tag : "?", (unsigned long long)g_bot.frame,
        phase_to_str(g_bot.phase));
}

void acnh_bot_init(void) {
    if (g_bot.inited) return;
    g_bot.inited = true;
    g_bot.lock = wiiu_mutex_create();

    bool enable = false;
#ifdef __WIIU__
    FILE *f = fopen("/vol/external01/acnh_bot.txt", "rb");
    if (f) {
        int ch = fgetc(f);
        fclose(f);
        if (ch != '0') enable = true;
    }
#else
    const char *env = getenv("ACNH_BOT");
    if (env && env[0] != '\0' && env[0] != '0') {
        enable = true;
    }
#endif
    g_bot.enabled = enable;
    if (enable) {
        LOG("[bot] ACNH Automated Gameplay Bot ENABLED (phase=%s)\n",
            phase_to_str(g_bot.phase));
    }
}

bool acnh_bot_enabled(void) {
    if (!g_bot.inited) acnh_bot_init();
    return g_bot.enabled;
}

const char *acnh_bot_phase_name(void) {
    return phase_to_str(g_bot.phase);
}

bool acnh_bot_should_dump_watermarks(void) {
    if (!g_bot.enabled || !g_bot.want_wm_dump) return false;
    g_bot.want_wm_dump = false;
    return true;
}

// ============================================================================
// State Observers (called from loader.c EventFlow & ExpHeap hooks)
// ============================================================================
void acnh_bot_on_eventflow(const char *ev_name) {
    if (!g_bot.enabled || !ev_name || !ev_name[0]) return;
    wiiu_mutex_lock(g_bot.lock);
    g_bot.ev_count++;
    g_bot.last_ev_frame = g_bot.frame;
    snprintf(g_bot.last_ev, sizeof(g_bot.last_ev), "%s", ev_name);
    LOG("[bot-ev] #%u f=%llu phase=%s ev='%s'\n",
        (unsigned)g_bot.ev_count, (unsigned long long)g_bot.frame,
        phase_to_str(g_bot.phase), ev_name);

    if (strstr(ev_name, "System_Title") != NULL) {
        if (g_bot.saw_save_close) {
            LOG("[bot] MILESTONE: ISLAND SAVED & RETURNED TO TITLE SCREEN!\n");
            set_phase_locked(PHASE_DONE, "save complete -> System_Title");
        } else if (g_bot.phase == PHASE_BOOT_WAIT) {
            set_phase_locked(PHASE_TITLE_SCREEN, ev_name);
        }
    } else if (strstr(ev_name, "Prologue1_Charactermaking") != NULL ||
               strstr(ev_name, "Prologue1_Areacheck") != NULL) {
        set_phase_locked(PHASE_AIRPORT_REG, ev_name);
    } else if (strstr(ev_name, "Prologue_DemoLanding") != NULL ||
               strstr(ev_name, "Demo_MainFieldLanding") != NULL ||
               strstr(ev_name, "Prologue2_Arrival") != NULL ||
               strstr(ev_name, "Prologue3_Arrival") != NULL) {
        set_phase_locked(PHASE_ISLAND_ARRIVAL, ev_name);
    } else if (strstr(ev_name, "Prologue3_Orientation") != NULL) {
        if (g_bot.phase < PHASE_ISLAND_ORIENTATION) {
            set_phase_locked(PHASE_ISLAND_ORIENTATION, ev_name);
        }
    } else if (strstr(ev_name, "Prologue4_Orientation2_RcmRct") != NULL) {
        g_bot.got_tent_kit = true;
        if (g_bot.phase < PHASE_TENT_PLACEMENT) {
            set_phase_locked(PHASE_TENT_PLACEMENT, ev_name);
        }
    } else if (strstr(ev_name, "Player_HousingKit") != NULL) {
        g_bot.saw_housing_kit_ev = true;
    } else if (strstr(ev_name, "Player_Demo_HousingFinish") != NULL) {
        g_bot.placed_player_tent = true;
        g_bot.tent_trying_place = false;
        g_bot.npc_visit_start = g_bot.frame;
        if (g_bot.player_tent_x == 0.0f && g_bot.last_px > 10.0f) {
            g_bot.player_tent_x = g_bot.last_px;
            g_bot.player_tent_z = g_bot.last_pz;
        }
        LOG("[bot] MILESTONE: Player Tent BUILT at (%.1f, %.1f)! (%s)\n",
            g_bot.player_tent_x, g_bot.player_tent_z, ev_name);
    } else if (strstr(ev_name, "Prologue4_Orientation2_AN") != NULL) {
        g_bot.talked_an = true;
        if (g_bot.active_target_npc < 16u) g_bot.npc_visited[g_bot.active_target_npc] = true;
        LOG("[bot] MILESTONE: Villager AN Tent BUILT! (%s)\n", ev_name);
    } else if (strstr(ev_name, "Prologue4_Orientation2_HA") != NULL) {
        g_bot.talked_ha = true;
        if (g_bot.active_target_npc < 16u) g_bot.npc_visited[g_bot.active_target_npc] = true;
        LOG("[bot] MILESTONE: Villager HA Tent BUILT! (%s)\n", ev_name);
    } else if (strstr(ev_name, "Prologue4_Orientation3") != NULL) {
        g_bot.saw_orientation3 = true;
        LOG("[bot] MILESTONE: Tom Nook Orientation3 (Campfire Prep) STARTED! (%s)\n", ev_name);
        if (g_bot.phase < PHASE_TENT_PLACEMENT) {
            set_phase_locked(PHASE_TENT_PLACEMENT, ev_name);
        }
    } else if (strstr(ev_name, "Prologue_Rco.bfevfl") != NULL ||
               strcmp(ev_name, "Tutorials_Prologue_Rco") == 0) {
        if (g_bot.saw_campfire && !g_bot.talked_rco_post_campfire) {
            g_bot.talked_rco_post_campfire = true;
            LOG("[bot] MILESTONE: Post-Campfire Tom Nook talk (AllowPcTentEntering)! (%s)\n", ev_name);
        } else if (g_bot.saw_orientation3 && !g_bot.started_campfire_quest) {
            g_bot.started_campfire_quest = true;
            LOG("[bot] MILESTONE: Campfire Quest ACCEPTED from Tom Nook! (%s)\n", ev_name);
        }
        if (g_bot.phase < PHASE_TENT_PLACEMENT) {
            set_phase_locked(PHASE_TENT_PLACEMENT, ev_name);
        }
    } else if (strstr(ev_name, "Prologue4_Orientation") != NULL) {
        if (g_bot.phase < PHASE_TENT_PLACEMENT) {
            set_phase_locked(PHASE_TENT_PLACEMENT, ev_name);
        }
    } else if (strstr(ev_name, "Prologue5_Campfire") != NULL) {
        g_bot.saw_campfire = true;
        set_phase_locked(PHASE_CAMPFIRE_AND_TKK, ev_name);
    } else if (strstr(ev_name, "Prologue_Tkk") != NULL ||
               strstr(ev_name, "Ftr_Campbed") != NULL) {
        g_bot.saw_tkk_dream = true;
        set_phase_locked(PHASE_CAMPFIRE_AND_TKK, ev_name);
    } else if (strstr(ev_name, "PrologueNextDay") != NULL ||
               strstr(ev_name, "1P_LifeStart") != NULL ||
               strstr(ev_name, "Player_StartGamePhoneCall") != NULL ||
               ((strstr(ev_name, "Demo_PublicAnnouncement") != NULL ||
                 strstr(ev_name, "StartMainGame") != NULL) &&
                (g_bot.saw_campfire || g_bot.saw_tkk_dream))) {
        g_bot.saw_day1_free = true;
        if (g_bot.phase < PHASE_DAY1_FREE_ROAM) {
            set_phase_locked(PHASE_DAY1_FREE_ROAM, ev_name);
        }
    } else if (strstr(ev_name, "System_SaveGameClose") != NULL) {
        g_bot.saw_save_close = true;
        set_phase_locked(PHASE_SAVE_AND_EXIT, ev_name);
    }
    wiiu_mutex_unlock(g_bot.lock);
}

void acnh_bot_on_heap_create(const char *nm, uint64_t req_bytes) {
    (void)req_bytes;
    if (!g_bot.enabled || !nm || !nm[0]) return;
    wiiu_mutex_lock(g_bot.lock);

    if (strcmp(nm, "Scene") == 0) {
        g_bot.scene_count++;
        g_bot.ui_overlay = UI_NONE;
        g_bot.player_heap_ga = 0;
        g_bot.player_actor_ga = 0;
        g_bot.npc_count = 0;
        g_bot.npc_visit_idx = 0;
        g_bot.stuck_count = 0;
        LOG("[bot-scene] Scene #%u created at frame=%llu (phase=%s, draws=%u)\n",
            (unsigned)g_bot.scene_count, (unsigned long long)g_bot.frame,
            phase_to_str(g_bot.phase), (unsigned)g_bot.last_draws);
        if (g_bot.scene_count >= 4u) {
            g_bot.want_wm_dump = true;
        }
        // If we were in AIRPORT_REG and a brand new Scene just loaded, we left the airport!
        if (g_bot.phase == PHASE_AIRPORT_REG && g_bot.frame > g_bot.phase_start_frame + 60u) {
            set_phase_locked(PHASE_MOVIE_AND_LANDING, "Scene transition after Airport");
        }
    } else if (strcmp(nm, "ObjectTourCounterDemoSignBoard") == 0) {
        g_bot.saw_airport_board = true;
        set_phase_locked(PHASE_AIRPORT_REG, nm);
    } else if (strncmp(nm, "Layout/", 7) == 0) {
        snprintf(g_bot.last_layout, sizeof(g_bot.last_layout), "%s", nm);
        LOG("[bot-ui] f=%llu phase=%s layout='%s'\n",
            (unsigned long long)g_bot.frame, phase_to_str(g_bot.phase), nm);
        if (strstr(nm, "Swkbd") != NULL) {
            if (g_bot.phase >= PHASE_AIRPORT_REG) {
                g_bot.swkbd_count++;
                set_ui_locked(UI_SWKBD, nm);
            }
        } else if (strstr(nm, "DateInput") != NULL || strstr(nm, "Birthday") != NULL) {
            set_ui_locked(UI_DATE, nm);
        } else if (strstr(nm, "CharaMakeMap") != NULL) {
            set_ui_locked(UI_MAP_SELECT, nm);
        } else if (strstr(nm, "CharaMake") != NULL && strstr(nm, "BG") == NULL) {
            set_ui_locked(UI_CHARAMAKE, nm);
        }
    } else if (strstr(nm, "MovieMgr") != NULL) {
        LOG("[bot-ui] f=%llu phase=%s movie_heap='%s'\n",
            (unsigned long long)g_bot.frame, phase_to_str(g_bot.phase), nm);
        if (g_bot.phase <= PHASE_AIRPORT_REG) {
            set_phase_locked(PHASE_MOVIE_AND_LANDING, nm);
        }
    } else if (strstr(nm, "MainField") != NULL || strcmp(nm, "Player") == 0 ||
               strstr(nm, "Tent") != NULL || strstr(nm, "Campfire") != NULL ||
               strstr(nm, "Campbed") != NULL ||
               strstr(nm, "Airport") != NULL || strstr(nm, "Airplane") != NULL) {
        LOG("[bot-actor] f=%llu phase=%s heap='%s'\n",
            (unsigned long long)g_bot.frame, phase_to_str(g_bot.phase), nm);
        if (strstr(nm, "MainField") != NULL) {
            g_bot.saw_main_field = true;
        }
        if (strstr(nm, "Campbed") != NULL) {
            if (!g_bot.placed_campbed) {
                g_bot.placed_campbed = true;
                g_bot.campbed_placed_frame = g_bot.frame;
                g_bot.campbed_x = (g_bot.last_px > 100.0f && g_bot.last_px < 220.0f) ? g_bot.last_px : 159.0f;
                g_bot.campbed_z = (g_bot.last_pz > 100.0f && g_bot.last_pz < 220.0f) ? (g_bot.last_pz - 8.0f) : 163.0f;
                LOG("[bot] MILESTONE: FtrCampbed PLACED inside Player Tent near (%.1f, %.1f)! (%s)\n",
                    g_bot.campbed_x, g_bot.campbed_z, nm);
            }
        }
    }

    wiiu_mutex_unlock(g_bot.lock);
}

// ============================================================================
// Pulsed Input Helpers (edge-triggered, never permanently stuck held)
// ============================================================================
static inline bool pulse_window(uint64_t t, uint64_t period, uint64_t start, uint64_t dur) {
    uint64_t m = t % period;
    return (m >= start && m < start + dur);
}

void acnh_bot_set_save_ptrs(uint64_t main_ptr, uint64_t pers_ptr) {
    if (!g_bot.enabled) return;
    wiiu_mutex_lock(g_bot.lock);
    if (main_ptr) g_bot.save_main_ptr = main_ptr;
    if (pers_ptr) g_bot.save_pers_ptr = pers_ptr;
    wiiu_mutex_unlock(g_bot.lock);
}

static bool is_dropped_fruit_id(uint16_t id) {
    return (id == 2213u || id == 2214u || id == 2285u || id == 2286u || id == 2287u);
}

static bool is_fruit_tree_id(uint16_t id) {
    // Exact FgMainParam.bcsv IDs: Apple=60001, Orange=60002, Pear=60104, Cherry=60105, Peach=60106
    return (id == 60001u || id == 60002u || id == 60104u || id == 60105u || id == 60106u);
}

static bool is_shakeable_tree_id(uint16_t id) {
    // Oak4=60000, Cedar4=60009, plus all 5 native fruit trees
    return is_fruit_tree_id(id) || id == 60000u || id == 60009u;
}

static uint16_t field_grid_get(uint32_t tx, uint32_t tz) {
    if (g_bot.field_grid_ga < GUEST_LO || tx >= 224u || tz >= 192u) return 0xFFFEu;
    uint64_t a = g_bot.field_grid_ga + ((uint64_t)tx * 192ull + (uint64_t)tz) * 8ull;
    if (a + 8ull > GUEST_HI) return 0xFFFEu;
    return g_ld16(a);
}

static bool tile_is_blacklisted(uint32_t tx, uint32_t tz) {
    uint32_t key = (tx << 16) | tz;
    for (uint32_t i = 0; i < g_bot.bl_count; i++) {
        if (g_bot.bl_tiles[i] == key) return true;
    }
    return false;
}

static void tile_blacklist(uint32_t tx, uint32_t tz) {
    uint32_t key = (tx << 16) | tz;
    if (tile_is_blacklisted(tx, tz)) return;
    if (g_bot.bl_count < 128u) g_bot.bl_tiles[g_bot.bl_count++] = key;
}

// Exact SaveMain FieldItemLayer1 verified from f_1f74010 (+0x108 header) + f_1f5af30 (+0x2017f4) = +0x2018FC:
// 224 columns x 192 rows x 8 bytes = 0x54000 bytes (5.0 world units per half-tile, origin at 160.0).
static void bot_scan_field_grid_once(float px, float pz, float plx, float plz) {
    if (g_bot.dumped_field_items || g_bot.save_main_ptr < GUEST_LO) return;
    uint64_t grid = g_bot.save_main_ptr + 0x2018fcull;
    if (grid + 0xa8000ull > GUEST_HI) return;
    g_bot.dumped_field_items = true;
    g_bot.field_grid_ga = grid;
    g_bot.tgt_tile_x = -1;
    g_bot.tgt_tile_z = -1;
    g_bot.tgt_tile_id = 0;
    uint32_t n_branches = 0, n_ftrees = 0, n_oaks = 0;
    uint16_t hist_id[64];
    uint32_t hist_cnt[64];
    uint32_t hist_sx[64], hist_sz[64];
    uint32_t hist_n = 0;
    for (uint32_t tx = 0; tx < 224u; tx++) {
        for (uint32_t tz = 0; tz < 192u; tz++) {
            uint16_t id = field_grid_get(tx, tz);
            if (id == 0u || id == 0xFFFEu || id == 0xFFFDu) continue;
            if (id == 2500u) n_branches++;
            else if (is_fruit_tree_id(id)) n_ftrees++;
            else if (id == 60000u || id == 60009u) n_oaks++;
            bool found = false;
            for (uint32_t k = 0; k < hist_n; k++) {
                if (hist_id[k] == id) { hist_cnt[k]++; found = true; break; }
            }
            if (!found && hist_n < 64u) {
                hist_id[hist_n] = id;
                hist_cnt[hist_n] = 1u;
                hist_sx[hist_n] = tx;
                hist_sz[hist_n] = tz;
                hist_n++;
            }
        }
    }
    LOG("[bot-grid] FieldItemLayer1 @0x%08llx: branches=%u fruit_trees=%u other_trees=%u distinct=%u player=(%.1f,%.1f) plaza=(%.1f,%.1f)\n",
        (unsigned long long)grid, (unsigned)n_branches, (unsigned)n_ftrees, (unsigned)n_oaks,
        (unsigned)hist_n, px, pz, plx, plz);
    for (uint32_t k = 0; k < hist_n && k < 28u; k++) {
        LOG("[bot-grid]   id=%u (0x%04x) cnt=%u sample=(%u,%u) w=(%.0f,%.0f)\n",
            (unsigned)hist_id[k], (unsigned)hist_id[k], (unsigned)hist_cnt[k],
            (unsigned)hist_sx[k], (unsigned)hist_sz[k],
            160.0f + (float)hist_sx[k] * 5.0f + 2.5f,
            160.0f + (float)hist_sz[k] * 5.0f + 2.5f);
    }
}

void acnh_bot_on_player_heap(uint64_t heap_ga) {
    if (!g_bot.enabled || !heap_ga) return;
    wiiu_mutex_lock(g_bot.lock);
    g_bot.player_heap_ga = heap_ga;
    g_bot.player_actor_ga = 0;
    wiiu_mutex_unlock(g_bot.lock);
}

void acnh_bot_on_npc_heap(uint64_t heap_ga) {
    if (!g_bot.enabled || !heap_ga) return;
    wiiu_mutex_lock(g_bot.lock);
    for (uint32_t i = 0; i < g_bot.npc_count; i++) {
        if (g_bot.npc_heaps[i] == heap_ga) {
            wiiu_mutex_unlock(g_bot.lock);
            return;
        }
    }
    if (g_bot.npc_count < 16u) {
        g_bot.npc_heaps[g_bot.npc_count] = heap_ga;
        g_bot.npc_actors[g_bot.npc_count] = 0;
        g_bot.npc_count++;
    }
    wiiu_mutex_unlock(g_bot.lock);
}

static bool bot_find_actor_in_heap(uint64_t heap_ga, uint64_t *cached_actor, uint64_t *out_actor) {
    if (heap_ga < GUEST_LO || heap_ga + 0x30ull > GUEST_HI) return false;
    uint64_t h_start = g_ld64(heap_ga + 0x18ull);
    uint64_t h_size  = g_ld64(heap_ga + 0x20ull);
    if (h_start < GUEST_LO || h_size == 0 || h_start + h_size > GUEST_HI) return false;
    uint64_t h_end = h_start + h_size;

    if (*cached_actor >= h_start && *cached_actor + 0x70ull <= h_end) {
        uint64_t body = g_ld64(*cached_actor + 0x68ull);
        if (body >= GUEST_LO && body + 0x290ull <= GUEST_HI) {
            *out_actor = *cached_actor;
            return true;
        }
    }

    uint64_t gs_slot = g_ld64(0x042d0de0ull);
    if (gs_slot < GUEST_LO || gs_slot + 8ull > GUEST_HI) return false;
    uint64_t gs = g_ld64(gs_slot);
    if (gs < GUEST_LO || gs + 0x1c8ull > GUEST_HI) return false;
    uint64_t am = g_ld64(gs + 0x1c0ull);
    if (am < GUEST_LO || am + 0x10ull > GUEST_HI) return false;
    uint64_t tbl = g_ld64(am + 8ull);
    if (tbl < GUEST_LO || tbl + 4096ull * 8ull > GUEST_HI) return false;

    for (uint32_t i = 0; i < 4096u; i++) {
        uint64_t a = g_ld64(tbl + (uint64_t)i * 8ull);
        if (a >= h_start && a + 0x70ull <= h_end) {
            uint64_t body = g_ld64(a + 0x68ull);
            if (body >= GUEST_LO && body + 0x290ull <= GUEST_HI) {
                *cached_actor = a;
                *out_actor = a;
                return true;
            }
        }
    }
    return false;
}

static bool bot_get_npc_pos(uint32_t idx, float *ox, float *oz) {
    if (idx >= g_bot.npc_count) return false;
    uint64_t a = 0;
    if (!bot_find_actor_in_heap(g_bot.npc_heaps[idx], &g_bot.npc_actors[idx], &a)) return false;
    uint64_t body = g_ld64(a + 0x68ull);
    if (body < GUEST_LO || body + 0x284ull > GUEST_HI) return false;
    *ox = g_ldf32(body + 0x278ull);
    *oz = g_ldf32(body + 0x280ull);
    return (*ox > 10.0f && *ox < 2000.0f && *oz > 10.0f && *oz < 2000.0f);
}

static bool bot_find_player_actor(uint64_t *out_actor) {
    return bot_find_actor_in_heap(g_bot.player_heap_ga, &g_bot.player_actor_ga, out_actor);
}

static void bot_read_live_state(bool *out_ev_active, bool *out_has_pos,
                                float *out_px, float *out_py, float *out_pz,
                                bool *out_has_plaza, float *out_tx, float *out_tz) {
    *out_ev_active = false;
    *out_has_pos = false;
    *out_has_plaza = false;
    *out_px = *out_py = *out_pz = 0.0f;
    *out_tx = *out_tz = 0.0f;

    // EventFlowMgr singleton at GOT[0x042d3d98]: +0x1da0 is non-NULL while an EventFlow is active
    uint64_t efm_slot = g_ld64(0x042d3d98ull);
    if (efm_slot >= GUEST_LO && efm_slot + 8ull <= GUEST_HI) {
        uint64_t efm = g_ld64(efm_slot);
        if (efm >= GUEST_LO && efm + 0x1da8ull <= GUEST_HI) {
            if (g_ld64(efm + 0x1da0ull) != 0ull) *out_ev_active = true;
        }
    }
    // FieldLand Plaza center at *GOT[0x042d6f98] + 0x40
    uint64_t fl_slot = g_ld64(0x042d6f98ull);
    if (fl_slot >= GUEST_LO && fl_slot + 8ull <= GUEST_HI) {
        uint64_t fl = g_ld64(fl_slot);
        if (fl >= GUEST_LO && fl + 0x50ull <= GUEST_HI) {
            float tx = g_ldf32(fl + 0x40ull);
            float tz = g_ldf32(fl + 0x48ull);
            if (tx > 10.0f && tx < 2000.0f && tz > 10.0f && tz < 2000.0f) {
                *out_tx = tx;
                *out_tz = tz;
                *out_has_plaza = true;
            }
        }
    }
    // Live PlayerActor position: Actor->mBody (+0x68) -> mPos (+0x278, +0x27c, +0x280)
    uint64_t pa = 0;
    if (bot_find_player_actor(&pa)) {
        uint64_t body = g_ld64(pa + 0x68ull);
        if (body >= GUEST_LO && body + 0x284ull <= GUEST_HI) {
            *out_px = g_ldf32(body + 0x278ull);
            *out_py = g_ldf32(body + 0x27cull);
            *out_pz = g_ldf32(body + 0x280ull);
            *out_has_pos = true;
        }
    }
}

static void steer_toward(float px, float pz, float tx, float tz,
                         uint32_t stuck_cnt, int32_t *out_lx, int32_t *out_ly) {
    float dx = tx - px;
    float dz = tz - pz;
    float dist = sqrtf(dx * dx + dz * dz);
    if (dist < 1.0f) { *out_lx = 0; *out_ly = 0; return; }
    float nx = dx / dist;
    float ny = -dz / dist; // North is -Z -> +ly!
    // If stuck against a tree/rock/cliff, rotate heading by 90 deg alternating L/R to slide around it
    if (stuck_cnt > 0u) {
        float rx = (stuck_cnt & 1u) ? -ny : ny;
        float ry = (stuck_cnt & 1u) ? nx : -nx;
        nx = rx * 0.85f + nx * 0.15f;
        ny = ry * 0.85f + ny * 0.15f;
    }
    int32_t sx = (int32_t)(nx * 32767.0f);
    int32_t sy = (int32_t)(ny * 32767.0f);
    if (sx >  32767) sx =  32767;
    if (sx < -32767) sx = -32767;
    if (sy >  32767) sy =  32767;
    if (sy < -32767) sy = -32767;
    *out_lx = sx;
    *out_ly = sy;
}

// Per-frame synthetic input planner (runs inside nvnQueuePresentTexture)
void acnh_bot_on_present(uint64_t frame, uint32_t frame_draws) {
    if (!g_bot.enabled) return;
    wiiu_mutex_lock(g_bot.lock);
    g_bot.frame = frame;
    g_bot.last_draws = frame_draws;

    bool ev_active = false, has_pos = false, has_plaza = false;
    float px = 0.0f, py = 0.0f, pz = 0.0f, plx = 0.0f, plz = 0.0f;
    bot_read_live_state(&ev_active, &has_pos, &px, &py, &pz, &has_plaza, &plx, &plz);
    if (has_pos) { g_bot.last_px = px; g_bot.last_pz = pz; }

    if (has_pos && !ev_active) {
        if (frame >= g_bot.last_check_frame + 50u) {
            float mdx = px - g_bot.last_check_x;
            float mdz = pz - g_bot.last_check_z;
            if (mdx * mdx + mdz * mdz < 9.0f) {
                g_bot.stuck_count++;
            } else {
                g_bot.stuck_count = 0u;
            }
            g_bot.last_check_x = px;
            g_bot.last_check_z = pz;
            g_bot.last_check_frame = frame;
        }
    } else {
        g_bot.stuck_count = 0u;
        g_bot.last_check_frame = frame;
        g_bot.last_check_x = px;
        g_bot.last_check_z = pz;
    }

    uint64_t b = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    bool td = false;
    int32_t tx = 0, ty = 0;

    uint64_t dt = (frame >= g_bot.phase_start_frame) ? (frame - g_bot.phase_start_frame) : 0;
    uint64_t udt = (frame >= g_bot.ui_start_frame) ? (frame - g_bot.ui_start_frame) : 0;

    switch (g_bot.phase) {
    case PHASE_BOOT_WAIT:
        // Do nothing while booting; fallback if booting an existing save straight to title
        if (frame >= 900u) {
            set_phase_locked(PHASE_TITLE_SCREEN, "frame>=900 fallback");
        }
        break;

    case PHASE_TITLE_SCREEN:
        // Reloading an existing saved Island: once Title advances onto MainField (px/pz > 250, draws >= 100)
        // OR spawns indoors in the player's tent/house (scene_count >= 3, draws >= 46),
        // transition directly to DAY1_FREE_ROAM to verify live 3D island gameplay on cold reload!
        if (has_pos && !ev_active &&
            ((px > 250.0f && pz > 250.0f && frame_draws >= 100u) ||
             (g_bot.scene_count >= 3u && frame_draws >= 46u))) {
            LOG("[bot] MILESTONE: Loaded SAVED ISLAND directly into live 3D %s at pos=(%.1f, %.1f) scene=%u draws=%u!\n",
                (px > 250.0f && pz > 250.0f) ? "MainField" : "Indoor",
                px, pz, (unsigned)g_bot.scene_count, (unsigned)frame_draws);
            g_bot.day1_saw_rco_outdoor = true;
            set_phase_locked(PHASE_DAY1_FREE_ROAM, "saved island loaded -> free roam");
            break;
        }
        // Press A rhythmically to enter island from title screen (and advance morning broadcast if any)
        if (dt >= 40u && pulse_window(dt, 24u, 0u, 5u)) {
            b |= BTN_MASK(BOT_BTN_A);
        }
        break;

    case PHASE_AIRPORT_REG:
        // Wait 60 frames after ObjectTourCounterDemoSignBoard for initial camera fade-in
        if (dt < 60u) break;

        if (g_bot.ui_overlay == UI_SWKBD) {
            // In-game UISwkb keyboard: wait 35f, tap A + Right to type 4 letters, then Plus to submit, then A
            uint64_t cyc = udt % 160u;
            if (cyc >= 35u && cyc < 40u)       b |= BTN_MASK(BOT_BTN_A);     // letter 1
            else if (cyc >= 48u && cyc < 52u)  b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 58u && cyc < 63u)  b |= BTN_MASK(BOT_BTN_A);     // letter 2
            else if (cyc >= 70u && cyc < 74u)  b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 80u && cyc < 85u)  b |= BTN_MASK(BOT_BTN_A);     // letter 3
            else if (cyc >= 92u && cyc < 96u)  b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 102u && cyc < 107u) b |= BTN_MASK(BOT_BTN_A);    // letter 4
            else if (cyc >= 118u && cyc < 124u) b |= BTN_MASK(BOT_BTN_PLUS); // OK / Submit
            else if (cyc >= 138u && cyc < 144u) b |= BTN_MASK(BOT_BTN_A);    // Confirm
        } else if (g_bot.ui_overlay == UI_CHARAMAKE) {
            // Character customizer + subsequent dialogue: A (select style / confirm), Plus ("All Done!")
            uint64_t cyc = udt % 80u;
            if (cyc >= 18u && cyc < 23u)       b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 40u && cyc < 46u)  b |= BTN_MASK(BOT_BTN_PLUS);
            else if (cyc >= 60u && cyc < 66u)  b |= BTN_MASK(BOT_BTN_A);
        } else if (g_bot.ui_overlay == UI_DATE) {
            // Birthday picker: press A (Month -> Day -> OK) and Plus fallback
            uint64_t cyc = udt % 90u;
            if (cyc >= 30u && cyc < 35u)       b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 48u && cyc < 53u)  b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 66u && cyc < 71u)  b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 78u && cyc < 83u)  b |= BTN_MASK(BOT_BTN_PLUS);
        } else if (g_bot.ui_overlay == UI_MAP_SELECT) {
            // 4-Island Map Select: A selects default island #1 -> A confirms
            if (udt >= 35u && pulse_window(udt, 28u, 0u, 5u)) {
                b |= BTN_MASK(BOT_BTN_A);
            }
        } else {
            // General Airport Registration cadence:
            // Rhythmically pulse A to advance Timmy & Tommy dialogue and confirm default choices,
            // AND inject a clean Plus pulse every 120 frames (safe no-op in dialogue/choices,
            // submits UISwkb / CharaMake even if their resident UI didn't trigger a new ExpHeap!).
            uint64_t cyc = dt % 120u;
            if (cyc == 8u || cyc == 9u || cyc == 10u || cyc == 11u ||
                cyc == 26u || cyc == 27u || cyc == 28u || cyc == 29u ||
                cyc == 44u || cyc == 45u || cyc == 46u || cyc == 47u ||
                cyc == 62u || cyc == 63u || cyc == 64u || cyc == 65u ||
                cyc == 80u || cyc == 81u || cyc == 82u || cyc == 83u) {
                b |= BTN_MASK(BOT_BTN_A);
            } else if (cyc >= 98u && cyc < 104u) {
                b |= BTN_MASK(BOT_BTN_PLUS);
            }
        }
        break;

    case PHASE_MOVIE_AND_LANDING:
        // Hold neutral for 25 frames, then hold Plus for 110 frames (KeyGuideSkip fill bar) + tap A/B
        if (dt >= 25u) {
            uint64_t cyc = (dt - 25u) % 180u;
            if (cyc < 110u)                      b |= BTN_MASK(BOT_BTN_PLUS);
            else if (cyc >= 130u && cyc < 136u)  b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 150u && cyc < 156u)  b |= BTN_MASK(BOT_BTN_B);
        }
        break;

    case PHASE_ISLAND_ARRIVAL:
        // If an EventFlow cutscene/dialogue is active, advance with A only.
        // Once we have free movement control, GPS-steer directly from Player (px, pz)
        // to Resident Services Plaza (plx, plz)!
        if (ev_active || dt < 60u) {
            if (pulse_window(dt, 16u, 0u, 4u)) {
                b |= BTN_MASK(BOT_BTN_A);
            }
        } else if (has_pos && has_plaza) {
            b |= BTN_MASK(BOT_BTN_B); // sprint!
            if (pz > 1030.0f && strstr(g_bot.last_ev, "Door_Airport") != NULL &&
                frame < g_bot.last_ev_frame + 120u) {
                // Step South-West off the Airport doorway trigger before heading north!
                lx = -26000;
                ly = -18000;
            } else if (pz > 990.0f) {
                // Always clear the raised Airport pier heading North-West (door is NE of spawn!)
                lx = -18000;
                ly =  32767;
            } else {
                steer_toward(px, pz, plx, plz - 15.0f, g_bot.stuck_count, &lx, &ly);
                float dx = plx - px, dz = (plz - 15.0f) - pz;
                if (dx * dx + dz * dz < 900.0f && pulse_window(dt, 30u, 0u, 4u)) {
                    b |= BTN_MASK(BOT_BTN_A);
                }
            }
        } else {
            b |= BTN_MASK(BOT_BTN_B);
            uint64_t w = (dt / 120u) % 4u;
            if (w == 0u || w == 1u) { lx = 0; ly = 32767; }
            else if (w == 2u)       { lx = 32767; ly = 16000; }
            else                    { lx = -32767; ly = 16000; }
        }
        break;

    case PHASE_ISLAND_ORIENTATION:
        // Advance Tom Nook's Orientation1 cutscene with A.
        // Once Orientation1 finishes, we must FIRST talk to Timmy (Rcm) on the Plaza
        // to receive our Tent Kit + Map (Tutorials_Prologue4_Orientation2_RcmRct),
        // BEFORE leaving the Plaza (otherwise Tom Nook triggers Tutorials_Prologue_Rco_Stop!).
        if (ev_active || dt < 180u) {
            if (pulse_window(dt, 16u, 0u, 4u)) {
                b |= BTN_MASK(BOT_BTN_A);
            }
        } else {
            g_bot.tent_spot_idx = 0u;
            g_bot.tent_trying_place = false;
            g_bot.tent_try_start = frame;
            g_bot.npc_visit_idx = 0u;
            g_bot.npc_visit_start = frame;
            LOG("[bot] Orientation1 ended (npc_count=%u) -> visiting Plaza NPCs for Tent Kit\n",
                (unsigned)g_bot.npc_count);
            for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                float nx = 0.0f, nz = 0.0f;
                if (bot_get_npc_pos(i, &nx, &nz)) {
                    LOG("[bot]   NPC #%u pos=(%.1f, %.1f)\n", (unsigned)i, nx, nz);
                }
            }
            set_phase_locked(PHASE_TENT_PLACEMENT, "Orientation1 ended -> get Tent Kit & place tent");
        }
        break;

    case PHASE_TENT_PLACEMENT: {
        // Sub-phase 1 (!got_tent_kit): talk to Timmy on the Plaza to get Tent Kit + Map.
        // Sub-phase 2 (!placed_player_tent): walk to open grass/beach spots, open Pocket (X) -> Pitch Tent!
        // Sub-phase 3 (placed_player_tent): visit Villager AN (#2), Villager HA (#3), then Tom Nook (#4)!
        if (ev_active) {
            if (pulse_window(dt, 16u, 0u, 4u)) {
                b |= BTN_MASK(BOT_BTN_A);
            }
            g_bot.npc_visit_start = frame;
            break;
        }

        if (!g_bot.got_tent_kit) {
            float nx = plx, nz = plz;
            bool got_npc = false;
            if (g_bot.npc_count > 0u) {
                uint32_t idx = g_bot.npc_visit_idx % g_bot.npc_count;
                got_npc = bot_get_npc_pos(idx, &nx, &nz);
            }
            if (!got_npc) {
                static const float kPlazaPts[][2] = {
                    { 0.0f, -10.0f }, { -20.0f, -5.0f }, { 20.0f, -5.0f }, { 0.0f, 10.0f }
                };
                uint32_t pi = g_bot.npc_visit_idx % 4u;
                nx = plx + kPlazaPts[pi][0];
                nz = plz + kPlazaPts[pi][1];
            }
            float dx = nx - px, dz = nz - pz;
            float dist2 = dx * dx + dz * dz;
            if (dist2 > 160.0f) {
                steer_toward(px, pz, nx, nz, g_bot.stuck_count, &lx, &ly);
            } else {
                if (dist2 > 16.0f && (frame % 24u) < 4u) {
                    steer_toward(px, pz, nx, nz, 0u, &lx, &ly);
                }
                if (pulse_window(frame, 18u, 6u, 4u)) {
                    b |= BTN_MASK(BOT_BTN_A);
                }
            }
            if (frame > g_bot.npc_visit_start + 150u || g_bot.stuck_count >= 3u) {
                g_bot.npc_visit_idx++;
                g_bot.npc_visit_start = frame;
                g_bot.stuck_count = 0u;
            }
            break;
        }

        if (!g_bot.placed_player_tent) {
            // Sub-phase 2: Pitch Player's Tent on open grass or sandy beach!
            static const float kTentOff[][2] = {
                { -60.0f,  50.0f }, {  60.0f,  50.0f }, { -95.0f,  25.0f }, {  95.0f,  25.0f },
                { -75.0f, -35.0f }, {  75.0f, -35.0f }, {   0.0f,  95.0f }, { -80.0f,  95.0f },
                {  80.0f,  95.0f }, { -120.0f, 50.0f }, { 120.0f,  50.0f }, {   0.0f, -85.0f },
                { -55.0f, -80.0f }, {  55.0f, -80.0f }, { -140.0f,  0.0f }, { 140.0f,   0.0f }
            };
            uint32_t nspots = (uint32_t)(sizeof(kTentOff) / sizeof(kTentOff[0]));
            float goal_x = has_plaza ? (plx + kTentOff[g_bot.tent_spot_idx % nspots][0]) : px;
            float goal_z = has_plaza ? (plz + kTentOff[g_bot.tent_spot_idx % nspots][1]) : pz;

            if (!g_bot.tent_trying_place) {
                float dx = goal_x - px, dz = goal_z - pz;
                float dist2 = dx * dx + dz * dz;
                if (has_pos && has_plaza && dist2 > 144.0f && g_bot.stuck_count < 3u) {
                    b |= BTN_MASK(BOT_BTN_B);
                    steer_toward(px, pz, goal_x, goal_z, g_bot.stuck_count, &lx, &ly);
                } else {
                    g_bot.tent_trying_place = true;
                    g_bot.tent_try_start = frame;
                    g_bot.saw_housing_kit_ev = false;
                    g_bot.stuck_count = 0u;
                    LOG("[bot] Tent spot #%u reached at pos=(%.1f,%.1f) -> opening Pocket (X)\n",
                        (unsigned)g_bot.tent_spot_idx, px, pz);
                }
            } else {
                // If Player_HousingKit already ran & exited without building (spot blocked!),
                // immediately press B to close Pocket and advance to the next spot!
                uint64_t tdt = frame - g_bot.tent_try_start;
                if (g_bot.saw_housing_kit_ev) {
                    if (tdt < 15u)       b |= BTN_MASK(BOT_BTN_B);
                    else if (tdt < 35u)  b |= BTN_MASK(BOT_BTN_B);
                    else {
                        LOG("[bot] Tent spot #%u blocked -> moving to spot #%u\n",
                            (unsigned)g_bot.tent_spot_idx, (unsigned)(g_bot.tent_spot_idx + 1u));
                        g_bot.tent_trying_place = false;
                        g_bot.saw_housing_kit_ev = false;
                        g_bot.tent_spot_idx++;
                    }
                } else {
                    if (tdt >= 10u && tdt < 15u)        b |= BTN_MASK(BOT_BTN_X); // Open Pocket
                    else if (tdt >= 45u && tdt < 50u)   b |= BTN_MASK(BOT_BTN_A); // Select Tent Kit (slot 0)
                    else if (tdt >= 80u && tdt < 85u)   b |= BTN_MASK(BOT_BTN_A); // "Pitch it here!"
                    else if (tdt >= 120u && tdt < 125u) b |= BTN_MASK(BOT_BTN_A); // Confirm
                    else if (tdt >= 165u && tdt < 170u) b |= BTN_MASK(BOT_BTN_B); // Close Pocket
                    else if (tdt >= 195u && tdt < 200u) b |= BTN_MASK(BOT_BTN_B);
                    else if (tdt >= 220u) {
                        g_bot.tent_trying_place = false;
                        g_bot.tent_spot_idx++;
                    }
                }
            }
            break;
        }

        // Sub-phase 3: Player's Tent is BUILT!
        // Visit EVERY non-Plaza villager until BOTH talked_an && talked_ha are true,
        // then walk straight to Tom Nook at the Plaza (plx, plz) to trigger Tutorials_Prologue4_Orientation3!
        if (!g_bot.saw_orientation3) {
            int far_npc = -1;
            if (!g_bot.talked_an || !g_bot.talked_ha) {
                // Pick the farthest unvisited non-Plaza NPC first (> 22 units from Plaza)
                float best_far_d2 = 0.0f;
                for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                    if (g_bot.npc_visited[i]) continue;
                    float tx_n = 0.0f, tz_n = 0.0f;
                    if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                        float dpx = tx_n - plx, dpz = tz_n - plz;
                        float d2 = dpx * dpx + dpz * dpz;
                        if (d2 > 484.0f && d2 > best_far_d2) { // > 22 units from Plaza -> Villager!
                            best_far_d2 = d2;
                            far_npc = (int)i;
                        }
                    }
                }
                // If all non-Plaza NPCs timed out without firing AN/HA, reset and retry!
                if (far_npc < 0) {
                    for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                        float tx_n = 0.0f, tz_n = 0.0f;
                        if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                            float dpx = tx_n - plx, dpz = tz_n - plz;
                            if (dpx * dpx + dpz * dpz > 484.0f) {
                                g_bot.npc_visited[i] = false;
                                if (far_npc < 0) far_npc = (int)i;
                            }
                        }
                    }
                }
            }
            float nx = plx, nz = plz - 8.0f;
            if (far_npc >= 0) {
                g_bot.active_target_npc = (uint32_t)far_npc;
                bot_get_npc_pos((uint32_t)far_npc, &nx, &nz);
            } else {
                // Both villagers built their tents -> talk to Tom Nook (closest NPC to Plaza!)
                g_bot.active_target_npc = 99u;
                float best_d2 = 1e9f;
                for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                    float tx_n = 0.0f, tz_n = 0.0f;
                    if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                        float dpx = tx_n - plx, dpz = tz_n - plz;
                        float d2 = dpx * dpx + dpz * dpz;
                        if (d2 < best_d2) { best_d2 = d2; nx = tx_n; nz = tz_n; }
                    }
                }
            }
            float dx = nx - px, dz = nz - pz;
            float dist2 = dx * dx + dz * dz;
            if (dist2 > 180.0f) {
                b |= BTN_MASK(BOT_BTN_B);
                steer_toward(px, pz, nx, nz, g_bot.stuck_count, &lx, &ly);
            } else {
                if (dist2 > 20.0f && (frame % 24u) < 4u) {
                    steer_toward(px, pz, nx, nz, 0u, &lx, &ly);
                }
                if (pulse_window(frame, 18u, 6u, 4u)) {
                    b |= BTN_MASK(BOT_BTN_A);
                }
            }
            if (frame > g_bot.npc_visit_start + 540u) {
                if (far_npc >= 0) g_bot.npc_visited[far_npc] = true;
                g_bot.npc_visit_start = frame;
                g_bot.stuck_count = 0u;
            }
            break;
        }

        // Sub-phase 4a: After Orientation3 cutscene finishes, talk to Tom Nook at the Plaza ONCE
        // to receive the Campfire Quest (PrologueForCampfire1) before leaving the Plaza!
        if (!g_bot.started_campfire_quest) {
            float nx = plx, nz = plz - 8.0f;
            float best_d2 = 1e9f;
            for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                float tx_n = 0.0f, tz_n = 0.0f;
                if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                    float dpx = tx_n - plx, dpz = tz_n - plz;
                    float d2 = dpx * dpx + dpz * dpz;
                    if (d2 < best_d2) { best_d2 = d2; nx = tx_n; nz = tz_n; }
                }
            }
            float dx = nx - px, dz = nz - pz;
            float dist2 = dx * dx + dz * dz;
            if (dist2 > 160.0f) {
                steer_toward(px, pz, nx, nz, g_bot.stuck_count, &lx, &ly);
            } else {
                if (dist2 > 20.0f && (frame % 24u) < 4u) {
                    steer_toward(px, pz, nx, nz, 0u, &lx, &ly);
                }
                if (pulse_window(frame, 18u, 6u, 4u)) {
                    b |= BTN_MASK(BOT_BTN_A);
                }
            }
            break;
        }

        // Sub-phase 4b: Campfire Quest ACTIVE! Gather 6 Native Fruits + 10 Tree Branches using exact 224x192 FieldItemLayer1 GPS!
        bot_scan_field_grid_once(px, pz, plx, plz);

        // If we have 10+ branches AND 6+ fruits, walk straight back to Tom Nook at Plaza to start the Campfire!
        if (g_bot.picked_branches >= 10u && g_bot.picked_fruits >= 6u) {
            float nx = plx, nz = plz - 8.0f;
            float best_d2 = 1e9f;
            for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                float tx_n = 0.0f, tz_n = 0.0f;
                if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                    float dpx = tx_n - plx, dpz = tz_n - plz;
                    float d2 = dpx * dpx + dpz * dpz;
                    if (d2 < best_d2) { best_d2 = d2; nx = tx_n; nz = tz_n; }
                }
            }
            float dx = nx - px, dz = nz - pz;
            float dist2 = dx * dx + dz * dz;
            if (dist2 > 180.0f) {
                b |= BTN_MASK(BOT_BTN_B);
                steer_toward(px, pz, nx, nz, g_bot.stuck_count, &lx, &ly);
            } else {
                if (dist2 > 20.0f && (frame % 24u) < 4u) {
                    steer_toward(px, pz, nx, nz, 0u, &lx, &ly);
                }
                if (pulse_window(frame, 18u, 6u, 4u)) b |= BTN_MASK(BOT_BTN_A);
            }
            break;
        }

        // Check if our current target tile was picked up!
        if (g_bot.tgt_tile_x >= 0 && g_bot.tgt_tile_z >= 0) {
            uint16_t cur_id = field_grid_get((uint32_t)g_bot.tgt_tile_x, (uint32_t)g_bot.tgt_tile_z);
            if (g_bot.tgt_tile_id == 2500u && cur_id != 2500u) {
                g_bot.picked_branches++;
                LOG("[bot-gather] Picked Branch #%u at tile=(%d,%d)! (branches=%u/10 fruits=%u/6)\n",
                    (unsigned)g_bot.picked_branches, (int)g_bot.tgt_tile_x, (int)g_bot.tgt_tile_z,
                    (unsigned)g_bot.picked_branches, (unsigned)g_bot.picked_fruits);
                g_bot.tgt_tile_x = -1;
            } else if (is_dropped_fruit_id(g_bot.tgt_tile_id) && cur_id != g_bot.tgt_tile_id) {
                g_bot.picked_fruits++;
                LOG("[bot-gather] Picked Fruit #%u at tile=(%d,%d)! (branches=%u/10 fruits=%u/6)\n",
                    (unsigned)g_bot.picked_fruits, (int)g_bot.tgt_tile_x, (int)g_bot.tgt_tile_z,
                    (unsigned)g_bot.picked_branches, (unsigned)g_bot.picked_fruits);
                g_bot.tgt_tile_x = -1;
            } else if (is_shakeable_tree_id(g_bot.tgt_tile_id)) {
                // Check if shaking this tree dropped any fruit or branch around it!
                bool dropped = false;
                for (int dx = -4; dx <= 4 && !dropped; dx++) {
                    for (int dz = -4; dz <= 4 && !dropped; dz++) {
                        uint32_t nx = (uint32_t)(g_bot.tgt_tile_x + dx);
                        uint32_t nz = (uint32_t)(g_bot.tgt_tile_z + dz);
                        uint16_t nid = field_grid_get(nx, nz);
                        if ((g_bot.picked_fruits < 6u && is_dropped_fruit_id(nid)) ||
                            (g_bot.picked_branches < 10u && nid == 2500u && !tile_is_blacklisted(nx, nz))) {
                            dropped = true;
                        }
                    }
                }
                if (dropped) {
                    // Only blacklist a fruit tree after shaking its 3 fruits; keep Oak/Cedar reusable for branches!
                    if (is_fruit_tree_id(g_bot.tgt_tile_id) && g_bot.picked_fruits < 6u) {
                        tile_blacklist((uint32_t)g_bot.tgt_tile_x, (uint32_t)g_bot.tgt_tile_z);
                    }
                    g_bot.tgt_tile_x = -1;
                } else if (frame > g_bot.tgt_tile_start + 260u || g_bot.stuck_count >= 3u) {
                    tile_blacklist((uint32_t)g_bot.tgt_tile_x, (uint32_t)g_bot.tgt_tile_z);
                    g_bot.tgt_tile_x = -1;
                    g_bot.stuck_count = 0u;
                }
            } else if (frame > g_bot.tgt_tile_start + 210u || g_bot.stuck_count >= 3u) {
                tile_blacklist((uint32_t)g_bot.tgt_tile_x, (uint32_t)g_bot.tgt_tile_z);
                g_bot.tgt_tile_x = -1;
                g_bot.stuck_count = 0u;
            }
        }

        // Acquire next target tile (stay on accessible starter mainland near Plaza!):
        //   Priority 1: nearest dropped fruit (if fruits < 6)
        //   Priority 2: nearest unshaken fruit tree (if fruits < 6)
        //   Priority 3: nearest ground branch within 240u of Plaza (if branches < 10)
        //   Priority 4: nearest oak/fruit tree near Plaza to shake for infinite branches (if branches < 10)
        if (g_bot.tgt_tile_x < 0 && g_bot.field_grid_ga != 0) {
            float best_d2 = 1e9f;
            int best_tx = -1, best_tz = -1;
            uint16_t best_id = 0;
            int mode = 0; // 1=dropped fruit, 2=fruit tree, 3=branch, 4=shake tree for branch
            if (g_bot.picked_fruits < 6u) {
                for (uint32_t tx = 0; tx < 224u; tx++) {
                    for (uint32_t tz = 0; tz < 192u; tz++) {
                        uint16_t id = field_grid_get(tx, tz);
                        if (is_dropped_fruit_id(id) && !tile_is_blacklisted(tx, tz)) {
                            float wx = 160.0f + (float)tx * 5.0f + 2.5f;
                            float wz = 160.0f + (float)tz * 5.0f + 2.5f;
                            float d2 = (wx - px) * (wx - px) + (wz - pz) * (wz - pz);
                            if (d2 < best_d2) { best_d2 = d2; best_tx = (int)tx; best_tz = (int)tz; best_id = id; mode = 1; }
                        }
                    }
                }
                if (best_tx < 0) {
                    for (uint32_t tx = 0; tx < 224u; tx++) {
                        for (uint32_t tz = 0; tz < 192u; tz++) {
                            uint16_t id = field_grid_get(tx, tz);
                            if (is_fruit_tree_id(id) && !tile_is_blacklisted(tx, tz)) {
                                float wx = 160.0f + (float)tx * 5.0f + 2.5f;
                                float wz = 160.0f + (float)tz * 5.0f + 2.5f;
                                float d2 = (wx - px) * (wx - px) + (wz - pz) * (wz - pz);
                                if (d2 < best_d2) { best_d2 = d2; best_tx = (int)tx; best_tz = (int)tz; best_id = id; mode = 2; }
                            }
                        }
                    }
                }
            }
            if (best_tx < 0 && g_bot.picked_branches < 10u) {
                for (uint32_t tx = 0; tx < 224u; tx++) {
                    for (uint32_t tz = 0; tz < 192u; tz++) {
                        uint16_t id = field_grid_get(tx, tz);
                        if (id == 2500u && !tile_is_blacklisted(tx, tz)) {
                            float wx = 160.0f + (float)tx * 5.0f + 2.5f;
                            float wz = 160.0f + (float)tz * 5.0f + 2.5f;
                            float d2 = (wx - px) * (wx - px) + (wz - pz) * (wz - pz);
                            float dp2 = (wx - plx) * (wx - plx) + (wz - plz) * (wz - plz);
                            if (dp2 > 240.0f * 240.0f && d2 > 120.0f * 120.0f) continue; // skip far across-river branches, always pick nearby dropped branches!
                            if (d2 < best_d2) { best_d2 = d2; best_tx = (int)tx; best_tz = (int)tz; best_id = id; mode = 3; }
                        }
                    }
                }
            }
            if (best_tx < 0) {
                for (uint32_t tx = 0; tx < 224u; tx++) {
                    for (uint32_t tz = 0; tz < 192u; tz++) {
                        uint16_t id = field_grid_get(tx, tz);
                        if (is_shakeable_tree_id(id) && !tile_is_blacklisted(tx, tz)) {
                            float wx = 160.0f + (float)tx * 5.0f + 2.5f;
                            float wz = 160.0f + (float)tz * 5.0f + 2.5f;
                            float d2 = (wx - px) * (wx - px) + (wz - pz) * (wz - pz);
                            if (d2 < best_d2) { best_d2 = d2; best_tx = (int)tx; best_tz = (int)tz; best_id = id; mode = 4; }
                        }
                    }
                }
            }
            if (best_tx >= 0) {
                g_bot.tgt_tile_x = best_tx;
                g_bot.tgt_tile_z = best_tz;
                g_bot.tgt_tile_id = best_id;
                g_bot.tgt_tile_start = frame;
                g_bot.stuck_count = 0u;
                LOG("[bot-gather] Target mode=%d id=%u tile=(%d,%d) world=(%.0f,%.0f) dist=%.0f\n",
                    mode, (unsigned)best_id, best_tx, best_tz,
                    160.0f + (float)best_tx * 5.0f + 2.5f, 160.0f + (float)best_tz * 5.0f + 2.5f,
                    sqrtf(best_d2));
            }
        }

        // Execute steering / pickup (Y) / tree shake (A) on current target!
        if (g_bot.tgt_tile_x >= 0) {
            float wx = 160.0f + (float)g_bot.tgt_tile_x * 5.0f + 2.5f;
            float wz = 160.0f + (float)g_bot.tgt_tile_z * 5.0f + 2.5f;
            bool is_tree = is_shakeable_tree_id(g_bot.tgt_tile_id);
            float goal_x = is_tree ? (wx + 2.5f) : wx;
            float goal_z = is_tree ? (wz + 14.0f) : wz;
            float dx = goal_x - px, dz = goal_z - pz;
            float d2 = dx * dx + dz * dz;
            if (d2 > (is_tree ? 64.0f : 81.0f)) {
                b |= BTN_MASK(BOT_BTN_B);
                steer_toward(px, pz, goal_x, goal_z, g_bot.stuck_count, &lx, &ly);
            } else if (is_tree) {
                // Stand south of tree trunk, face North briefly, then shake with A!
                uint64_t cyc = frame % 24u;
                if (cyc < 5u)                ly = 20000;
                else if (cyc >= 6u && cyc < 11u) b |= BTN_MASK(BOT_BTN_A);
            } else {
                // On top of branch or fruit -> pick up with Y!
                if (pulse_window(frame, 18u, 0u, 5u)) b |= BTN_MASK(BOT_BTN_Y);
            }
        }
        break;
    }

    case PHASE_CAMPFIRE_AND_TKK:
        // Clear UI_SWKBD once Campfire EventFlow finishes so we don't stall after Island Name!
        if (!ev_active && g_bot.ui_overlay == UI_SWKBD) {
            g_bot.ui_overlay = UI_NONE;
        }
        if (g_bot.ui_overlay == UI_SWKBD) {
            // Island Name in-game UISwkb
            uint64_t cyc = udt % 160u;
            if (cyc >= 35u && cyc < 40u)        b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 48u && cyc < 52u)   b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 58u && cyc < 63u)   b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 70u && cyc < 74u)   b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 80u && cyc < 85u)   b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 92u && cyc < 96u)   b |= BTN_MASK(BOT_BTN_RIGHT);
            else if (cyc >= 102u && cyc < 107u) b |= BTN_MASK(BOT_BTN_A);
            else if (cyc >= 118u && cyc < 124u) b |= BTN_MASK(BOT_BTN_PLUS);
            else if (cyc >= 138u && cyc < 144u) b |= BTN_MASK(BOT_BTN_A);
            g_bot.campfire_free_start = frame;
        } else if (ev_active && strstr(g_bot.last_ev, "MailBox") != NULL) {
            // Accidentally opened the Tent Mailbox -> press B to close Mailbox UI immediately!
            if (pulse_window(frame, 20u, 0u, 5u)) b |= BTN_MASK(BOT_BTN_B);
            g_bot.campfire_free_start = frame;
        } else if (ev_active || dt < 120u || g_bot.saw_tkk_dream) {
            // Active Campfire cutscene, Ftr_Campbed sleep prompt, or K.K. Dream
            uint64_t cyc = dt % 120u;
            if (pulse_window(cyc, 18u, 0u, 4u)) b |= BTN_MASK(BOT_BTN_A);
            if (cyc >= 102u && cyc < 108u)      b |= BTN_MASK(BOT_BTN_PLUS);
            g_bot.campfire_free_start = frame;
        } else {
            // Campfire ended!
            // Step 1 (!talked_rco_post_campfire): talk to Tom Nook on the Plaza ONCE so he delivers
            //   FtrCampbed (uid=4081) into Pocket Slot 0 and sets AllowPcTentEntering = 1!
            // Step 2 (outside on MainField): IMMEDIATELY walk dead-center to Player Tent doorway
            //   (DO NOT press A right after Rco finishes or we re-talk to Tom Nook!) and enter!
            // Step 3 (inside Player Tent): step to open floor, open Pocket (X) -> Place FtrCampbed (A, A),
            //   then push into the cot to trigger Ftr_Campbed -> cDreamTkk!
            uint64_t fdt = (frame >= g_bot.campfire_free_start) ? (frame - g_bot.campfire_free_start) : 0;
            // NOTE: Indoor Player Tent coordinates are around (160, 185), whereas MainField island is always (>250, >250)!
            if (!g_bot.talked_rco_post_campfire && has_pos && px > 250.0f && pz > 250.0f) {
                if (fdt > 420u) {
                    LOG("[bot] Post-Campfire Tom Nook timeout -> heading directly to Tent\n");
                    g_bot.talked_rco_post_campfire = true;
                    g_bot.campfire_free_start = frame;
                } else {
                    float nx = plx, nz = plz - 8.0f;
                    float best_d2 = 1e9f;
                    for (uint32_t i = 0; i < g_bot.npc_count; i++) {
                        float tx_n = 0.0f, tz_n = 0.0f;
                        if (bot_get_npc_pos(i, &tx_n, &tz_n)) {
                            float dpx = tx_n - plx, dpz = tz_n - plz;
                            float d2 = dpx * dpx + dpz * dpz;
                            if (d2 < best_d2) { best_d2 = d2; nx = tx_n; nz = tz_n; }
                        }
                    }
                    float dx = nx - px, dz = nz - pz;
                    float dist2 = dx * dx + dz * dz;
                    if (dist2 > 160.0f) {
                        steer_toward(px, pz, nx, nz, g_bot.stuck_count, &lx, &ly);
                    } else {
                        if (dist2 > 20.0f && (frame % 24u) < 4u) {
                            steer_toward(px, pz, nx, nz, 0u, &lx, &ly);
                        }
                        if (pulse_window(frame, 18u, 6u, 4u)) b |= BTN_MASK(BOT_BTN_A);
                    }
                }
            } else if (has_pos && px > 250.0f && pz > 250.0f && g_bot.player_tent_x > 250.0f) {
                // Outside on MainField: align dead-center with Tent door (player_tent_x, player_tent_z),
                // then push straight North ALL THE WAY into the Tent door flap (Z ~ player_tent_z - 12)!
                g_bot.in_player_tent = false;
                static const float kDoorOffX[3] = { 0.0f, 5.0f, -5.0f };
                uint32_t sweep = (uint32_t)((fdt / 180u) % 3u);
                float gx = g_bot.player_tent_x + kDoorOffX[sweep];
                float gz = g_bot.player_tent_z + 2.0f;
                float dx = gx - px, dz = gz - pz;
                if (fabsf(dx) > 4.0f || pz > g_bot.player_tent_z + 14.0f || pz < g_bot.player_tent_z - 25.0f) {
                    if (dx * dx + dz * dz > 225.0f) b |= BTN_MASK(BOT_BTN_B);
                    steer_toward(px, pz, gx, gz, g_bot.stuck_count, &lx, &ly);
                } else {
                    ly = 32767; // walk straight North into Tent doorway (never pull South!)
                    if (pulse_window(frame, 18u, 0u, 5u)) b |= BTN_MASK(BOT_BTN_A);
                }
            } else if (has_pos && px < 250.0f && pz < 250.0f) {
                // Inside Player Tent!
                // Tent interior bounds verified from Run 122: X = 145..175, Z = 145..185 (exit door South at Z~226).
                // Wait for indoor fade-in (draws >= 46), then walk to an open South-West / South-East floor spot
                // facing NORTH (never pressed against the North wall Z=145!) so FtrCampbed (2x1) has room to place!
                if (!g_bot.in_player_tent) {
                    if (frame_draws < 46u) break; // wait for Scene #10 indoor fade-in!
                    g_bot.in_player_tent = true;
                    g_bot.tent_indoor_start = frame;
                    g_bot.placed_campbed = false;
                    LOG("[bot] MILESTONE: Entered Player Tent interior at pos=(%.1f, %.1f) draws=%u! Placing FtrCampbed!\n",
                        px, pz, (unsigned)frame_draws);
                }
                uint64_t idt = frame - g_bot.tent_indoor_start;
                if (g_bot.placed_campbed) {
                    // Camping Cot is PLACED near (campbed_x, campbed_z)!
                    // Wait 40f for placement anim to finish, then push directly into ALL 4 sides
                    // of (campbed_x, campbed_z) until our character hops onto it -> Ftr_Campbed!
                    uint64_t cdt = (frame >= g_bot.campbed_placed_frame) ? (frame - g_bot.campbed_placed_frame) : 0;
                    if (cdt < 40u) break;
                    static const float kSideOff[4][2] = {
                        {   0.0f,  14.0f }, // South of cot -> push North
                        { -14.0f,   0.0f }, // West of cot  -> push East
                        {  14.0f,   0.0f }, // East of cot  -> push West
                        {   0.0f, -14.0f }  // North of cot -> push South
                    };
                    static const int32_t kPushStick[4][2] = {
                        {      0,  32767 }, // North
                        {  32767,      0 }, // East
                        { -32767,      0 }, // West
                        {      0, -32767 }  // South
                    };
                    uint64_t t = cdt - 40u;
                    uint32_t side = (uint32_t)((t / 120u) % 4u);
                    uint64_t in_side = t % 120u;
                    float ax = g_bot.campbed_x + kSideOff[side][0];
                    float az = g_bot.campbed_z + kSideOff[side][1];
                    if (ax < 145.0f) ax = 145.0f;
                    if (ax > 175.0f) ax = 175.0f;
                    if (az < 146.0f) az = 146.0f;
                    if (az > 178.0f) az = 178.0f; // NEVER step out South exit door (Z~226)!
                    if (in_side < 50u) {
                        float dx = ax - px, dz = az - pz;
                        if (dx * dx + dz * dz > 16.0f) {
                            steer_toward(px, pz, ax, az, 0u, &lx, &ly);
                        } else {
                            lx = kPushStick[side][0];
                            ly = kPushStick[side][1];
                        }
                    } else {
                        // Push firmly directly into the cot side!
                        if (side == 3u && pz > 176.0f) {
                            ly = 0; // safety guard against exiting South
                        } else {
                            lx = kPushStick[side][0];
                            ly = kPushStick[side][1];
                        }
                    }
                } else {
                    static const float kPlaceSpots[4][2] = {
                        { 158.0f, 178.0f }, // South-center, facing N (proven to place FtrCampbed in Run 123!)
                        { 148.0f, 174.0f }, // SW open corner, facing N
                        { 172.0f, 174.0f }, // SE open corner, facing N
                        { 158.0f, 174.0f }  // Center-south, facing N
                    };
                    // Wait 120f after Scene #10 spawn for full indoor fade-in before first Pocket open!
                    if (idt < 120u) break;
                    uint64_t cyc = (idt - 120u) % 400u;
                    uint32_t att = (uint32_t)((idt - 120u) / 400u);
                    float sx = kPlaceSpots[att % 4u][0];
                    float sz = kPlaceSpots[att % 4u][1];
                    if (cyc < 100u) {
                        float dx = sx - px, dz = sz - pz;
                        if (dx * dx + dz * dz > 16.0f) {
                            steer_toward(px, pz, sx, sz, 0u, &lx, &ly);
                        } else {
                            ly = 16000;
                        }
                    } else if (cyc < 115u) {
                        ly = 16000;
                    } else if (cyc < 350u) {
                        // Open Pocket (X) -> try Slot 0, 1, 2 across attempts -> Place Item (A, A) -> B
                        uint64_t pdt = cyc - 115u;
                        uint32_t slot = att % 3u;
                        if (pdt >= 10u && pdt < 15u)                     b |= BTN_MASK(BOT_BTN_X);
                        else if (slot >= 1u && pdt >= 35u && pdt < 40u)  b |= BTN_MASK(BOT_BTN_RIGHT);
                        else if (slot >= 2u && pdt >= 52u && pdt < 57u)  b |= BTN_MASK(BOT_BTN_RIGHT);
                        else if (pdt >= 75u && pdt < 80u)                b |= BTN_MASK(BOT_BTN_A);
                        else if (pdt >= 115u && pdt < 120u)              b |= BTN_MASK(BOT_BTN_A);
                        else if (pdt >= 155u && pdt < 160u)              b |= BTN_MASK(BOT_BTN_A);
                        else if (pdt >= 195u && pdt < 200u)              b |= BTN_MASK(BOT_BTN_B);
                        else if (pdt >= 218u && pdt < 223u)              b |= BTN_MASK(BOT_BTN_B);
                    } else {
                        ly = 30000;
                    }
                }
            }
        }
        break;

    case PHASE_DAY1_FREE_ROAM: {
        // Step 1: While still inside Tent (Scene #12, px/pz < 250), advance Tom Nook's tent call (A)
        //   then walk straight South (ly = -32767) out the Tent exit door onto Day 1 MainField!
        // Step 2: Outside on Day 1 MainField (Scene #13, px/pz > 250), advance Tom Nook's Day 1 greeting
        //   (SNPC_rco -> Rco_GetSmartPhone -> Rco_TutorialGetBill -> FinishiPC1Prologue = 1) with A!
        // Step 3: Once outdoor & !ev_active for 60 frames (after NookPhone/Bill finished), perform
        //   verified 4-direction free island walking (S/E/N/W) and then press Minus -> A to SAVE!
        if (ev_active) {
            if (has_pos && px > 250.0f && pz > 250.0f) {
                g_bot.day1_saw_rco_outdoor = true;
            }
            g_bot.day1_outdoor_free_start = frame;
            if (pulse_window(dt, 18u, 0u, 4u)) b |= BTN_MASK(BOT_BTN_A);
            break;
        }
        if (!has_pos || frame_draws < 46u) {
            g_bot.day1_outdoor_free_start = frame;
            break;
        }
        if (px < 250.0f && pz < 250.0f) {
            // Still inside Tent (Scene #12)!
            // If py > 1.0f, we're still lying on top of the Camping Cot -> roll off by cycling E/W/S/N!
            // Once on the Tent floor (py <= 1.0f), steer straight out the South exit door (160, 235)!
            if (py > 1.0f) {
                uint64_t r = (frame / 30u) % 4u;
                if (r == 0u)      { lx =  32767; ly =      0; }
                else if (r == 1u) { lx = -32767; ly =      0; }
                else if (r == 2u) { lx =      0; ly = -32767; }
                else              { lx =      0; ly =  32767; }
            } else {
                b |= BTN_MASK(BOT_BTN_B);
                steer_toward(px, pz, 160.0f, 235.0f, g_bot.stuck_count, &lx, &ly);
            }
            g_bot.day1_outdoor_free_start = frame;
            break;
        }
        // Outside on Day 1 MainField! Wait 90 frames of !ev_active so Tom Nook's front-of-tent
        // cutscene has a chance to trigger & complete before we start free roaming & saving!
        if (g_bot.day1_outdoor_free_start == 0u) g_bot.day1_outdoor_free_start = frame;
        uint64_t wait_f = (frame >= g_bot.day1_outdoor_free_start) ? (frame - g_bot.day1_outdoor_free_start) : 0;
        if (!g_bot.day1_roam_started) {
            if (wait_f < 90u) {
                if (!g_bot.day1_saw_rco_outdoor && wait_f >= 30u && pulse_window(wait_f, 20u, 0u, 4u)) {
                    b |= BTN_MASK(BOT_BTN_A);
                }
                break;
            }
            g_bot.day1_roam_started = true;
            g_bot.day1_roam_start = frame;
            g_bot.day1_start_x = px;
            g_bot.day1_start_z = pz;
            LOG("[bot] MILESTONE: Day 1 FREE ROAM started on MainField at pos=(%.1f, %.1f) draws=%u (saw_rco=%d)!\n",
                px, pz, (unsigned)frame_draws, g_bot.day1_saw_rco_outdoor ? 1 : 0);
        }
        uint64_t rdt = frame - g_bot.day1_roam_start;
        if (rdt < 100u)      { b |= BTN_MASK(BOT_BTN_B); ly = -32767; } // South
        else if (rdt < 200u) { b |= BTN_MASK(BOT_BTN_B); lx =  32767; } // East
        else if (rdt < 300u) { b |= BTN_MASK(BOT_BTN_B); ly =  32767; } // North
        else if (rdt < 400u) { b |= BTN_MASK(BOT_BTN_B); lx = -32767; } // West
        else {
            LOG("[bot] MILESTONE: Day 1 FREE ROAM verified! start=(%.1f,%.1f) end=(%.1f,%.1f) draws=%u -> Save!\n",
                g_bot.day1_start_x, g_bot.day1_start_z, px, pz, (unsigned)frame_draws);
            set_phase_locked(PHASE_SAVE_AND_EXIT, "Day 1 free roam complete -> save");
        }
        break;
    }

    case PHASE_SAVE_AND_EXIT:
        // Press Minus to open Save & End menu, then A to confirm save
        if (!ev_active && pulse_window(dt, 180u, 10u, 6u)) {
            b |= BTN_MASK(BOT_BTN_MINUS);
        } else if (ev_active && pulse_window(dt, 22u, 0u, 5u)) {
            b |= BTN_MASK(BOT_BTN_A);
        } else if (!ev_active && dt >= 40u && pulse_window(dt, 30u, 0u, 5u)) {
            b |= BTN_MASK(BOT_BTN_A);
        }
        break;

    case PHASE_DONE:
        break;
    }

    g_bot.out_buttons    = b;
    g_bot.out_lx         = lx;
    g_bot.out_ly         = ly;
    g_bot.out_rx         = rx;
    g_bot.out_ry         = ry;
    g_bot.out_touch_down = td;
    g_bot.out_touch_x    = tx;
    g_bot.out_touch_y    = ty;

    if ((frame % 120u) == 0u) {
        LOG("[bot] heartbeat f=%llu phase=%s ui=%d scene=%u draws=%u ev=%d pos=(%.1f,%.1f,%.1f) tgt=(%.1f,%.1f) stuck=%u btn=0x%llx stick=(%d,%d) last_ev='%s'\n",
            (unsigned long long)frame, phase_to_str(g_bot.phase), (int)g_bot.ui_overlay,
            (unsigned)g_bot.scene_count, (unsigned)frame_draws, ev_active ? 1 : 0,
            has_pos ? px : 0.0f, has_pos ? py : 0.0f, has_pos ? pz : 0.0f,
            has_plaza ? plx : 0.0f, has_plaza ? plz : 0.0f, (unsigned)g_bot.stuck_count,
            (unsigned long long)b, (int)lx, (int)ly, g_bot.last_ev);
    }
    wiiu_mutex_unlock(g_bot.lock);
}

void acnh_bot_apply_npad(uint64_t *buttons, int32_t *lx, int32_t *ly,
                         int32_t *rx, int32_t *ry) {
    if (!g_bot.enabled || !g_bot.lock) return;
    wiiu_mutex_lock(g_bot.lock);
    if (buttons) *buttons |= g_bot.out_buttons;
    if (lx && g_bot.out_lx != 0) *lx = g_bot.out_lx;
    if (ly && g_bot.out_ly != 0) *ly = g_bot.out_ly;
    if (rx && g_bot.out_rx != 0) *rx = g_bot.out_rx;
    if (ry && g_bot.out_ry != 0) *ry = g_bot.out_ry;
    wiiu_mutex_unlock(g_bot.lock);
}

void acnh_bot_apply_touch(bool *down, int32_t *x, int32_t *y) {
    if (!g_bot.enabled || !g_bot.lock) return;
    wiiu_mutex_lock(g_bot.lock);
    if (g_bot.out_touch_down) {
        if (down) *down = true;
        if (x) *x = g_bot.out_touch_x;
        if (y) *y = g_bot.out_touch_y;
    }
    wiiu_mutex_unlock(g_bot.lock);
}
