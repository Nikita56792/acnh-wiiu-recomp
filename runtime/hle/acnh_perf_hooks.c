// ACNH v1.0.0 Engine CPU Pass-Gating, Havok Cloth Throttling, Smart Small-Prop Culling,
// Phase 2 Environment/Spawner/Water Caching & Phase 3 Dense-Island Checkerboard Staggering.
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe: every guest memory read/write uses le_ld*/le_st*
// helpers from guest_mem.h with strict VA range validation.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "acnh_perf_hooks.h"
#include "cpu.h"
#include "guest_mem.h"

#ifndef ACNH_PERF_HOOKS_STANDALONE
#include "rt.h"
#include "wiiu_platform.h"
#define PERF_VA_LO GUEST_LO
#define PERF_VA_HI GUEST_HI
#define ACNH_PERF_CLOCK_GOT_VA    0x042d1cd0ull
#define ACNH_PERF_FRUSTUM_GOT_VA  0x042d0780ull
#define ACNH_PERF_RENDERER_GOT_VA 0x042e8158ull
#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
#define perf_sqrtf(x) __ieee754_sqrtf(x)
#else
#define perf_sqrtf(x) sqrtf(x)
#endif
// Optional Tier-9A native C HLE for 0x0178e580 (weak so linking works with or without t9).
__attribute__((weak)) extern void hle_game_0178e580(Cpu *c);
// Wave 25: Tier-17 native C HLE for 0x0311eda0 (hclSimulateOperator::operate).
// acnh_perf_register() runs after game_hot_hle_t17_cloth_register(), so call it directly!
extern void hle_game_0311eda0(Cpu *c);
// Wave 20: sync deferred SoundUpdate at frame-end (0x02c70310) before next frame's TaskMgr::beforeCalc
extern void game_hot_hle_t14_sync_deferred_sound(Cpu *c);
#else
// Standalone host unit-test shims (provided by tools/test_acnh_perf_hooks.py)
#define LOG(...) ((void)0)
#define PERF_VA_LO 0x00001000ull
#define PERF_VA_HI 0x80000000ull
#define ACNH_PERF_CLOCK_GOT_VA    0x0000f000ull
#define ACNH_PERF_FRUSTUM_GOT_VA  0x0000f008ull
#define ACNH_PERF_RENDERER_GOT_VA 0x0000f010ull
#define perf_sqrtf(x) sqrtf(x)
GuestFn  dispatch_lookup(uint64_t addr);
void     guest_call(Cpu *c, uint64_t addr);
void     hle_override(uint64_t guest_addr, void (*fn)(Cpu *c), const char *name);
uint64_t wiiu_time_ns(void);
#endif

#define ACNH_CLOTH_SEEN_SLOTS         64u
#define ACNH_PHIVE_CLOTH_SLOTS        64u
#define ACNH_SEEN_256_SLOTS           256u
#define ACNH_ACTOR_AGE_SETS           1024u
#define ACNH_MSYNC_SETS               1024u
#define ACNH_ENVPAL_CACHE_SLOTS       4u
#define ACNH_PANORAMA_ENV_CACHE_SLOTS 8u
#define ACNH_SKY_ATMO_CACHE_SLOTS     2u

// Target 30 Hz simulation tick period in nanoseconds (1,000,000,000 / 30)
#define ACNH_TICK_NS 33333333ull
// Minimum draws for distant small-prop / tiny-shadow culling (dense Island only, never Airport/interiors)
#define ACNH_PROP_CULL_MIN_DRAWS 250u
// Minimum draws for Phase 2 environment/spawner/water decimation (active 3D island)
#define ACNH_PHASE2_MIN_DRAWS    300u
// Minimum draws & pressure for Phase 3 checkerboard 15 Hz staggering
#define ACNH_PHASE3_MIN_DRAWS    400u
#define ACNH_PHASE3_MIN_PRESSURE 0.45f
// Only engage wall-clock self-clock fallback if acnh_perf_on_frame_end() has been silent > 2 s
#define ACNH_EXT_FRAME_TIMEOUT_MS 2000

// ============================================================================
// Internal state
// ============================================================================

typedef struct EnvPaletteCacheSlot {
    uint64_t obj_va;
    uint64_t last_run_frame;
    uint32_t pal_sig;
    float    last_tod;
    bool     valid;
} EnvPaletteCacheSlot;

typedef struct PanoramaEnvCacheSlot {
    uint64_t dst_va;
    uint64_t src_a;
    uint64_t src_b;
    uint64_t last_run_frame;
    float    last_t;
    bool     valid;
} PanoramaEnvCacheSlot;

typedef struct SkyAtmoCacheSlot {
    uint64_t obj_va;
    uint64_t last_run_frame;
    float    in_x, in_y, in_z;
    uint32_t out_v0, out_v1, out_v2, out_v3;
    bool     valid;
} SkyAtmoCacheSlot;

typedef struct ActorAgeEntry {
    volatile uint32_t va;
    volatile uint32_t first_frame;
    volatile uint32_t last_frame;
} ActorAgeEntry;

typedef struct McCullPosEntry {
    uint32_t mc_va;
    uint32_t last_frame;
    uint32_t px_bits;
    uint32_t py_bits;
    uint32_t pz_bits;
} McCullPosEntry;

typedef struct MsyncEntry {
    uint32_t mc_va;
    uint32_t first_frame;
    uint32_t last_frame;
    uint32_t xf_va;
    uint32_t model_va;
    uint32_t mtx_sig;
    uint8_t  rot[24];
    uint8_t  scale_sec[12];
} MsyncEntry;

typedef struct PhiveClothEntry {
    uint32_t cloth_va;
    uint32_t first_frame;
    uint32_t last_frame;
    uint32_t calls_in_frame;
    float    pending_dt; // timestep of a skipped manager call, consumed by the next real call
} PhiveClothEntry;

typedef struct AcnhPerfState {
    bool     initialized;
    volatile uint32_t cur_frame;     // Single-word atomic on PPC32 (Core 0 writes, Core 1 reads)
    uint32_t external_frame_seq;     // Incremented by acnh_perf_on_frame_end()
    uint32_t last_external_frame_ms; // wiiu_time_ns()/1e6 at last acnh_perf_on_frame_end() (atomic word on PPC32)
    bool     has_external_frame;     // True once acnh_perf_on_frame_end() has been called
    uint32_t warmup_remaining;
    uint32_t last_frame_draws;
    bool     was_in_3d;
    float    cpu_ema_ms;
    float    pressure;               // Hysteresis-smoothed [0.0 .. 1.0]

    // DepthShadow (0x02aa1200 draw + 0x02aa1380 calc lockstep) tracking
    uint64_t last_shadow_obj;
    uint64_t last_shadow_draw_frame;
    uint64_t last_shadow_eval_frame;
    bool     has_shadow_drawn;
    bool     shadow_skip_this_frame;
    uint32_t shadow_static_streak;
    bool     has_prev_shadow_mtx;
    uint8_t  prev_shadow_mtx[64];

    // Wave 21 Layer3D SSAO (0x02b26ad0/ca0) & Planar Reflection (0x02b1eb10/b80) skip flags
    // + Wave 24 hysteresis latches (prevent frame-to-frame ON/OFF flashing near threshold)
    // + Wave 24 ssao_obj+0x6c8 save/clear to prevent ShadowMask RT/Tex feedback loop on freed TexA
    bool     ssao_skipped_this_frame;
    bool     refl_skipped_this_frame;
    bool     ssao_cut_latched;
    bool     refl_cut_latched;
    uint64_t ssao_saved_obj;
    uint8_t  ssao_saved_en;

    // EnvMap / CubeMap (0x02b205a0) tracking
    uint64_t last_envmap_obj;
    uint64_t last_envmap_draw_frame;

    // Reflection delegate (0x02aee9e0) tracking
    uint64_t last_refl_draw_frame;

    // WorldAoMap lockstep gate (0x017a0d00 setCenter + 0x0179fb50 drawImpl)
    uint64_t last_worldao_obj;
    uint64_t last_worldao_draw_frame;
    uint64_t last_worldao_eval_frame;
    bool     has_worldao_drawn;
    bool     worldao_skip_this_frame;
    bool     has_worldao_in_pos;
    float    last_worldao_in_x;
    float    last_worldao_in_z;
    float    last_worldao_snapped_x;
    float    last_worldao_snapped_z;

    // Unconditional live camera/player center captured on EVERY 0x017a0d00 entry
    // (even on skipped WorldAoMap frames) for fallback distance-shielded Phase 3 stagger.
    float         live_center_x;
    float         live_center_y;
    float         live_center_z;
    volatile bool has_live_center;

    // True live 3D main camera captured from sead::LookAtCamera::doUpdateMatrix (0x029a5230)
    float             cam_eye_x, cam_eye_y, cam_eye_z;
    float             cam_at_x,  cam_at_y,  cam_at_z;
    float             cam_prev_eye_x, cam_prev_eye_y, cam_prev_eye_z;
    float             cam_prev_at_x,  cam_prev_at_y,  cam_prev_at_z;
    float             cam_view_r0[4];
    float             cam_view_r1[4];
    float             cam_view_r2[4];
    float             cam_move_dist;
    uint32_t          cam_last_update_frame;
    volatile uint32_t cam_cut_cooldown;
    volatile bool     has_live_cam;

    // Real-time 30 Hz catch-up state (0x02c70310)
    uint64_t prev_proc_frame_ns;
    uint64_t catchup_debt_ns;
    uint32_t catchup_cooldown;
    bool     in_catchup_tick;        // Re-entrancy guard

    // First-seen hclClothInstance* table (guarantees every newly spawned cloth runs frame 0!)
    uint32_t cloth_seen_inst[ACNH_CLOTH_SEEN_SLOTS];

    // Phase 2 caches & state
    EnvPaletteCacheSlot envpal_cache[ACNH_ENVPAL_CACHE_SLOTS];
    SkyAtmoCacheSlot    sky_atmo_cache[ACNH_SKY_ATMO_CACHE_SLOTS];
    uint64_t            last_weather_obj;
    uint64_t            last_weather_frame;
    uint32_t            last_weather_date_word;
    uint8_t             last_weather_hour;
    float               last_weather_wind;
    bool                has_weather_run;
    uint64_t            last_water_obj;
    uint64_t            last_water_frame;
    bool                has_water_run;

    // Wave 16 Phase-2 state
    uint64_t            last_putitem_obj;
    uint64_t            last_putitem_frame;
    bool                has_putitem_run;
    uint64_t            last_procgrass_obj;
    uint64_t            last_procgrass_frame;
    bool                has_procgrass_run;
    uint64_t            last_wthr_bb_frame;
    bool                has_wthr_bb_run;

    // Wave 17 env/audio/model-cull state
    uint32_t            skydome_seen_inst[ACNH_CLOTH_SEEN_SLOTS];
    uint64_t            last_sky_env_obj;
    uint64_t            last_sky_env_frame;
    uint64_t            last_sky_env_clock_min;
    bool                has_sky_env_run;
    bool                has_sky_env_clock;
    uint32_t            sound_seen_inst[ACNH_SEEN_256_SLOTS];

    // Wave 18 PanoramaEnv ParamList lerp cache
    PanoramaEnvCacheSlot pan_cache[ACNH_PANORAMA_ENV_CACHE_SLOTS];

    // Phase 3 first-seen / warmup tables (W29: 4-way x 1024 = 4096 entries w/ LRU eviction)
    uint32_t            skel_seen_inst[ACNH_SEEN_256_SLOTS];
    ActorAgeEntry       actor_age[ACNH_ACTOR_AGE_SETS][2];
    ActorAgeEntry       mc_age[ACNH_ACTOR_AGE_SETS][4];
    McCullPosEntry      mc_pos_cache[ACNH_ACTOR_AGE_SETS][4];

    // Wave 20/29 ModelComponent::syncTransform (4-way x 1024 = 4096 LRU) & PhiveCloth tracking
    MsyncEntry          msync_cache[ACNH_MSYNC_SETS][4];
    PhiveClothEntry     phive_cloth[ACNH_PHIVE_CLOTH_SLOTS];
} AcnhPerfState;

static AcnhPerfConfig s_cfg;
static AcnhPerfState  s_st;
static AcnhPerfStats  s_stats;
static bool           s_gate_model_sync_t2 = false; // W24: Tier-2 behind-cam 6 Hz msync OFF by default (opt-in for tests)
static volatile uint8_t s_in_phive_cloth_active[32];

static inline uint32_t perf_cpu_slot(const Cpu *c) {
    uintptr_t p = (uintptr_t)c;
    return (uint32_t)((p >> 10) ^ (p >> 15)) & 31u;
}

static inline bool perf_va_ok(uint64_t va, uint64_t len) {
    return va >= PERF_VA_LO && len <= PERF_VA_HI && va <= PERF_VA_HI - len;
}

static inline float clamp_f32(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline uint32_t f32_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static void perf_set_defaults(AcnhPerfConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->enabled                     = true;
    cfg->gate_depth_shadow           = false; // Moving casters need a fresh map every frame.
    cfg->gate_depth_shadow_calc      = false; // Keep calc/draw full-rate together.
    cfg->gate_depth_shadow_cb        = false; // Prefer atomic 0x02aa1200 over delegate-only 0x02b23970
    cfg->gate_envmap                 = true;
    cfg->gate_reflection             = false; // OFF by default: reflection_color is DynTex-aliased!
    cfg->gate_havok_cloth            = false; // W24: OFF — native C HLE runs 100% full-rate 30 Hz cloth without hair/shirt lag
    cfg->gate_worldao                = true;  // Lockstep gate on WorldAoMap::setCenter + drawImpl (0x017a0d00/0x0179fb50)
    cfg->enable_realtime_catchup     = false; // OFF: calc-without-draw causes CPU spiral and DynTex list issues in cCharaMake
    cfg->enable_small_prop_cull      = false; // W23: OFF — FldUnit grass tiles have spr=7.071 (< 7.5f) and PlayerBody FSHPs have spr=0.36..5.83, causing missing rectangular ground patches!

    // Phase 2 defaults
    cfg->gate_env_palette            = true;
    cfg->gate_sky_atmo               = false; // Direction tolerance is approximate, with no output interpolation.
    cfg->gate_spawners               = true;
    cfg->gate_weather_clear          = true;
    cfg->gate_water_wave             = false; // Holding the mesh slot freezes visible wave motion.
    cfg->gate_putitem_priority       = true;
    cfg->gate_proc_grass             = false; // W22: OFF — 0x0166b970 is FieldUnitModelMgr::calc (flips per-instance UBO parity, resets instance cursor, writes tree-wave/wind UBO params); skipping it caused field-wide flicker + black trees
    cfg->gate_field_outside          = true;
    cfg->gate_weather_bb             = false; // Publish current wind/weather every frame.

    // Wave 17 defaults
    cfg->gate_model_cull             = true;  // W25: ON — exact stationary already-visible (prev_vis==1 && main_vis==1) fast-return ONLY (prev_vis==0 skip removed: 0 pop-in, 0 shadow flicker)
    cfg->gate_skydome                = false; // CPU sky state feeds the full-rate UBO path.
    cfg->gate_sky_env_ctrl           = false; // Cloud/environment motion has no interpolation between skipped ticks.
    cfg->gate_sound_atten            = true;  // 3D Sound Emitter attenuation 0x020410c0 (15 Hz checkerboard)

    // Wave 18 defaults
    cfg->gate_comp_vtable            = true;  // W25: ON — strictly non-visual components ONLY (XLink, Clock, LocalWind; Body/FtrActionRoot/Field/ModelBindLight removed)
    cfg->gate_panorama_env           = false; // Lerp parameters must track the current input every frame.

    // Wave 20 defaults
    cfg->gate_sound_update           = true;  // Built-in 15 Hz SoundUpdate skip flag (+0x1a96d8) in SoundMgr::calc 0x02055e70
    cfg->gate_model_sync             = true;  // Exact static dirty-check Tier 1 on 0x01044d00 (Tier 2 behind-cam OFF by default in W24)
    cfg->gate_phive_cloth            = false; // W24: OFF — nz<-12 live-cam anomaly skipped 50% of on-screen cloth; full-rate 30 Hz eliminates hair/shirt lag

    // Wave 21 defaults
    cfg->gate_ssao                   = true;  // Clean SSAO pass cut (0x02b26ad0/ca0 -> fallback slot 15 WHITE, w/ W24 hysteresis)
    cfg->gate_planar_refl            = true;  // Clean Planar Reflection pass cut (0x02b1eb10/b80 -> fallback slot 13 BLACK, w/ W24 hysteresis)

    // Phase 3 defaults
    cfg->enable_actor_phase_stagger  = false; // W24: OFF — eliminates lower-FPS ambient animations (butterflies/fish/windmills/flags/waterfalls)
    cfg->enable_foliage_stagger      = false; // Skips lose fixed-step UV/yaw time and can delay first height snap.
    cfg->enable_skel_stagger         = false; // W24: OFF — eliminates choppy skeleton updates

    cfg->warmup_frames               = 10u;   // ~0.33s unthrottled settle on scene entry
    cfg->island_draw_threshold       = 400u;
    cfg->scene_3d_draw_threshold     = 55u;   // Loading/2D <= 41; Airport 3D 65..102; Island 500..1200

    cfg->cpu_pressure_lo_ms          = 25.0f; // Target EMA <= 26 ms for 30 FPS (33.3 ms budget)
    cfg->cpu_pressure_hi_ms          = 35.0f;

    cfg->shadow_cadence_normal       = 1u;    // Preserve moving object shadow cadence.
    cfg->shadow_cadence_static       = 1u;    // A static camera does not imply static shadow casters.
    cfg->shadow_cut_threshold        = 2.5f;

    cfg->envmap_frame_interval       = 4u;    // 1 face every 4 frames
    cfg->envmap_heavy_interval       = 12u;   // 1 face every 12 frames under heavy CPU

    cfg->cloth_cadence_normal        = 2u;    // 15 Hz in Airport (pressure >= 0.35) & Island
    cfg->cloth_cadence_heavy         = 3u;    // 10 Hz on dense Island when CPU >= 35 ms

    cfg->worldao_cadence_moving      = 8u;    // 3.75 Hz while moving (eliminates 2,100-draw hitches)
    cfg->worldao_cadence_static      = 24u;   // 1.25 Hz when camera/player static (dist < 0.05)
    cfg->worldao_cut_dist            = 15.0f; // Out of 100-unit half-range; force immediate refresh on cut/teleport

    cfg->catchup_min_interval_frames = 3u;
    cfg->catchup_min_dt_ms           = 34.5f;
    cfg->catchup_max_dt_ms           = 55.0f;

    cfg->prop_cull_max_radius        = 7.5f;  // Strict shield: terrain/buildings/trees/villagers >= 8..100+
    cfg->prop_cull_min_dist          = 80.0f; // Foreground & midground 100% untouched
    cfg->prop_cull_max_ang           = 0.048f;
    cfg->prop_cull_far_tighten       = 0.30f; // Up to 30% far tighten for spr < 6.5 props
    cfg->shadow_prop_max_radius      = 7.5f;  // Covers flowers/weeds (5.0..7.4); trees/buildings/villagers >= 8.0 untouched!
    cfg->shadow_prop_min_dist        = 60.0f; // Distance guard (nz >= 60.0 at pres >= 0.35)
}

static void perf_reset_scene_caches(void) {
    s_st.has_prev_shadow_mtx     = false;
    s_st.shadow_static_streak    = 0u;
    s_st.has_shadow_drawn        = false;
    s_st.shadow_skip_this_frame  = false;
    s_st.last_shadow_eval_frame  = 0ull;
    s_st.ssao_skipped_this_frame = false;
    s_st.refl_skipped_this_frame = false;
    s_st.ssao_cut_latched        = false;
    s_st.refl_cut_latched        = false;
    s_st.last_worldao_eval_frame = 0ull;
    s_st.has_worldao_drawn       = false;
    s_st.worldao_skip_this_frame = false;
    s_st.has_worldao_in_pos      = false;
    s_st.has_live_center         = false;
    s_st.has_live_cam            = false;
    s_st.cam_cut_cooldown        = 0u;
    s_st.cam_move_dist           = 0.0f;
    s_st.cam_last_update_frame   = 0u;
    s_st.catchup_debt_ns         = 0ull;
    s_st.has_weather_run         = false;
    s_st.has_water_run           = false;
    s_st.has_putitem_run         = false;
    s_st.has_procgrass_run       = false;
    s_st.has_wthr_bb_run         = false;
    s_st.has_sky_env_run         = false;
    s_st.has_sky_env_clock       = false;
    memset(s_st.cloth_seen_inst,   0, sizeof s_st.cloth_seen_inst);
    memset(s_st.envpal_cache,      0, sizeof s_st.envpal_cache);
    memset(s_st.pan_cache,         0, sizeof s_st.pan_cache);
    memset(s_st.sky_atmo_cache,    0, sizeof s_st.sky_atmo_cache);
    memset(s_st.skydome_seen_inst, 0, sizeof s_st.skydome_seen_inst);
    memset(s_st.sound_seen_inst,   0, sizeof s_st.sound_seen_inst);
    memset(s_st.skel_seen_inst,    0, sizeof s_st.skel_seen_inst);
    memset(s_st.msync_cache,       0, sizeof s_st.msync_cache);
    memset(s_st.mc_pos_cache,      0, sizeof s_st.mc_pos_cache);
    memset(s_st.phive_cloth,       0, sizeof s_st.phive_cloth);
    for (uint32_t i = 0u; i < ACNH_ACTOR_AGE_SETS; i++) {
        s_st.actor_age[i][0].va          = 0u;
        s_st.actor_age[i][0].first_frame = 0u;
        s_st.actor_age[i][0].last_frame  = 0u;
        s_st.actor_age[i][1].va          = 0u;
        s_st.actor_age[i][1].first_frame = 0u;
        s_st.actor_age[i][1].last_frame  = 0u;
        for (uint32_t w = 0u; w < 4u; w++) {
            s_st.mc_age[i][w].va          = 0u;
            s_st.mc_age[i][w].first_frame = 0u;
            s_st.mc_age[i][w].last_frame  = 0u;
        }
    }
}

static void perf_ensure_init(void) {
    if (s_st.initialized) return;
    perf_set_defaults(&s_cfg);
    s_gate_model_sync_t2  = false;
    memset(&s_st, 0, sizeof s_st);
    memset(&s_stats, 0, sizeof s_stats);
    s_st.warmup_remaining = s_cfg.warmup_frames;
    s_st.initialized      = true;
}

void acnh_perf_init(void) {
    perf_set_defaults(&s_cfg);
    s_gate_model_sync_t2  = false;
    memset(&s_st, 0, sizeof s_st);
    memset(&s_stats, 0, sizeof s_stats);
    s_st.warmup_remaining = s_cfg.warmup_frames;
    s_st.initialized      = true;
}

void acnh_perf_set_model_sync_t2(bool en) {
    perf_ensure_init();
    s_gate_model_sync_t2 = en;
}

void acnh_perf_reset_stats(void) {
    perf_ensure_init();
    memset(&s_stats, 0, sizeof s_stats);
    s_stats.warmup_remaining = s_st.warmup_remaining;
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = s_st.cpu_ema_ms;
    s_stats.pressure         = s_st.pressure;
}

void acnh_perf_notify_scene_change(void) {
    perf_ensure_init();
    s_st.warmup_remaining        = s_cfg.warmup_frames;
    s_st.catchup_cooldown        = s_cfg.catchup_min_interval_frames;
    s_st.pressure                = 0.0f;
    perf_reset_scene_caches();
    s_stats.warmup_remaining     = s_st.warmup_remaining;
}

void acnh_perf_get_config(AcnhPerfConfig *out) {
    perf_ensure_init();
    if (out) *out = s_cfg;
}

void acnh_perf_set_config(const AcnhPerfConfig *cfg) {
    perf_ensure_init();
    if (!cfg) return;
    s_cfg = *cfg;
    if (s_cfg.shadow_cadence_normal  == 0u) s_cfg.shadow_cadence_normal  = 1u;
    if (s_cfg.shadow_cadence_static  == 0u) s_cfg.shadow_cadence_static  = 1u;
    if (s_cfg.envmap_frame_interval  == 0u) s_cfg.envmap_frame_interval  = 1u;
    if (s_cfg.envmap_heavy_interval  == 0u) s_cfg.envmap_heavy_interval  = 1u;
    if (s_cfg.cloth_cadence_normal   == 0u) s_cfg.cloth_cadence_normal   = 1u;
    if (s_cfg.cloth_cadence_heavy    == 0u) s_cfg.cloth_cadence_heavy    = 1u;
    if (s_cfg.worldao_cadence_moving == 0u) s_cfg.worldao_cadence_moving = 1u;
    if (s_cfg.worldao_cadence_static == 0u) s_cfg.worldao_cadence_static = 1u;
    if (s_cfg.cpu_pressure_hi_ms <= s_cfg.cpu_pressure_lo_ms) {
        s_cfg.cpu_pressure_hi_ms = s_cfg.cpu_pressure_lo_ms + 1.0f;
    }
}

void acnh_perf_get_stats(AcnhPerfStats *out) {
    perf_ensure_init();
    if (!out) return;
    s_stats.warmup_remaining = s_st.warmup_remaining;
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = s_st.cpu_ema_ms;
    s_stats.pressure         = s_st.pressure;
    s_stats.catchup_debt_ns  = s_st.catchup_debt_ns;
    *out = s_stats;
}

// W22: per-phase main-thread timer accumulators (see acnh_perf_hooks.h). Monotonic; the
// logger diffs against s_phase_prev so the main-thread writer is never reset under its feet.
AcnhPhaseTimers g_acnh_phase_timers;
static AcnhPhaseTimers s_phase_prev;

void acnh_phase_timers_snapshot_and_reset(AcnhPhaseSnapshot *out) {
    if (!out) return;
    for (uint32_t i = 0u; i < (uint32_t)ACNH_PH_COUNT; i++) {
        uint32_t cur = g_acnh_phase_timers.acc[i];
        uint32_t d   = cur - s_phase_prev.acc[i];
        s_phase_prev.acc[i] = cur;
        out->us[i] = (uint32_t)(((uint64_t)d * 1024ull) / 1000ull);
    }
#define W22_PH_DELTA(field)                                      \
    do {                                                         \
        uint32_t cur_ = g_acnh_phase_timers.field;               \
        out->field = cur_ - s_phase_prev.field;                  \
        s_phase_prev.field = cur_;                               \
    } while (0)
    W22_PH_DELTA(amc_calls);
    W22_PH_DELTA(jq_calls);
    W22_PH_DELTA(eui_calls);
    W22_PH_DELTA(eui_nm_calls);
    W22_PH_DELTA(grp_claims);
    W22_PH_DELTA(grp_runs);
#undef W22_PH_DELTA
}

void acnh_perf_log_stats(void) {
    perf_ensure_init();
    // W22: split into 3 lines (each < 400 chars; logger truncates at 512) so the w20/w21 tail
    // is no longer cut off. Line 1 keeps the exact "[perf-hooks] f=.. | " prefix parsed by
    // tools/wiiu_perf_model.py.
    LOG("[perf-hooks] f=%llu cpu_ema=%.1fms pres=%.2f draws=%u warm=%u | "
        "shd=%llu/%llu(calc=%llu/%llu cuts=%llu) env=%llu/%llu(clamp=%llu) cloth=%llu/%llu "
        "wao=%llu/%llu(cuts=%llu) prop_cull=%llu/%llu(shd=%llu)\n",
        (unsigned long long)s_stats.frames_observed,
        s_st.cpu_ema_ms, s_st.pressure, s_st.last_frame_draws, s_st.warmup_remaining,
        (unsigned long long)s_stats.shadow_runs,
        (unsigned long long)s_stats.shadow_skips,
        (unsigned long long)s_stats.shadow_calc_runs,
        (unsigned long long)s_stats.shadow_calc_skips,
        (unsigned long long)s_stats.shadow_camera_cuts,
        (unsigned long long)s_stats.envmap_runs,
        (unsigned long long)s_stats.envmap_skips,
        (unsigned long long)s_stats.envmap_faces_clamped,
        (unsigned long long)s_stats.cloth_runs,
        (unsigned long long)s_stats.cloth_skips,
        (unsigned long long)s_stats.worldao_runs,
        (unsigned long long)s_stats.worldao_skips,
        (unsigned long long)s_stats.worldao_cuts,
        (unsigned long long)s_stats.prop_cull_culled,
        (unsigned long long)s_stats.prop_cull_tested,
        (unsigned long long)s_stats.shadow_prop_culled);
    LOG("[perf-hooks2] p2: pal=%llu/%llu sky=%llu/%llu spw=%llu/%llu wthr=%llu/%llu wav=%llu/%llu "
        "put=%llu/%llu grs=%llu/%llu out=%llu/%llu wbb=%llu/%llu "
        "skyd=%llu/%llu senv=%llu/%llu snd=%llu/%llu pan=%llu/%llu\n",
        (unsigned long long)s_stats.env_palette_runs,
        (unsigned long long)s_stats.env_palette_skips,
        (unsigned long long)s_stats.sky_atmo_runs,
        (unsigned long long)s_stats.sky_atmo_skips,
        (unsigned long long)s_stats.spawner_runs,
        (unsigned long long)s_stats.spawner_skips,
        (unsigned long long)s_stats.weather_runs,
        (unsigned long long)s_stats.weather_skips,
        (unsigned long long)s_stats.water_wave_runs,
        (unsigned long long)s_stats.water_wave_skips,
        (unsigned long long)s_stats.putitem_runs,
        (unsigned long long)s_stats.putitem_skips,
        (unsigned long long)s_stats.procgrass_runs,
        (unsigned long long)s_stats.procgrass_skips,
        (unsigned long long)s_stats.outside_runs,
        (unsigned long long)s_stats.outside_skips,
        (unsigned long long)s_stats.wthr_bb_runs,
        (unsigned long long)s_stats.wthr_bb_skips,
        (unsigned long long)s_stats.skydome_runs,
        (unsigned long long)s_stats.skydome_skips,
        (unsigned long long)s_stats.sky_env_runs,
        (unsigned long long)s_stats.sky_env_skips,
        (unsigned long long)s_stats.sound_atten_runs,
        (unsigned long long)s_stats.sound_atten_skips,
        (unsigned long long)s_stats.panorama_env_runs,
        (unsigned long long)s_stats.panorama_env_skips);
    LOG("[perf-hooks3] p3: act=%llu comp=%llu fol=%llu skel=%llu mcull=%llu/%llu | "
        "w20: sndupd=%llu/%llu msync=%llu/%llu(t2=%llu) pcloth=%llu/%llu | "
        "w21: ssao=%llu/%llu refl=%llu/%llu\n",
        (unsigned long long)s_stats.actor_phase_skips,
        (unsigned long long)s_stats.comp_skips,
        (unsigned long long)s_stats.foliage_skips,
        (unsigned long long)s_stats.skel_skips,
        (unsigned long long)s_stats.model_cull_runs,
        (unsigned long long)s_stats.model_cull_skips,
        (unsigned long long)s_stats.sound_update_runs,
        (unsigned long long)s_stats.sound_update_skips,
        (unsigned long long)s_stats.msync_runs,
        (unsigned long long)s_stats.msync_skips,
        (unsigned long long)s_stats.msync_t2_skips,
        (unsigned long long)s_stats.phive_cloth_runs,
        (unsigned long long)s_stats.phive_cloth_skips,
        (unsigned long long)s_stats.ssao_runs,
        (unsigned long long)s_stats.ssao_skips,
        (unsigned long long)s_stats.refl_runs,
        (unsigned long long)s_stats.refl_skips);

#if ACNH_PHASE_TIMERS
    {
        // W22: "[phase]" per-frame averages (ms/frame over the 5 s window; main thread only).
        AcnhPhaseSnapshot ps;
        acnh_phase_timers_snapshot_and_reset(&ps);
        uint32_t nf    = ps.amc_calls ? ps.amc_calls : 1u;
        float    inv_f = 1e-3f / (float)nf;
        (void)inv_f; // LOG() is a no-op in the standalone host unit-test build
        LOG("[phase] f=%u amc=%.2f lst=%.2f p0=%.2f p1=%.2f pre=%.2f p23=%.2f grp=%.2f(%u/%u) "
            "bar=%.2f jq=%.2f(n=%u) eui=%.2f(n=%u nm=%u) ms/f\n",
            (unsigned)ps.amc_calls,
            (float)ps.us[ACNH_PH_AMC] * inv_f,
            (float)ps.us[ACNH_PH_LST] * inv_f,
            (float)ps.us[ACNH_PH_P0] * inv_f,
            (float)ps.us[ACNH_PH_P1] * inv_f,
            (float)ps.us[ACNH_PH_PRE] * inv_f,
            (float)ps.us[ACNH_PH_P23] * inv_f,
            (float)ps.us[ACNH_PH_GRP] * inv_f,
            (unsigned)ps.grp_claims, (unsigned)ps.grp_runs,
            (float)ps.us[ACNH_PH_BAR] * inv_f,
            (float)ps.us[ACNH_PH_JQ] * inv_f,
            (unsigned)ps.jq_calls,
            (float)ps.us[ACNH_PH_EUI] * inv_f,
            (unsigned)ps.eui_calls, (unsigned)ps.eui_nm_calls);
    }
#endif
}

// ============================================================================
// Per-frame telemetry update (with smooth EMA + hysteresis + scene-load warmup)
// ============================================================================

static void perf_update_pressure(float cpu_ms) {
    if (s_st.cpu_ema_ms <= 0.0f) {
        s_st.cpu_ema_ms = cpu_ms;
    } else {
        // Fast attack (0.25), gentle release (0.12) to eliminate oscillation
        float alpha = (cpu_ms > s_st.cpu_ema_ms) ? 0.25f : 0.12f;
        s_st.cpu_ema_ms = s_st.cpu_ema_ms + alpha * (cpu_ms - s_st.cpu_ema_ms);
    }

    float lo   = s_cfg.cpu_pressure_lo_ms;
    float hi   = s_cfg.cpu_pressure_hi_ms;
    float span = (hi > lo) ? (hi - lo) : 1.0f;
    float target = clamp_f32((s_st.cpu_ema_ms - lo) / span, 0.0f, 1.0f);

    // Smoothly slew pressure (prevents sudden prop pop-in/out on single-frame jitter)
    float step = (target > s_st.pressure) ? 0.08f : 0.04f;
    if (target > s_st.pressure + step) {
        s_st.pressure += step;
    } else if (target < s_st.pressure - step) {
        s_st.pressure -= step;
    } else {
        s_st.pressure = target;
    }
}

void acnh_perf_on_frame_end(uint64_t frame_count, uint32_t frame_draws, uint64_t cpu_frame_ns) {
    perf_ensure_init();
    s_st.external_frame_seq++;
    s_st.last_external_frame_ms = (uint32_t)(wiiu_time_ns() / 1000000ull);
    s_st.has_external_frame     = true;
    s_st.cur_frame              = (uint32_t)frame_count;
    s_st.last_frame_draws       = frame_draws;
    s_stats.frames_observed++;

    bool in_3d = (frame_draws >= s_cfg.scene_3d_draw_threshold);
    if (!in_3d) {
        // Loading screen / transition / 2D menu -> hold full warmup and return BEFORE
        // perf_update_pressure() so pressure stays cleanly at 0.00 and next 3D scene
        // renders warmup_frames completely unthrottled.
        s_st.warmup_remaining        = s_cfg.warmup_frames;
        s_st.cpu_ema_ms              = 0.0f;
        s_st.pressure                = 0.0f;
        s_st.was_in_3d               = false;
        perf_reset_scene_caches();
        s_stats.warmup_remaining     = s_st.warmup_remaining;
        s_stats.last_frame_draws     = s_st.last_frame_draws;
        s_stats.cpu_ema_ms           = 0.0f;
        s_stats.pressure             = 0.0f;
        return;
    }

    if (!s_st.was_in_3d) {
        s_st.warmup_remaining = s_cfg.warmup_frames;
        s_st.was_in_3d        = true;
    } else if (s_st.warmup_remaining > 0u) {
        s_st.warmup_remaining--;
    }

    if (s_st.cam_cut_cooldown > 0u) {
        s_st.cam_cut_cooldown--;
    }

    float cpu_ms = (float)cpu_frame_ns * 1e-6f;
    if (cpu_ms > 0.0f) {
        if (cpu_ms > 120.0f) cpu_ms = 120.0f;
        perf_update_pressure(cpu_ms);
    }

    s_stats.warmup_remaining = s_st.warmup_remaining;
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = s_st.cpu_ema_ms;
    s_stats.pressure         = s_st.pressure;
}

void acnh_perf_update_live_camera(float ex, float ey, float ez,
                                  float ax, float ay, float az,
                                  float r00, float r01, float r02, float r03,
                                  float r10, float r11, float r12, float r13,
                                  float r20, float r21, float r22, float r23) {
    perf_ensure_init();
    if (!isfinite(ex) || !isfinite(ey) || !isfinite(ez) ||
        !isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        !isfinite(r00) || !isfinite(r01) || !isfinite(r02) || !isfinite(r03) ||
        !isfinite(r10) || !isfinite(r11) || !isfinite(r12) || !isfinite(r13) ||
        !isfinite(r20) || !isfinite(r21) || !isfinite(r22) || !isfinite(r23)) {
        return;
    }

    uint32_t fc = s_st.cur_frame;
    if (!s_st.has_live_cam) {
        s_st.cam_prev_eye_x        = ex;
        s_st.cam_prev_eye_y        = ey;
        s_st.cam_prev_eye_z        = ez;
        s_st.cam_prev_at_x         = ax;
        s_st.cam_prev_at_y         = ay;
        s_st.cam_prev_at_z         = az;
        s_st.cam_move_dist         = 0.0f;
        s_st.cam_last_update_frame = fc;
        s_st.cam_cut_cooldown      = 0u;
    } else {
        if (fc != s_st.cam_last_update_frame) {
            s_st.cam_prev_eye_x        = s_st.cam_eye_x;
            s_st.cam_prev_eye_y        = s_st.cam_eye_y;
            s_st.cam_prev_eye_z        = s_st.cam_eye_z;
            s_st.cam_prev_at_x         = s_st.cam_at_x;
            s_st.cam_prev_at_y         = s_st.cam_at_y;
            s_st.cam_prev_at_z         = s_st.cam_at_z;
            s_st.cam_last_update_frame = fc;
            s_st.cam_move_dist         = 0.0f;
        }
        float dex = ex - s_st.cam_prev_eye_x;
        float dey = ey - s_st.cam_prev_eye_y;
        float dez = ez - s_st.cam_prev_eye_z;
        float dax = ax - s_st.cam_prev_at_x;
        float day = ay - s_st.cam_prev_at_y;
        float daz = az - s_st.cam_prev_at_z;
        float de  = perf_sqrtf(dex * dex + dey * dey + dez * dez);
        float da  = perf_sqrtf(dax * dax + day * day + daz * daz);
        float d   = (de > da) ? de : da;
        if (d > s_st.cam_move_dist) {
            s_st.cam_move_dist = d;
        }
        if (s_st.cam_move_dist > 5.0f) {
            if (s_st.cam_cut_cooldown == 0u) {
                memset(s_st.msync_cache,  0, sizeof s_st.msync_cache);
                memset(s_st.mc_pos_cache, 0, sizeof s_st.mc_pos_cache);
            }
            s_st.cam_cut_cooldown = 2u;
        }
    }

    s_st.cam_eye_x      = ex;
    s_st.cam_eye_y      = ey;
    s_st.cam_eye_z      = ez;
    s_st.cam_at_x       = ax;
    s_st.cam_at_y       = ay;
    s_st.cam_at_z       = az;
    s_st.cam_view_r0[0] = r00;
    s_st.cam_view_r0[1] = r01;
    s_st.cam_view_r0[2] = r02;
    s_st.cam_view_r0[3] = r03;
    s_st.cam_view_r1[0] = r10;
    s_st.cam_view_r1[1] = r11;
    s_st.cam_view_r1[2] = r12;
    s_st.cam_view_r1[3] = r13;
    s_st.cam_view_r2[0] = r20;
    s_st.cam_view_r2[1] = r21;
    s_st.cam_view_r2[2] = r22;
    s_st.cam_view_r2[3] = r23;
    __asm__ volatile("" ::: "memory");
    s_st.has_live_cam   = true;
}

// ============================================================================
// Helper: compare 64-byte LE float matrix (16 floats) for camera-cut detection
// ============================================================================

static float perf_mtx16_max_diff(const uint8_t a[64], const uint8_t b[64]) {
    if (memcmp(a, b, 64u) == 0) return 0.0f;
    float max_d = 0.0f;
    for (uint32_t i = 0u; i < 16u; i++) {
        float fa = le_ldf32(a + (i << 2));
        float fb = le_ldf32(b + (i << 2));
        if (!isfinite(fa) || !isfinite(fb)) continue;
        float d = fabsf(fa - fb);
        if (d > max_d) max_d = d;
    }
    return max_d;
}

// Helper: generic power-of-2 first-seen table (guarantees frame 0 runs unthrottled)
static bool perf_mark_seen_u32(uint32_t *tbl, uint32_t mask, uint32_t key) {
    if (key == 0u) return false;
    uint32_t slot = ((key >> 6) ^ (key >> 12)) & mask;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        uint32_t idx = (slot + probe) & mask;
        uint32_t cur = tbl[idx];
        if (cur == key) return true;
        if (cur == 0u) {
            tbl[idx] = key;
            return false;
        }
    }
    tbl[slot] = key;
    return false;
}

// ============================================================================
// 1A. CPU Depth Shadow Pass + Lockstep Calc Gate:
//     0x02aa1200 (agl::DepthShadow::draw) + 0x02aa1380 (agl::DepthShadow::calc)
//
// Disassembly proof:
//   - 0x02aa337c..0x02aa33b0 (inside 0x02aa32e0 called by 0x02aa1380 @ 0x02aa1450):
//       [casc_ptr + 0x320..0x34f] = 3x4 camera/light view matrix (copied from x1 of 0x02aa1380)
//       [casc_ptr + 0x350..0x38f] = 4x4 proj matrix (copied from x2 of 0x02aa1380)
//     Reading 64 bytes from [casc_ptr + 0x320] (or incoming x1[48B]+x2[16B] in calc)
//     yields the real floating-point view+proj rows (previous [casc_ptr+0x00] was a static vtable!).
//   - 0x02aa1380 (agl::DepthShadow::calc): loops cascades -> bl 0x02aa32e0 (updates cascade
//     light matrices & shadow frustum planes [casc+0x438..]), then stores shader uniform ptrs
//     at [this+0x1d0..0x1e8]. ZERO side effects outside `ds_obj`!
//   - Lockstep skipping 0x02aa1380 + 0x02aa1200 on skipped frames keeps the shadow matrix and
//     frustum planes 100% locked to the cached VRAM shadow map (zero shadow swimming) AND saves
//     0x02aa32e0 + 0x02aa8250 CPU!
// ============================================================================

static bool is_pinned_directional_shadow_call(const Cpu *c, uint64_t ds_obj) {
    // Strictly match main directional shadow callsite in 0x02b26150 (lr = 0x02b264e8).
    // Also never skip when *(ds_obj + 0x3c8) == 1 (immediate-free mode), so *(ds_obj + 0x558)
    // is never pinned in DynamicTextureAllocator pool0 across the frame!
    if (c->x[30] != ACNH_PERF_VA_DEPTH_SHADOW_DIR_LR) {
        return false;
    }
    if (perf_va_ok(ds_obj, 0x3d0ull) && le_ld8(c->mem + (uint32_t)ds_obj + 0x3c8u) == 1u) {
        return false;
    }
    return true;
}

// Shared per-frame decision for lockstep DepthShadow::calc (0x02aa1380) + DepthShadow::draw (0x02aa1200).
// Returns true if this frame should SKIP shadow calc & draw; false if it should RUN.
static bool perf_shadow_eval_frame(uint64_t fc, const uint8_t cur_mtx[64], bool has_mtx) {
    // Keep calc + draw + any duplicate calls within the same frame 100% atomic!
    if (s_st.last_shadow_eval_frame == fc) {
        return s_st.shadow_skip_this_frame;
    }

    // Detect sharp camera cuts & static camera streaks
    bool camera_cut = false;
    if (has_mtx && s_st.has_prev_shadow_mtx) {
        float diff = perf_mtx16_max_diff(cur_mtx, s_st.prev_shadow_mtx);
        if (diff > s_cfg.shadow_cut_threshold) {
            camera_cut = true;
            s_st.shadow_static_streak = 0u;
            s_stats.shadow_camera_cuts++;
        } else if (diff < 0.002f) {
            if (s_st.shadow_static_streak < 1000u) s_st.shadow_static_streak++;
        } else {
            s_st.shadow_static_streak = 0u;
        }
    }

    // Choose adaptive cadence:
    //   - 1 (30 Hz) on camera cut or when CPU is comfortably under budget & not dense island
    //   - 5 (6 Hz)  when camera is static AND CPU >= pressure_lo + 4ms
    //   - 3 (10 Hz) when CPU >= pressure_lo OR dense island (draws >= 400)
    uint32_t cadence = 1u;
    if (!camera_cut) {
        bool heavy_scene = (s_st.last_frame_draws >= s_cfg.island_draw_threshold);
        if (s_st.shadow_static_streak >= 6u && s_st.cpu_ema_ms >= (s_cfg.cpu_pressure_lo_ms + 4.0f)) {
            cadence = s_cfg.shadow_cadence_static;
        } else if (heavy_scene || s_st.cpu_ema_ms >= s_cfg.cpu_pressure_lo_ms) {
            cadence = s_cfg.shadow_cadence_normal;
        }
    }

    uint64_t elapsed = (fc >= s_st.last_shadow_draw_frame) ? (fc - s_st.last_shadow_draw_frame) : cadence;
    s_st.last_shadow_eval_frame = fc;
    if (cadence > 1u && elapsed < (uint64_t)cadence) {
        s_st.shadow_skip_this_frame = true;
        return true;
    }

    if (has_mtx) {
        memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
        s_st.has_prev_shadow_mtx = true;
    }
    s_st.last_shadow_draw_frame = fc;
    s_st.shadow_skip_this_frame = false;
    return false;
}

void acnh_perf_gate_depth_shadow_calc(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_CALC);
    if (!orig) return;

    uint64_t ds_obj = c->x[0];
    // Only lockstep-gate the exact directional DepthShadow instance already verified by
    // 0x02aa1200 (never touch spot-light shadows, immediate-free mode, or uninitialized instances!).
    if (!s_cfg.enabled || !s_cfg.gate_depth_shadow || !s_cfg.gate_depth_shadow_calc ||
        s_st.warmup_remaining > 0u || s_stats.shadow_runs == 0ull ||
        ds_obj == 0ull || ds_obj != s_st.last_shadow_obj ||
        (perf_va_ok(ds_obj, 0x3d0ull) && le_ld8(c->mem + (uint32_t)ds_obj + 0x3c8u) == 1u)) {
        s_stats.shadow_calc_runs++;
        orig(c);
        return;
    }

    // Build the exact 64-byte matrix [view_3x4 (48B), proj_row0 (16B)] that 0x02aa337c..0x02aa3398
    // copies into [casc_ptr + 0x320..0x35f] from incoming args (x1, x2).
    uint8_t cur_mtx[64];
    bool has_mtx = false;
    uint64_t view_va = c->x[1];
    uint64_t proj_va = c->x[2];
    if (perf_va_ok(view_va, 48ull) && perf_va_ok(proj_va, 16ull)) {
        memcpy(cur_mtx,        c->mem + (uint32_t)view_va, 48u);
        memcpy(cur_mtx + 48u,  c->mem + (uint32_t)proj_va, 16u);
        has_mtx = true;
    }

    uint64_t fc = (uint64_t)s_st.cur_frame;
    if (perf_shadow_eval_frame(fc, cur_mtx, has_mtx)) {
        s_stats.shadow_calc_skips++;
        return;
    }

    s_stats.shadow_calc_runs++;
    orig(c);
}

void acnh_perf_gate_depth_shadow(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_DRAW);
    if (!orig) return;

    uint64_t ds_obj = c->x[0];
    if (!s_cfg.enabled || !s_cfg.gate_depth_shadow || !is_pinned_directional_shadow_call(c, ds_obj)) {
        s_stats.shadow_runs++;
        orig(c);
        return;
    }

    // New DepthShadow instance -> scene reload -> force full unthrottled warmup
    if (s_st.last_shadow_obj != 0ull && s_st.last_shadow_obj != ds_obj) {
        acnh_perf_notify_scene_change();
    }
    s_st.last_shadow_obj = ds_obj;

    uint64_t fc = (uint64_t)s_st.cur_frame;

    // Sample 64 bytes from cascade-0 real 3x4 view + proj row 0 ([casc_ptr + 0x320..0x35f],
    // verified in 0x02aa337c..0x02aa3398; [casc_ptr + 0x00] was a static vtable!).
    uint8_t cur_mtx[64];
    bool has_mtx = false;
    if (perf_va_ok(ds_obj, 0x380ull)) {
        uint64_t casc_ptr = le_ld64(c->mem + (uint32_t)ds_obj + 0x378u);
        if (perf_va_ok(casc_ptr, 0x360ull)) {
            memcpy(cur_mtx, c->mem + (uint32_t)casc_ptr + 0x320u, 64u);
            has_mtx = true;
        }
    }

    // Always run unthrottled during warmup or very first frame
    if (s_st.warmup_remaining > 0u || s_stats.shadow_runs == 0ull) {
        if (has_mtx) {
            memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
            s_st.has_prev_shadow_mtx = true;
        }
        s_st.last_shadow_draw_frame = fc;
        s_st.last_shadow_eval_frame = fc;
        s_st.shadow_skip_this_frame = false;
        s_stats.shadow_runs++;
        orig(c);
        s_st.has_shadow_drawn = true;
        return;
    }

    if (perf_shadow_eval_frame(fc, cur_mtx, has_mtx)) {
        s_stats.shadow_skips++;
        return;
    }

    s_stats.shadow_runs++;
    orig(c);
    s_st.has_shadow_drawn = true;
}

// Wave 21 Core-1 upstream shadow-skip & WorldAO-skip predicates (zero cross-core cur_frame skew)
bool acnh_perf_is_shadow_skipped(void) {
    return s_st.initialized &&
           s_cfg.enabled &&
           s_cfg.gate_depth_shadow &&
           s_st.has_shadow_drawn &&
           s_st.warmup_remaining == 0u &&
           s_st.shadow_skip_this_frame;
}

bool acnh_perf_is_worldao_skipped(void) {
    return s_st.initialized &&
           s_cfg.enabled &&
           s_cfg.gate_worldao &&
           s_st.has_worldao_drawn &&
           s_st.warmup_remaining == 0u &&
           s_st.worldao_skip_this_frame;
}

// Optional delegate-level fallback (0x02b23970, Model(DepthShadow/ZOnly)):
// Not registered unless s_cfg.gate_depth_shadow_cb is enabled (prevents double-counting shadow_runs!).
void acnh_perf_gate_depth_shadow_cb(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_CB);
    if (!orig) return;

    if (!s_cfg.enabled || !s_cfg.gate_depth_shadow_cb || s_st.warmup_remaining > 0u) {
        if (s_cfg.gate_depth_shadow_cb) s_stats.shadow_runs++;
        orig(c);
        return;
    }

    uint32_t fc32 = s_st.cur_frame;
    uint32_t cadence = (s_st.last_frame_draws >= s_cfg.island_draw_threshold ||
                        s_st.cpu_ema_ms >= s_cfg.cpu_pressure_lo_ms)
                       ? s_cfg.shadow_cadence_normal : 1u;
    if (cadence > 1u && (fc32 % cadence) != 0u) {
        s_stats.shadow_skips++;
        return;
    }
    s_stats.shadow_runs++;
    orig(c);
}

// ============================================================================
// 1B. CPU EnvMap / CubeMap Time-Slicing Gate: 0x02b205a0 (CubeMapMgr::draw)
// ============================================================================

void acnh_perf_gate_envmap(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_ENVMAP_DRAW);
    if (!orig) return;

    uint64_t mgr = c->x[0];
    uint64_t cam = c->x[3];

    if (!s_cfg.enabled || !s_cfg.gate_envmap || !perf_va_ok(mgr, 0xd90ull)) {
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    if (s_st.last_envmap_obj != 0ull && s_st.last_envmap_obj != mgr) {
        acnh_perf_notify_scene_change();
    }
    s_st.last_envmap_obj = mgr;

    uint64_t fc = (uint64_t)s_st.cur_frame;

    // Run 100% unthrottled during warmup or non-3D/loading frames so all 6 faces + mips populate
    if (s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < s_cfg.scene_3d_draw_threshold ||
        s_stats.envmap_runs < 6ull) {
        s_st.last_envmap_draw_frame = fc;
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    bool should_throttle = (s_st.last_frame_draws >= s_cfg.island_draw_threshold) ||
                           (s_st.cpu_ema_ms >= (s_cfg.cpu_pressure_lo_ms - 4.0f));
    if (!should_throttle) {
        s_st.last_envmap_draw_frame = fc;
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    uint32_t interval = (s_st.cpu_ema_ms >= (s_cfg.cpu_pressure_lo_ms + 7.0f))
                        ? s_cfg.envmap_heavy_interval
                        : s_cfg.envmap_frame_interval;
    uint64_t elapsed = (fc >= s_st.last_envmap_draw_frame) ? (fc - s_st.last_envmap_draw_frame) : interval;

    // Never skip while any probe is mid-capture with a temporary cubemap DynTex pinned at *(probe + 0x170).
    bool probe_mid_capture = false;
    {
        uint8_t *m = c->mem;
        uint32_t mgr32 = (uint32_t)mgr;
        uint32_t nprobes = le_ld32(m + mgr32 + 0xd80u);
        uint64_t probes  = le_ld64(m + mgr32 + 0xd88u);
        if (nprobes > 32u) nprobes = 32u;
        if (nprobes > 0u && perf_va_ok(probes, (uint64_t)nprobes * 0x1b8ull)) {
            for (uint32_t i = 0u; i < nprobes; i++) {
                uint32_t p = (uint32_t)probes + i * 0x1b8u;
                if (le_ld64(m + p + 0x170u) != 0ull) {
                    probe_mid_capture = true;
                    break;
                }
            }
        }
    }

    if (!probe_mid_capture && interval > 1u && elapsed < (uint64_t)interval) {
        // Preserve lightweight camera-pos & mode writes (0x02b205c8..0x02b205f4) while skipping all draws
        uint8_t *m = c->mem;
        uint32_t mgr32 = (uint32_t)mgr;
        if (cam != 0ull && perf_va_ok(cam, 0x50ull)) {
            uint32_t cam32 = (uint32_t)cam;
            le_st32(m + mgr32 + 0x8c0u, le_ld32(m + cam32 + 0x44u));
            le_st32(m + mgr32 + 0x8c4u, le_ld32(m + cam32 + 0x48u));
            le_st32(m + mgr32 + 0x8c8u, le_ld32(m + cam32 + 0x4cu));
        }
        uint8_t mode_b = le_ld8(m + mgr32 + 0xbu);
        le_st32(m + mgr32 + 0x8b0u, (mode_b == 1u) ? 3u : 0u);
        s_stats.envmap_skips++;
        return;
    }

    // Active frame: time-slice each probe to at most 1 cubemap face (prevents 6-face 1,230-draw spike!)
    uint8_t *m = c->mem;
    uint32_t mgr32 = (uint32_t)mgr;
    if ((le_ld8(m + mgr32 + 8u) & 4u) != 0u) {
        uint32_t nprobes = le_ld32(m + mgr32 + 0xd80u);
        uint64_t probes  = le_ld64(m + mgr32 + 0xd88u);
        if (nprobes > 32u) nprobes = 32u;
        if (nprobes > 0u && perf_va_ok(probes, (uint64_t)nprobes * 0x1b8ull)) {
            for (uint32_t i = 0u; i < nprobes; i++) {
                uint32_t p = (uint32_t)probes + i * 0x1b8u;
                if (le_ld64(m + p + 0x160u) == 0ull) continue;
                int8_t start_f = (int8_t)le_ld8(m + p + 0x1b0u);
                int8_t end_f   = (int8_t)le_ld8(m + p + 0x1b1u);
                if (start_f >= 0 && start_f < 6 && end_f > (int8_t)(start_f + 1)) {
                    le_st8(m + p + 0x1b1u, (uint8_t)(start_f + 1));
                    s_stats.envmap_faces_clamped++;
                }
            }
        }
    }

    s_st.last_envmap_draw_frame = fc;
    s_stats.envmap_runs++;
    orig(c);
}

// ============================================================================
// 1C. Reflection Delegate Gate (OFF by default): 0x02aee9e0
// ============================================================================

void acnh_perf_gate_reflection_cb(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_REFLECTION_CB);
    if (!orig) return;

    if (!s_cfg.enabled || !s_cfg.gate_reflection || s_st.warmup_remaining > 0u) {
        s_stats.reflection_runs++;
        orig(c);
        return;
    }

    uint64_t fc = (uint64_t)s_st.cur_frame;
    if (s_st.last_frame_draws >= s_cfg.island_draw_threshold &&
        s_st.cpu_ema_ms >= s_cfg.cpu_pressure_lo_ms &&
        s_st.last_refl_draw_frame < fc &&
        (fc - s_st.last_refl_draw_frame) < 2ull) {
        s_stats.reflection_skips++;
        return;
    }

    s_st.last_refl_draw_frame = fc;
    s_stats.reflection_runs++;
    orig(c);
}

// ============================================================================
// 2. Havok Cloth Adaptive Gate: 0x0311eda0 + 0x0311d710
// ============================================================================

// Havok leaf operators do not own the simulation timestep. Dropping an eval/operator call
// loses elapsed simulation time and can combine with the Phive manager gate into a much lower
// cadence (or a permanently mismatched phase). Only the manager below may decimate a step,
// because it can supply the complete elapsed dt. Keep both direct and nested leaf calls exact.
void acnh_perf_gate_havok_cloth(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    s_stats.cloth_runs++;
    hle_game_0311eda0(c);
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_HAVOK_CLOTH_SIM);
    if (!orig) return;
    s_stats.cloth_runs++;
    orig(c);
#endif
}

void acnh_perf_gate_cloth_instance(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_HAVOK_CLOTH_EVAL);
    if (!orig) return;
    s_stats.cloth_runs++;
    orig(c);
}

// ============================================================================
// 3. Real-Time Speed Preservation: 0x02c70310 (App::GameFramework::procFrame_)
// ============================================================================

void acnh_perf_realtime_proc_frame(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_APP_GF_PROC_FRAME);
    if (!orig) return;

    uint64_t gf = c->x[0];
    uint64_t t_start = wiiu_time_ns();
    uint32_t prev_ext_seq = s_st.external_frame_seq;

    orig(c);

#ifndef ACNH_PERF_HOOKS_STANDALONE
    // Wave 21: Normal 3D gameplay syncs deferred SoundUpdate at the START of next frame's
    // SoundMgr::calc (0x02055e70) for full-frame overlap; safety-sync here ONLY during
    // warmup / scene transitions / 2D screens so TaskMgr::beforeCalc never tears down a scene
    // while SoundUpdate is still in flight!
    if (s_st.warmup_remaining > 0u || s_st.last_frame_draws < 250u) {
        game_hot_hle_t14_sync_deferred_sound(c);
    }
#endif

    uint64_t t_end = wiiu_time_ns();

    uint32_t t_end_ms = (uint32_t)(t_end / 1000000ull);
    bool ext_active = s_st.has_external_frame &&
                      ((int32_t)(t_end_ms - s_st.last_external_frame_ms) <= ACNH_EXT_FRAME_TIMEOUT_MS);
    if (!ext_active && s_st.external_frame_seq == prev_ext_seq) {
        s_st.cur_frame++;
        s_stats.frames_observed++;
        if (s_st.warmup_remaining > 0u) s_st.warmup_remaining--;
        if (s_st.cam_cut_cooldown > 0u) s_st.cam_cut_cooldown--;
        uint64_t dur_ns = (t_end > t_start) ? (t_end - t_start) : 0ull;
        float dur_ms = (float)dur_ns * 1e-6f;
        if (dur_ms > 0.0f && dur_ms < 250.0f) {
            perf_update_pressure(dur_ms);
        }
    }

    if (!s_cfg.enabled || !s_cfg.enable_realtime_catchup || s_st.in_catchup_tick) {
        s_st.prev_proc_frame_ns = t_end;
        return;
    }

    uint64_t prev_ns = s_st.prev_proc_frame_ns;
    s_st.prev_proc_frame_ns = t_end;
    if (prev_ns == 0ull || t_end <= prev_ns) return;

    uint64_t dt_ns = t_end - prev_ns;
    float    dt_ms = (float)dt_ns * 1e-6f;
    s_stats.catchup_frames_measured++;

    bool playable_3d = (s_st.warmup_remaining == 0u) &&
                       (!s_st.has_external_frame ||
                        s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold);
    if (!playable_3d || dt_ms > s_cfg.catchup_max_dt_ms) {
        s_st.catchup_debt_ns = 0ull;
        return;
    }

    if (dt_ms >= s_cfg.catchup_min_dt_ms) {
        uint64_t deficit = (dt_ns > ACNH_TICK_NS) ? (dt_ns - ACNH_TICK_NS) : 0ull;
        s_st.catchup_debt_ns += deficit;
        if (s_st.catchup_debt_ns > 2ull * ACNH_TICK_NS) {
            s_st.catchup_debt_ns = 2ull * ACNH_TICK_NS;
        }
    } else if (dt_ns <= ACNH_TICK_NS + 666667ull) {
        if (s_st.catchup_debt_ns > 4000000ull) {
            s_st.catchup_debt_ns -= 4000000ull;
        } else {
            s_st.catchup_debt_ns = 0ull;
        }
    }

    if (s_st.catchup_cooldown > 0u) {
        s_st.catchup_cooldown--;
        return;
    }

    if (s_st.catchup_debt_ns < ACNH_TICK_NS) {
        return;
    }

    if (!perf_va_ok(gf, 0x100ull)) return;
    uint64_t vtbl = le_ld64(c->mem + (uint32_t)gf);
    if (!perf_va_ok(vtbl, 0x100ull)) return;

    uint64_t fn_proc_calc  = le_ld64(c->mem + (uint32_t)vtbl + 0xf0u);
    uint64_t fn_proc_reset = le_ld64(c->mem + (uint32_t)vtbl + 0x70u);
    uint64_t task_mgr      = le_ld64(c->mem + (uint32_t)gf + 0x38u);
    if (fn_proc_calc == 0ull || fn_proc_reset == 0ull) return;

    s_st.catchup_debt_ns -= ACNH_TICK_NS;
    s_st.catchup_cooldown = s_cfg.catchup_min_interval_frames;
    s_st.in_catchup_tick  = true;

    uint64_t saved_x0 = c->x[0];
    uint64_t saved_lr = c->x[30];

    if (perf_va_ok(task_mgr, 8ull)) {
        c->x[0] = task_mgr;
        guest_call(c, ACNH_PERF_VA_TASKMGR_BEFORE_CALC);
    }
    c->x[0] = gf;
    guest_call(c, fn_proc_calc);
    c->x[0] = gf;
    guest_call(c, fn_proc_reset);

    c->x[0]  = saved_x0;
    c->x[30] = saved_lr;
    s_st.in_catchup_tick = false;
    s_stats.catchup_ticks++;
}

// ============================================================================
// 4. Quality-Preserving Distant Small-Prop & Tiny-Shadow Culling Helpers
//    For integration in game_hot_hle_t3.c (0x01761420 & 0x0166cf30)
// ============================================================================

static inline float perf_view_depth(const uint8_t *m, uint32_t fr, float cx, float cy, float cz) {
    float z = le_ldf32(m + fr + 0x2cu) +
              (((le_ldf32(m + fr + 0x20u) * cx) + (le_ldf32(m + fr + 0x24u) * cy)) +
               (le_ldf32(m + fr + 0x28u) * cz));
    return -z;
}

bool acnh_perf_should_cull_small_prop(const uint8_t *mem, uint32_t frustum_va,
                                      float cx, float cy, float cz, float spr) {
    perf_ensure_init();
    if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
        s_st.warmup_remaining > 0u || s_st.pressure <= 0.01f ||
        s_st.last_frame_draws < ACNH_PROP_CULL_MIN_DRAWS ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0xe8ull)) {
        return false;
    }

    s_stats.prop_cull_tested++;

    // Strict protection: NEVER cull terrain, cliffs, buildings, trees, bridges, fences, or villagers!
    if (!(spr > 0.0f) || spr >= s_cfg.prop_cull_max_radius) {
        return false;
    }

    float nz = perf_view_depth(mem, frustum_va, cx, cy, cz);
    if (!isfinite(nz)) {
        return false;
    }

    if (nz >= s_cfg.prop_cull_min_dist) {
        // 1. Sub-threshold projected angular size (spr / nz < max_ang * pressure)
        float ang_thresh = s_cfg.prop_cull_max_ang * s_st.pressure;
        if (spr < nz * ang_thresh) {
            s_stats.prop_cull_culled++;
            return true;
        }

        // 2. Far-distance tighten (up to 30% at pressure=1.0) strictly for tiny clutter (spr < 6.5)
        if (spr < 6.5f) {
            float far_p = le_ldf32(mem + frustum_va + 0xe4u);
            if (isfinite(far_p) && far_p > 120.0f) {
                float eff_far = far_p * (1.0f - s_cfg.prop_cull_far_tighten * s_st.pressure);
                if (eff_far < s_cfg.prop_cull_min_dist) eff_far = s_cfg.prop_cull_min_dist;
                if (nz > eff_far) {
                    s_stats.prop_cull_culled++;
                    return true;
                }
            }
        }
    }

    // 3. Frustum-edge grazing trim for tiny props (spr < 6.5, nz >= 75.0, pressure >= 0.50):
    //    test the 4 view-space side frustum planes (+0x104..+0x140, verified in helper_01047660)
    //    using reduced radius 0.25f * spr so barely-grazing distant clutter drops cleanly.
    if (spr < 6.5f && nz >= 75.0f && s_st.pressure >= 0.50f &&
        perf_va_ok((uint64_t)frustum_va, 0x144ull)) {
        float vz = -nz;
        float vx = le_ldf32(mem + frustum_va + 0x0cu) +
                   (((cx * le_ldf32(mem + frustum_va + 0x00u)) +
                     (cy * le_ldf32(mem + frustum_va + 0x04u))) +
                    (cz * le_ldf32(mem + frustum_va + 0x08u)));
        float vy = le_ldf32(mem + frustum_va + 0x1cu) +
                   (((cx * le_ldf32(mem + frustum_va + 0x10u)) +
                     (cy * le_ldf32(mem + frustum_va + 0x14u))) +
                    (cz * le_ldf32(mem + frustum_va + 0x18u)));
        float trim_r = 0.25f * spr;
        float d0 = (((vx * le_ldf32(mem + frustum_va + 0x104u)) +
                     (vy * le_ldf32(mem + frustum_va + 0x108u))) +
                    (vz * le_ldf32(mem + frustum_va + 0x10cu))) -
                   le_ldf32(mem + frustum_va + 0x134u);
        if (isfinite(d0) && d0 >= trim_r) {
            s_stats.prop_cull_culled++;
            return true;
        }
        float d1 = (((vx * le_ldf32(mem + frustum_va + 0x110u)) +
                     (vy * le_ldf32(mem + frustum_va + 0x114u))) +
                    (vz * le_ldf32(mem + frustum_va + 0x118u))) -
                   le_ldf32(mem + frustum_va + 0x138u);
        if (isfinite(d1) && d1 >= trim_r) {
            s_stats.prop_cull_culled++;
            return true;
        }
        float d2 = (((vx * le_ldf32(mem + frustum_va + 0x11cu)) +
                     (vy * le_ldf32(mem + frustum_va + 0x120u))) +
                    (vz * le_ldf32(mem + frustum_va + 0x124u))) -
                   le_ldf32(mem + frustum_va + 0x13cu);
        if (isfinite(d2) && d2 >= trim_r) {
            s_stats.prop_cull_culled++;
            return true;
        }
        float d3 = (((vx * le_ldf32(mem + frustum_va + 0x128u)) +
                     (vy * le_ldf32(mem + frustum_va + 0x12cu))) +
                    (vz * le_ldf32(mem + frustum_va + 0x130u))) -
                   le_ldf32(mem + frustum_va + 0x140u);
        if (isfinite(d3) && d3 >= trim_r) {
            s_stats.prop_cull_culled++;
            return true;
        }
    }

    return false;
}

bool acnh_perf_should_cull_small_shadow(const uint8_t *mem, uint32_t frustum_va,
                                        float cx, float cy, float cz, float spr) {
    perf_ensure_init();
    if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
        s_st.warmup_remaining > 0u || s_st.pressure < 0.35f ||
        s_st.last_frame_draws < ACNH_PROP_CULL_MIN_DRAWS ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0xe8ull)) {
        return false;
    }

    // Trees, buildings, villagers have spr >= 8.0 -> 100% untouched!
    if (!(spr > 0.0f) || spr >= s_cfg.shadow_prop_max_radius) {
        return false;
    }

    float nz = perf_view_depth(mem, frustum_va, cx, cy, cz);
    if (!isfinite(nz)) {
        return false;
    }
    // Fix behind-camera shadow blind spot: tiny props well behind camera (nz < -12.0 && spr < 6.5)
    if (nz < -12.0f && spr < 6.5f) {
        s_stats.shadow_prop_culled++;
        return true;
    }
    if (nz < s_cfg.shadow_prop_min_dist) {
        return false;
    }

    s_stats.shadow_prop_culled++;
    return true;
}

void acnh_perf_note_shadow_prop_culled(void) {
    perf_ensure_init();
    s_stats.shadow_prop_culled++;
}

// ============================================================================
// 1D. Lockstep WorldAoMap CPU Gate:
//     0x017a0d00 (WorldAoMap::setCenter) + 0x0179fb50 (WorldAoMap::drawImpl)
// ============================================================================

void hle_perf_worldao_set_center(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WORLDAO_SET_CENTER);
    if (!orig) return;

    uint64_t fc  = (uint64_t)s_st.cur_frame;
    uint64_t obj = c->x[0];
    uint64_t pos = c->x[1];
    bool pos_valid = perf_va_ok(pos, 12ull);
    if (pos_valid) {
        float lx = le_ldf32(c->mem + (uint32_t)pos + 0u);
        float ly = le_ldf32(c->mem + (uint32_t)pos + 4u);
        float lz = le_ldf32(c->mem + (uint32_t)pos + 8u);
        if (isfinite(lx) && isfinite(ly) && isfinite(lz)) {
            s_st.live_center_x = lx;
            s_st.live_center_y = ly;
            s_st.live_center_z = lz;
            __asm__ volatile("" ::: "memory");
            s_st.has_live_center = true;
        }
    }
    bool va_valid = perf_va_ok(obj, 0x740ull) && pos_valid;
    s_st.last_worldao_eval_frame = fc;

    if (!s_cfg.enabled || !s_cfg.gate_worldao ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < s_cfg.scene_3d_draw_threshold ||
        !s_st.has_worldao_drawn ||
        obj != s_st.last_worldao_obj ||
        !va_valid) {
        s_st.worldao_skip_this_frame = false;
        float in_x = va_valid ? le_ldf32(c->mem + (uint32_t)pos + 0u) : 0.0f;
        float in_z = va_valid ? le_ldf32(c->mem + (uint32_t)pos + 8u) : 0.0f;
        orig(c);
        if (va_valid && isfinite(in_x) && isfinite(in_z)) {
            s_st.last_worldao_in_x      = in_x;
            s_st.last_worldao_in_z      = in_z;
            s_st.last_worldao_snapped_x = le_ldf32(c->mem + (uint32_t)obj + 0x734u);
            s_st.last_worldao_snapped_z = le_ldf32(c->mem + (uint32_t)obj + 0x73cu);
            s_st.has_worldao_in_pos     = true;
        }
        return;
    }

    const uint8_t *m = c->mem;
    float in_x  = le_ldf32(m + (uint32_t)pos + 0u);
    float in_z  = le_ldf32(m + (uint32_t)pos + 8u);
    float cur_x = le_ldf32(m + (uint32_t)obj + 0x734u);
    float cur_z = le_ldf32(m + (uint32_t)obj + 0x73cu);

    if (!isfinite(in_x) || !isfinite(in_z) || !isfinite(cur_x) || !isfinite(cur_z)) {
        s_st.worldao_skip_this_frame = false;
        orig(c);
        return;
    }

    float dx_mem   = in_x - cur_x;
    float dz_mem   = in_z - cur_z;
    float dist_mem = perf_sqrtf(dx_mem * dx_mem + dz_mem * dz_mem);

    float dist = dist_mem;
    if (s_st.has_worldao_in_pos &&
        cur_x == s_st.last_worldao_snapped_x &&
        cur_z == s_st.last_worldao_snapped_z) {
        float dx_in = in_x - s_st.last_worldao_in_x;
        float dz_in = in_z - s_st.last_worldao_in_z;
        dist = perf_sqrtf(dx_in * dx_in + dz_in * dz_in);
    }

    if (dist_mem >= s_cfg.worldao_cut_dist || dist >= s_cfg.worldao_cut_dist) {
        s_stats.worldao_cuts++;
        s_st.worldao_skip_this_frame = false;
        orig(c);
        s_st.last_worldao_in_x      = in_x;
        s_st.last_worldao_in_z      = in_z;
        s_st.last_worldao_snapped_x = le_ldf32(c->mem + (uint32_t)obj + 0x734u);
        s_st.last_worldao_snapped_z = le_ldf32(c->mem + (uint32_t)obj + 0x73cu);
        s_st.has_worldao_in_pos     = true;
        return;
    }

    uint32_t cadence = (dist < 0.05f) ? s_cfg.worldao_cadence_static : s_cfg.worldao_cadence_moving;
    uint64_t elapsed = (fc >= s_st.last_worldao_draw_frame) ? (fc - s_st.last_worldao_draw_frame) : (uint64_t)cadence;
    // Phase-stagger WorldAoMap away from active DepthShadow frames (at most +1 frame deferral)
    // so both heavy passes NEVER collide into a 2,100+ draw hitch frame!
    bool shadow_due_this_frame = (s_cfg.gate_depth_shadow &&
                                  s_st.last_shadow_draw_frame > 0ull &&
                                  ((s_st.last_shadow_eval_frame == fc && !s_st.shadow_skip_this_frame) ||
                                   (fc >= s_st.last_shadow_draw_frame + (uint64_t)s_cfg.shadow_cadence_normal &&
                                    fc <= s_st.last_shadow_draw_frame + (uint64_t)s_cfg.shadow_cadence_static)));
    if (cadence > 1u && (elapsed < (uint64_t)cadence ||
                         (shadow_due_this_frame && elapsed < (uint64_t)cadence + 1ull))) {
        s_st.worldao_skip_this_frame = true;
        return;
    }

    s_st.worldao_skip_this_frame = false;
    orig(c);
    s_st.last_worldao_in_x      = in_x;
    s_st.last_worldao_in_z      = in_z;
    s_st.last_worldao_snapped_x = le_ldf32(c->mem + (uint32_t)obj + 0x734u);
    s_st.last_worldao_snapped_z = le_ldf32(c->mem + (uint32_t)obj + 0x73cu);
    s_st.has_worldao_in_pos     = true;
}

void hle_perf_worldao_draw_impl(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WORLDAO_DRAW_IMPL);
    if (!orig) return;

    uint64_t obj = c->x[0];
    if (s_cfg.enabled && s_cfg.gate_worldao &&
        s_st.has_worldao_drawn &&
        obj == s_st.last_worldao_obj &&
        s_st.warmup_remaining == 0u &&
        s_st.worldao_skip_this_frame) {
        s_stats.worldao_skips++;
        return;
    }

    orig(c);
    s_st.last_worldao_obj        = obj;
    s_st.last_worldao_draw_frame = (uint64_t)s_st.cur_frame;
    s_st.has_worldao_drawn       = true;
    s_st.worldao_skip_this_frame = true;
    s_stats.worldao_runs++;
}

// ============================================================================
// 5. Phase 2 Visually-Identical Environment, Spawner & Water Hooks
// ============================================================================

// 5A. EnvPalette::calc (0x0174d230):
// Disassembly proof (0x0174d230..0x0174d438, caller 0x0175661c..0x01756660):
//   - Signature: void EnvPalette::calc(EnvPalette *this) (x0, returns void).
//   - Caller invokes it for 2 separate instances (x19+0x1c68 and x19+0x3860) per frame.
//   - Reads float tod = [this+0x8] (wraps >=24.0 -> 0.0) and 24 hourly palette pointers
//     at [this+0x10..0xcf], interpolates into [this+0xd0..] and [this+0x1bd0..0x1bf0].
//   - Caching up to 10 frames (3 Hz) per instance when tod delta < 0.002 hr (~7.2s) and all
//     24 palette pointers are unchanged is 100% visually identical with instant cut refresh!
static uint32_t perf_envpal_sig(const uint8_t *m, uint32_t obj32) {
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0u; i < 24u; i++) {
        uint32_t p = le_ld32(m + obj32 + 0x10u + (i << 3));
        h ^= p;
        h = (h << 5) | (h >> 27);
        h *= 0x01000193u;
    }
    return h;
}

void acnh_perf_gate_env_palette(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_ENV_PALETTE_CALC);
    if (!orig) return;

    uint64_t obj = c->x[0];
    if (!s_cfg.enabled || !s_cfg.gate_env_palette ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < ACNH_PHASE2_MIN_DRAWS ||
        !perf_va_ok(obj, 0xd0ull)) {
        s_stats.env_palette_runs++;
        orig(c);
        return;
    }

    uint32_t obj32 = (uint32_t)obj;
    float tod = le_ldf32(c->mem + obj32 + 8u);
    if (!isfinite(tod) || tod < 0.0f || tod >= 24.0f) {
        s_stats.env_palette_runs++;
        orig(c);
        return;
    }

    uint32_t sig = perf_envpal_sig(c->mem, obj32);
    uint64_t fc  = (uint64_t)s_st.cur_frame;

    EnvPaletteCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_ENVPAL_CACHE_SLOTS; i++) {
        if (s_st.envpal_cache[i].valid && s_st.envpal_cache[i].obj_va == obj) {
            slot = &s_st.envpal_cache[i];
            break;
        }
    }

    if (slot != NULL &&
        slot->pal_sig == sig &&
        fabsf(tod - slot->last_tod) < 0.002f &&
        fc >= slot->last_run_frame &&
        (fc - slot->last_run_frame) < 10ull) {
        s_stats.env_palette_skips++;
        return;
    }

    s_stats.env_palette_runs++;
    orig(c);

    // Populate or update per-object cache slot
    if (slot == NULL) {
        uint32_t victim = 0u;
        for (uint32_t i = 0u; i < ACNH_ENVPAL_CACHE_SLOTS; i++) {
            if (!s_st.envpal_cache[i].valid) { victim = i; break; }
            if (s_st.envpal_cache[i].last_run_frame < s_st.envpal_cache[victim].last_run_frame) {
                victim = i;
            }
        }
        slot = &s_st.envpal_cache[victim];
    }
    slot->obj_va         = obj;
    slot->last_run_frame = fc;
    slot->pal_sig        = sig;
    slot->last_tod       = tod;
    slot->valid          = true;
}

// 5B. Sky Atmosphere Scattering (0x0178e580):
// Disassembly proof (0x0178e580..0x0178edf0, caller 0x01778440..0x01778468):
//   - Pure math function! Zero guest memory writes!
//   - Inputs:  x0 = SkyObj*, s0/s1/s2 = float3 direction vector.
//   - Outputs: s0/s1/s2 = float3 RGB color, s3 = 1.0f.
//   - Calls Tier-9A native C `hle_game_0178e580` on cache miss if linked, else `dispatch_lookup`.
void acnh_perf_gate_sky_atmo(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn impl = hle_game_0178e580 ? hle_game_0178e580 : dispatch_lookup(ACNH_PERF_VA_SKY_ATMO_CALC);
#else
    GuestFn impl = dispatch_lookup(ACNH_PERF_VA_SKY_ATMO_CALC);
#endif
    if (!impl) return;

    uint64_t obj = c->x[0];
    float dx = v_getf32(&c->v[0], 0);
    float dy = v_getf32(&c->v[1], 0);
    float dz = v_getf32(&c->v[2], 0);

    if (!s_cfg.enabled || !s_cfg.gate_sky_atmo ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < ACNH_PHASE2_MIN_DRAWS ||
        obj == 0ull || !isfinite(dx) || !isfinite(dy) || !isfinite(dz)) {
        s_stats.sky_atmo_runs++;
        impl(c);
        return;
    }

    uint64_t fc = (uint64_t)s_st.cur_frame;
    SkyAtmoCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_SKY_ATMO_CACHE_SLOTS; i++) {
        if (s_st.sky_atmo_cache[i].valid && s_st.sky_atmo_cache[i].obj_va == obj) {
            slot = &s_st.sky_atmo_cache[i];
            break;
        }
    }

    if (slot != NULL &&
        fabsf(dx - slot->in_x) < 1e-4f &&
        fabsf(dy - slot->in_y) < 1e-4f &&
        fabsf(dz - slot->in_z) < 1e-4f &&
        fc >= slot->last_run_frame &&
        (fc - slot->last_run_frame) < 10ull) {
        v_set32(&c->v[0], slot->out_v0);
        v_set32(&c->v[1], slot->out_v1);
        v_set32(&c->v[2], slot->out_v2);
        v_set32(&c->v[3], slot->out_v3);
        s_stats.sky_atmo_skips++;
        return;
    }

    s_stats.sky_atmo_runs++;
    impl(c);

    if (slot == NULL) {
        slot = (!s_st.sky_atmo_cache[0].valid ||
                (s_st.sky_atmo_cache[1].valid &&
                 s_st.sky_atmo_cache[0].last_run_frame <= s_st.sky_atmo_cache[1].last_run_frame))
               ? &s_st.sky_atmo_cache[0] : &s_st.sky_atmo_cache[1];
    }
    slot->obj_va         = obj;
    slot->last_run_frame = fc;
    slot->in_x           = dx;
    slot->in_y           = dy;
    slot->in_z           = dz;
    slot->out_v0         = f32_bits(v_getf32(&c->v[0], 0));
    slot->out_v1         = f32_bits(v_getf32(&c->v[1], 0));
    slot->out_v2         = f32_bits(v_getf32(&c->v[2], 0));
    slot->out_v3         = f32_bits(v_getf32(&c->v[3], 0));
    slot->valid          = true;
}

// 5C. Fish / Insect Spawn Scanners (0x0159bc70, 0x015b98b0, 0x015ba4c0):
// Disassembly proof:
//   - 0x0159bc70 (0x0159bd3c / 0x0159bd50): returns w0 = 0 on no-spawn, writes no out-params!
//   - 0x015b98b0 (0x015b99d0..0x015b99d8) & 0x015ba4c0 (0x015ba5e0..0x015ba5e8):
//     on no-spawn, BOTH write *(uint32_t *)x1 = 0xfffe AND return w0 = 0!
//   - Decimated to 6 Hz (run 1 of 5 frames) ONLY when draws >= 300 && warmup == 0 && pres >= 0.35.
static inline bool perf_should_skip_spawner(void) {
    if (!s_cfg.enabled || !s_cfg.gate_spawners ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < ACNH_PHASE2_MIN_DRAWS ||
        s_st.pressure < 0.35f) {
        return false;
    }
    return (s_st.cur_frame % 5u) != 0u;
}

void acnh_perf_gate_spawn_check(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SPAWN_CHECK_0);
    if (!orig) return;

    if (perf_should_skip_spawner()) {
        c->x[0] = 0ull;
        s_stats.spawner_skips++;
        return;
    }
    s_stats.spawner_runs++;
    orig(c);
}

void acnh_perf_gate_spawn_scan1(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SPAWN_SCAN_1);
    if (!orig) return;

    if (perf_should_skip_spawner()) {
        if (perf_va_ok(c->x[1], 4ull)) {
            le_st32(c->mem + (uint32_t)c->x[1], 0xfffeu);
        }
        c->x[0] = 0ull;
        s_stats.spawner_skips++;
        return;
    }
    s_stats.spawner_runs++;
    orig(c);
}

void acnh_perf_gate_spawn_scan2(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SPAWN_SCAN_2);
    if (!orig) return;

    if (perf_should_skip_spawner()) {
        if (perf_va_ok(c->x[1], 4ull)) {
            le_st32(c->mem + (uint32_t)c->x[1], 0xfffeu);
        }
        c->x[0] = 0ull;
        s_stats.spawner_skips++;
        return;
    }
    s_stats.spawner_runs++;
    orig(c);
}

// 5D. WeatherMgr::calcWind (0x01204b70):
// Disassembly proof (0x01204b70..0x01205998, caller 0x01201590..0x0120161c):
//   - Returns void; only writes two float3 wind vectors at [x0+0x653b4..0x653c8] from
//     current date/hour/min/sec at [x0+0x651d8..0x651e4].
//   - [x0+0x653cc] / [x0+0x653d0] are wind strength (0.0..7.0), NOT rain!
//   - Decimating to 6 Hz (skip 4 of 5 frames) whenever draws >= 300 && warmup == 0,
//     date_word (+0x651d8) & hour_byte (+0x651dc) match, and |wind - last_wind| < 0.25f
//     is 100% visually identical with instant gust/hour refresh!
void acnh_perf_gate_weather_clear(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WEATHER_WIND_CALC);
    if (!orig) return;

    uint64_t obj = c->x[0];
    if (!s_cfg.enabled || !s_cfg.gate_weather_clear ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < ACNH_PHASE2_MIN_DRAWS ||
        !perf_va_ok(obj, 0x653d4ull)) {
        s_stats.weather_runs++;
        orig(c);
        return;
    }

    uint32_t obj32     = (uint32_t)obj;
    uint32_t date_word = le_ld32(c->mem + obj32 + 0x651d8u);
    uint8_t  hour_byte = le_ld8(c->mem + obj32 + 0x651dcu);
    float    wind      = le_ldf32(c->mem + obj32 + 0x653ccu);
    uint64_t fc        = (uint64_t)s_st.cur_frame;

    if (s_st.has_weather_run &&
        obj == s_st.last_weather_obj &&
        date_word == s_st.last_weather_date_word &&
        hour_byte == s_st.last_weather_hour &&
        isfinite(wind) && isfinite(s_st.last_weather_wind) &&
        fabsf(wind - s_st.last_weather_wind) < 0.25f &&
        fc >= s_st.last_weather_frame &&
        (fc - s_st.last_weather_frame) < 5ull) {
        s_stats.weather_skips++;
        return;
    }

    s_stats.weather_runs++;
    orig(c);
    s_st.last_weather_obj       = obj;
    s_st.last_weather_frame     = fc;
    s_st.last_weather_date_word = date_word;
    s_st.last_weather_hour      = hour_byte;
    s_st.last_weather_wind      = le_ldf32(c->mem + obj32 + 0x653ccu);
    s_st.has_weather_run        = true;
}

// 5E. WaterModelMgr Wave Mesh Worker (0x01715bf0):
// Disassembly proof (0x01715bf0..0x017161cc + draw 0x017191c0..0x017193ac):
//   - Returns w0 = 1 (orr w0, wzr, #1 @ 0x01716198).
//   - Updates ping-pong ring slot [x0+0x699]/[x0+0x6e0], wave tile count [x0+0x700],
//     and entries [x0+0x6f8].
//   - Draw (0x017191c0) ONLY reads [x0+0x699] and [x0+0x700] without advancing the ring!
//   - Running at 15 Hz (alternating frames) under draws>=300 && warmup==0 && pres>=0.35
//     keeps the previous frame's valid wave mesh slot rendered every 30 Hz frame cleanly!
void acnh_perf_gate_water_wave(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WATER_WAVE_CALC);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)s_st.cur_frame;
    if (s_cfg.enabled && s_cfg.gate_water_wave &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        s_st.has_water_run &&
        obj != 0ull && obj == s_st.last_water_obj &&
        fc >= s_st.last_water_frame &&
        (fc - s_st.last_water_frame) < 2ull) {
        c->x[0] = 1ull;
        s_stats.water_wave_skips++;
        return;
    }

    s_stats.water_wave_runs++;
    orig(c);
    s_st.last_water_obj   = obj;
    s_st.last_water_frame = fc;
    s_st.has_water_run    = true;
}

// 5F. PutItemMgr::updatePriorityInfoListParralel_ (0x01619560 -> b 0x016189e0):
// Disassembly proof (0x01619560 + 0x016189e0..0x01618b24):
//   - Returns void; rebuilds priority list [x19+0x1578..0x15a0] (consumer 0x01618b30 is strictly read-only).
//   - 15 Hz gate (skip odd frames while same obj and already ran once) under draws>=300 && warmup==0 && pres>=0.35.
void acnh_perf_gate_putitem_priority(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PUTITEM_PRIORITY);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)s_st.cur_frame;
    if (s_cfg.enabled && s_cfg.gate_putitem_priority &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        s_st.has_putitem_run &&
        obj != 0ull && obj == s_st.last_putitem_obj &&
        fc >= s_st.last_putitem_frame &&
        (fc - s_st.last_putitem_frame) < 2ull) {
        s_stats.putitem_skips++;
        return;
    }

    s_stats.putitem_runs++;
    orig(c);
    s_st.last_putitem_obj   = obj;
    s_st.last_putitem_frame = fc;
    s_st.has_putitem_run    = true;
}

// 5G. mProcGrass / RiverFlowSakura/Mist/Foam (0x0166b970):
// Disassembly proof (0x0166b970..0x0166bf28):
//   - Returns void; updates grass/river flow parameters into [x19+0x66c..0x680].
//   - 15 Hz gate (skip odd frames while same obj and already ran once) under draws>=300 && warmup==0 && pres>=0.35.
void acnh_perf_gate_proc_grass(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PROC_GRASS);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)s_st.cur_frame;
    if (s_cfg.enabled && s_cfg.gate_proc_grass &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        s_st.has_procgrass_run &&
        obj != 0ull && obj == s_st.last_procgrass_obj &&
        fc >= s_st.last_procgrass_frame &&
        (fc - s_st.last_procgrass_frame) < 2ull) {
        s_stats.procgrass_skips++;
        return;
    }

    s_stats.procgrass_runs++;
    orig(c);
    s_st.last_procgrass_obj   = obj;
    s_st.last_procgrass_frame = fc;
    s_st.has_procgrass_run    = true;
}

// 5H. FieldOutsideObject off-island visibility/status sync (0x01573380):
// Disassembly proof (0x01573380..0x015734b0):
//   - Returns void; syncs off-island object visibility/status struct via [x0+0x90].
//   - 15 Hz per-x0 checkerboard gate ((((uint32_t)x0 >> 6) + cur_frame) & 1) under draws>=300 && warmup==0 && pres>=0.35.
void acnh_perf_gate_field_outside(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_FIELD_OUTSIDE_OBJ);
    if (!orig) return;

    uint64_t obj = c->x[0];
    if (s_cfg.enabled && s_cfg.gate_field_outside &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        obj != 0ull &&
        ((((uint32_t)obj >> 6) + s_st.cur_frame) & 1u) != 0u) {
        s_stats.outside_skips++;
        return;
    }

    s_stats.outside_runs++;
    orig(c);
}

// 5I. Weather/Wind Blackboard Sync (0x0109be90 -> b 0x0109beb0):
// Disassembly proof (0x0109be90..0x0109bea8, 0x0109beb0..0x0109c034, caller 0x01fe5e0c):
//   - Returns void; copies current weather/wind scalars into blackboard singleton.
//   - 10 Hz gate (run 1 of 3 frames) under draws>=300 && warmup==0 && pres>=0.35.
void acnh_perf_gate_weather_bb(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WEATHER_BB_SYNC);
    if (!orig) return;

    uint64_t fc = (uint64_t)s_st.cur_frame;
    if (s_cfg.enabled && s_cfg.gate_weather_bb &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        s_st.has_wthr_bb_run &&
        fc >= s_st.last_wthr_bb_frame &&
        (fc - s_st.last_wthr_bb_frame) < 3ull) {
        s_stats.wthr_bb_skips++;
        return;
    }

    s_stats.wthr_bb_runs++;
    orig(c);
    s_st.last_wthr_bb_frame = fc;
    s_st.has_wthr_bb_run    = true;
}

// 5J. ParkVR_m SkyDome (0x017371c0, void):
// Disassembly proof (0x017371c0..0x017376c4):
//   - Returns void. w1 != 0 performs 5 UBO writes -> ALWAYS run!
//   - w1 == 0 runs 836 insns with 0 UBO calls -> decimate to 6 Hz (cur_frame % 5 != 0)
//     under draws >= 300 && warmup == 0 && pres >= 0.35, always running first-seen x0.
void acnh_perf_gate_skydome(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SKYDOME_CALC);
    if (!orig) return;

    uint32_t mode = (uint32_t)c->x[1];
    if (mode != 0u) {
        s_stats.skydome_runs++;
        orig(c);
        return;
    }

    uint32_t obj32 = (uint32_t)c->x[0];
    bool seen = perf_mark_seen_u32(s_st.skydome_seen_inst, ACNH_CLOTH_SEEN_SLOTS - 1u, obj32);
    if (s_cfg.enabled && s_cfg.gate_skydome &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        seen &&
        (s_st.cur_frame % 5u) != 0u) {
        s_stats.skydome_skips++;
        return;
    }

    s_stats.skydome_runs++;
    orig(c);
}

// 5K. Sky/Env Controller (0x01777d40, void, 0 NVN/UBO calls):
// Disassembly proof (0x01777d40..0x0177a01c):
//   - Returns void; reads packed clock DateTime via GOT 0x042d1cd0 -> clock_mgr -> +0x4060
//     (0x011fcac0: bits [39:32]=hour, [47:40]=minute, [55:48]=second).
//   - Decimates to 10 Hz moving (cadence 3) / 6 Hz static (cadence 5) under
//     draws >= 300 && warmup == 0 && pres >= 0.35, forcing immediate run on warmup,
//     first-seen x0, camera cut, clock-minute change, or any frame where WorldAoMap refreshes!
void acnh_perf_gate_sky_env_ctrl(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SKY_ENV_CTRL);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)s_st.cur_frame;

    // Sample clock minute key (date + hour + minute; mask off seconds in bits [55:48])
    bool     has_clock = false;
    uint64_t clock_min = 0ull;
    if (c->mem != NULL && perf_va_ok(ACNH_PERF_CLOCK_GOT_VA, 8ull)) {
        uint64_t clock_got = le_ld64(c->mem + (uint32_t)ACNH_PERF_CLOCK_GOT_VA);
        if (perf_va_ok(clock_got, 8ull)) {
            uint64_t clock_mgr = le_ld64(c->mem + (uint32_t)clock_got);
            if (perf_va_ok(clock_mgr, 0x4068ull)) {
                clock_min = le_ld64(c->mem + (uint32_t)clock_mgr + 0x4060u) & 0x0000ffffffffffffull;
                has_clock = true;
            }
        }
    }

    bool is_static = s_st.has_live_cam
                     ? (s_st.cam_move_dist < 0.05f)
                     : (s_st.shadow_static_streak >= 6u);

    // Force run on any frame where WorldAoMap is refreshing or due to refresh
    bool worldao_due = false;
    if (s_st.has_worldao_drawn) {
        if (s_st.last_worldao_eval_frame == fc) {
            worldao_due = !s_st.worldao_skip_this_frame ||
                          (s_st.last_worldao_draw_frame == fc && s_st.last_sky_env_frame != fc);
        } else {
            uint32_t wao_cad = is_static ? s_cfg.worldao_cadence_static : s_cfg.worldao_cadence_moving;
            worldao_due = (fc >= s_st.last_worldao_draw_frame + (uint64_t)wao_cad);
        }
    }

    bool clock_changed = has_clock && (!s_st.has_sky_env_clock || clock_min != s_st.last_sky_env_clock_min);
    bool cam_cut       = s_st.has_live_cam && s_st.cam_cut_cooldown > 0u;

    if (s_cfg.enabled && s_cfg.gate_sky_env_ctrl &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        s_st.has_sky_env_run &&
        obj != 0ull && obj == s_st.last_sky_env_obj &&
        !clock_changed && !worldao_due && !cam_cut) {
        uint32_t cadence = is_static ? 5u : 3u;
        if (fc >= s_st.last_sky_env_frame && (fc - s_st.last_sky_env_frame) < (uint64_t)cadence) {
            s_stats.sky_env_skips++;
            return;
        }
    }

    s_stats.sky_env_runs++;
    orig(c);
    s_st.last_sky_env_obj   = obj;
    s_st.last_sky_env_frame = fc;
    s_st.has_sky_env_run    = true;
    if (has_clock) {
        s_st.last_sky_env_clock_min = clock_min;
        s_st.has_sky_env_clock      = true;
    }
}

// 5L. 3D Sound Emitter Attenuation (0x020410c0, void, Core 2 worker):
// Disassembly proof (0x020410c0..0x02041200):
//   - Returns void (epilogue restores d8/x19..x30 and returns without setting x0; verified all callers).
//   - Under draws >= 300 && warmup == 0 && pres >= 0.35, checkerboard-stagger to 15 Hz
//     ((((uint32_t)x0 >> 6) + cur_frame) & 1u), always running first-seen x0!
void acnh_perf_gate_sound_atten(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SOUND_EMITTER_ATTEN);
    if (!orig) return;

    uint32_t obj32 = (uint32_t)c->x[0];
    bool seen = perf_mark_seen_u32(s_st.sound_seen_inst, ACNH_SEEN_256_SLOTS - 1u, obj32);
    if (s_cfg.enabled && s_cfg.gate_sound_atten &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        obj32 != 0u && seen &&
        (((obj32 >> 6) + s_st.cur_frame) & 1u) != 0u) {
        s_stats.sound_atten_skips++;
        return;
    }

    s_stats.sound_atten_runs++;
    orig(c);
}

// 5M. PanoramaEnv ParamList Lerp (0x01768dc0, top-level caller 0x01684030 @ LR=0x016840b0):
// Disassembly proof (0x01768dc0..0x01769b10 + caller 0x01684030..0x016840b0):
//   - Signature: void lerpParamTree(ParamList *dst, const ParamList *srcA, const ParamList *srcB, float t)
//     (x0=dst, x1=srcA, x2=srcB, s0=t). Purely interpolates child params into `dst`; recurses via LR=0x01769b00.
//   - ONLY two external callers exist in main:
//       1) EnvPalette::calc (0x0174d230 @ LR=0x0174d384) — already gated at 3 Hz by acnh_perf_gate_env_palette.
//       2) PanoramaEnv::calc (0x01684030 @ LR=0x016840b0) — invoked 4x/frame from 0x016847d0..0x0168483c.
//   - Matching EnvPalette's safety proof: strictly gate ONLY LR == 0x016840b0 (never recursive self-calls or
//     EnvPalette), per-dst 8-slot cache up to 10 frames (3 Hz) when srcA & srcB pointers match, |t - last_t| < 0.002,
//     warmup == 0, draws >= 300, and no camera cut cooldown. First-seen dst ALWAYS runs unthrottled!
void acnh_perf_gate_panorama_env(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PANORAMA_ENV_LERP);
    if (!orig) return;

    // Pass recursive calls (LR=0x01769b00) and EnvPalette calls (LR=0x0174d384) straight through!
    if (c->x[30] != ACNH_PERF_VA_PANORAMA_ENV_LR) {
        orig(c);
        return;
    }

    uint64_t dst   = c->x[0];
    uint64_t src_a = c->x[1];
    uint64_t src_b = c->x[2];
    float    t     = v_getf32(&c->v[0], 0);
    if (!s_cfg.enabled || !s_cfg.gate_panorama_env ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < ACNH_PHASE2_MIN_DRAWS ||
        (s_st.has_live_cam && s_st.cam_cut_cooldown > 0u) ||
        dst == 0ull || !isfinite(t)) {
        s_stats.panorama_env_runs++;
        orig(c);
        return;
    }

    uint64_t fc = (uint64_t)s_st.cur_frame;
    PanoramaEnvCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_PANORAMA_ENV_CACHE_SLOTS; i++) {
        if (s_st.pan_cache[i].valid && s_st.pan_cache[i].dst_va == dst) {
            slot = &s_st.pan_cache[i];
            break;
        }
    }

    if (slot != NULL &&
        slot->src_a == src_a &&
        slot->src_b == src_b &&
        fabsf(t - slot->last_t) < 0.002f &&
        fc >= slot->last_run_frame &&
        (fc - slot->last_run_frame) < 10ull) {
        s_stats.panorama_env_skips++;
        return;
    }

    s_stats.panorama_env_runs++;
    orig(c);

    if (slot == NULL) {
        uint32_t victim = 0u;
        for (uint32_t i = 0u; i < ACNH_PANORAMA_ENV_CACHE_SLOTS; i++) {
            if (!s_st.pan_cache[i].valid) { victim = i; break; }
            if (s_st.pan_cache[i].last_run_frame < s_st.pan_cache[victim].last_run_frame) {
                victim = i;
            }
        }
        slot = &s_st.pan_cache[victim];
    }
    slot->dst_va         = dst;
    slot->src_a          = src_a;
    slot->src_b          = src_b;
    slot->last_run_frame = fc;
    slot->last_t         = t;
    slot->valid          = true;
}

// ============================================================================
// 6. Phase 3 Safe Checkerboard Staggering Under Dense Island Load
//    Strictly active ONLY when draws >= 400 && pres >= 0.45 && warmup == 0.
// ============================================================================

static inline bool perf_phase3_dense_active(void) {
    return s_cfg.enabled &&
           s_st.warmup_remaining == 0u &&
           s_st.last_frame_draws >= ACNH_PHASE3_MIN_DRAWS &&
           s_st.pressure >= ACNH_PHASE3_MIN_PRESSURE;
}

// Lock-free 2-way set-associative first-seen warmup table (2x1024 = 2048 entries, zero atomics,
// eliminates direct-mapped slot collision thrashing on dense 600+ actor islands).
static bool perf_age_ready_2way(ActorAgeEntry tbl[ACNH_ACTOR_AGE_SETS][2],
                                uint32_t va, uint32_t cur_frame, uint32_t min_age) {
    uint32_t set = ((va >> 6) ^ (va >> 16)) & (ACNH_ACTOR_AGE_SETS - 1u);
    ActorAgeEntry *w0 = &tbl[set][0];
    if (w0->va == va) {
        uint32_t age = cur_frame - w0->first_frame;
        return (age >= min_age && age <= 0x80000000u);
    }
    ActorAgeEntry *w1 = &tbl[set][1];
    if (w1->va == va) {
        uint32_t age = cur_frame - w1->first_frame;
        return (age >= min_age && age <= 0x80000000u);
    }
    ActorAgeEntry *dst;
    if (w0->va == 0u) {
        dst = w0;
    } else if (w1->va == 0u) {
        dst = w1;
    } else {
        uint32_t a0 = cur_frame - w0->first_frame;
        uint32_t a1 = cur_frame - w1->first_frame;
        dst = (a0 >= a1) ? w0 : w1;
    }
    dst->first_frame = cur_frame;
    __asm__ volatile("" ::: "memory");
    dst->va = va;
    return false;
}

// 160-bit static ActorProfileId ([actor+0x15c], 0..157) whitelists.
// Default = NEVER skip (shields ALL Player/NPC/Camera/EventFlow/Door/UI/Mgr actors!).
// Tier-A (Static Outdoor Decorative Props — safe for Phase 0, Phase 2, AND stationary Phase 3):
//   { 9, 18, 37, 43, 48, 49, 64, 65, 66, 67, 68, 69, 70, 73, 74, 75, 76,
//     92, 93, 94, 95, 131, 132, 144, 145, 146, 147, 148, 149, 150, 151, 152 }
static const uint32_t k_actor_tier_a_mask[5] = {
    (1u << 9) | (1u << 18),
    (1u << (37u - 32u)) | (1u << (43u - 32u)) | (1u << (48u - 32u)) | (1u << (49u - 32u)),
    (1u << (64u - 64u)) | (1u << (65u - 64u)) | (1u << (66u - 64u)) | (1u << (67u - 64u)) |
    (1u << (68u - 64u)) | (1u << (69u - 64u)) | (1u << (70u - 64u)) | (1u << (73u - 64u)) |
    (1u << (74u - 64u)) | (1u << (75u - 64u)) | (1u << (76u - 64u)) | (1u << (92u - 64u)) |
    (1u << (93u - 64u)) | (1u << (94u - 64u)) | (1u << (95u - 64u)),
    0u,
    (1u << (131u - 128u)) | (1u << (132u - 128u)) | (1u << (144u - 128u)) | (1u << (145u - 128u)) |
    (1u << (146u - 128u)) | (1u << (147u - 128u)) | (1u << (148u - 128u)) | (1u << (149u - 128u)) |
    (1u << (150u - 128u)) | (1u << (151u - 128u)) | (1u << (152u - 128u)),
};

// Tier-B (Ambient Critters + WaterFall — safe for Phase 0 & Phase 2 ONLY, NEVER Phase 3!):
//   { 24, 33, 84, 134, 135, 136, 137, 139, 140 }
static const uint32_t k_actor_tier_b_mask[5] = {
    (1u << 24),
    (1u << (33u - 32u)),
    (1u << (84u - 64u)),
    0u,
    (1u << (134u - 128u)) | (1u << (135u - 128u)) | (1u << (136u - 128u)) | (1u << (137u - 128u)) |
    (1u << (139u - 128u)) | (1u << (140u - 128u)),
};

// 160-bit static shield mask of ActorProfileIds (0..157, verified directly from main NSO
// 0x01061ab0 ActorProfile registrations) that MUST NEVER be actor-phase or component-gated:
//   - Player & PlayerParts & HumanTools: 0, 1, 101..125, 157
//   - Villager / NPC & NpcParts:         5, 6, 25, 126..130
//   - Camera:                            4, 57, 98, 100
//   - UI/SCREEN/Preview/Door/EventFlow/Demo/Managers:
//       2, 3, 7, 8, 10, 12, 13, 16, 22, 23, 26..30, 32, 34..36, 38,
//       44..47, 53..56, 61, 72, 80, 85, 86, 88, 89, 133, 142, 143, 155, 156
static const uint32_t k_comp_shield_actor_mask[5] = {
    (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) |
    (1u << 6) | (1u << 7) | (1u << 8) | (1u << 10) | (1u << 12) | (1u << 13) |
    (1u << 16) | (1u << 22) | (1u << 23) | (1u << 25) | (1u << 26) | (1u << 27) |
    (1u << 28) | (1u << 29) | (1u << 30),
    (1u << (32u - 32u)) | (1u << (34u - 32u)) | (1u << (35u - 32u)) | (1u << (36u - 32u)) |
    (1u << (38u - 32u)) | (1u << (44u - 32u)) | (1u << (45u - 32u)) | (1u << (46u - 32u)) |
    (1u << (47u - 32u)) | (1u << (53u - 32u)) | (1u << (54u - 32u)) | (1u << (55u - 32u)) |
    (1u << (56u - 32u)) | (1u << (57u - 32u)) | (1u << (61u - 32u)),
    (1u << (72u - 64u)) | (1u << (80u - 64u)) | (1u << (85u - 64u)) | (1u << (86u - 64u)) |
    (1u << (88u - 64u)) | (1u << (89u - 64u)),
    (1u << (98u - 96u)) | (1u << (100u - 96u)) |
    0xffffffe0u, // bits 5..31 -> ActorProfileId 101..127 (all HumanParts/PlayerParts/ItemPreview/NpcParts)
    (1u << (128u - 128u)) | (1u << (129u - 128u)) | (1u << (130u - 128u)) |
    (1u << (133u - 128u)) | (1u << (142u - 128u)) | (1u << (143u - 128u)) |
    (1u << (155u - 128u)) | (1u << (156u - 128u)) | (1u << (157u - 128u)),
};

// 6A. Bulletproof ActorProfileId Whitelist + Off-Screen Actor Phase Stagger (called by 0x01028cb0 HLE):
//     Phase 0 & Phase 2 ONLY — NEVER Phase 3! (ModelComponent::submitDraw runs ONLY in Phase 3,
//     after gsys::ModelScene::beginFrame clears [scene+0x4ea0] = 0 every frame.)
//     Wave 21 expansion:
//       - ANY unshielded ActorProfileId ((k_comp_shield_actor_mask[w] & bit) == 0) when OFF-SCREEN
//         (nz < -10.0f || fabsf(vx) > 0.85f * nz + 18.0f) -> 6 Hz (cadence 5) after 8f warmup!
//       - Stationary Tier-A Zone 1 foreground shield lowered 50u (2500.0f) -> 32u (1024.0f).
static uint32_t perf_actor_phase_cadence(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    perf_ensure_init();
    // 1. Master / density / live-camera / Phase-1 & Phase-3+ / VA gate
    if (!s_cfg.enabled || !s_cfg.enable_actor_phase_stagger ||
        !perf_phase3_dense_active() ||
        (!s_st.has_live_cam && !s_st.has_live_center) ||
        (s_st.has_live_cam && s_st.cam_cut_cooldown > 0u) ||
        phase == 1u || phase >= 3u ||
        mem == NULL || !perf_va_ok(actor_va, 0x278ull)) {
        return 1u;
    }

    uint32_t a32 = (uint32_t)actor_va;

    // 2. Lifecycle & Death Shield
    if (le_ld32(mem + a32 + 0x150u) != 1u) {
        return 1u; // mState != ACTIVE
    }
    if ((le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return 1u; // dying / initializing / pending-clear
    }
    if (le_ld8(mem + a32 + 0x260u) != 0u) {
        return 1u; // mNeedPostPhase1
    }

    // 3. ActorProfileId ([actor+0x15c], 0..157) Classification:
    //    - Shielded IDs (Player/NPC/Camera/UI/EventFlow/Door/Managers): NEVER skip!
    //    - Tier-A / Tier-B: on-screen distance zones + off-screen 6 Hz (P0 & P2 ONLY).
    //    - Any other unshielded ID: off-screen 6 Hz ONLY when live 3D camera is active!
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (pid >= 158u) {
        return 1u;
    }
    uint32_t word = pid >> 5;
    uint32_t bit  = 1u << (pid & 31u);
    bool is_tier_a     = ((k_actor_tier_a_mask[word] & bit) != 0u);
    bool is_tier_b     = ((k_actor_tier_b_mask[word] & bit) != 0u);
    bool is_unshielded = ((k_comp_shield_actor_mask[word] & bit) == 0u);
    if (!is_unshielded) {
        return 1u;
    }
    if (!s_st.has_live_cam && !is_tier_a && !is_tier_b) {
        return 1u;
    }

    // 4. Live 3D Camera Frustum + Distance Shield via TransformComponent* ([actor+0x68])
    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) {
        return 1u;
    }
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);

    uint32_t cadence = 1u;
    if (s_st.has_live_cam) {
        float dx = ax - s_st.cam_at_x;
        float dy = ay - s_st.cam_at_y;
        float dz = az - s_st.cam_at_z;
        float dist_at_sq = dx * dx + dy * dy + dz * dz;
        float vx = s_st.cam_view_r0[0] * ax +
                   s_st.cam_view_r0[1] * ay +
                   s_st.cam_view_r0[2] * az +
                   s_st.cam_view_r0[3];
        float nz = -(s_st.cam_view_r2[0] * ax +
                     s_st.cam_view_r2[1] * ay +
                     s_st.cam_view_r2[2] * az +
                     s_st.cam_view_r2[3]);
        if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
            return 1u;
        }
        // Wave 21 Off-Screen Zone (behind-camera nz < -10 OR side-frustum |vx| > 0.85*nz + 18):
        // ANY unshielded ActorProfileId -> 6 Hz (cadence 5)!
        if (nz < -10.0f || fabsf(vx) > 0.85f * nz + 18.0f) {
            cadence = 5u;
        } else {
            // On-screen: strictly Tier-A / Tier-B whitelisted actors ONLY!
            if (!is_tier_a && !is_tier_b) {
                return 1u;
            }
            bool stationary = (le_ldf32(mem + xf32 + 0x290u) == 0.0f && le_ld8(mem + xf32 + 0x2c8u) == 0u);
            // Zone 1 (Foreground/Focus Shield): 32u (1024) for stationary Tier-A; 50u (2500) otherwise
            float z1_sq = (is_tier_a && stationary) ? 1024.0f : 2500.0f;
            if (dist_at_sq < z1_sq) {
                return 1u;
            }
            if (dist_at_sq >= 12100.0f) {
                // Zone 3b (Distant On-Screen >= 110u): 10 Hz
                cadence = 3u;
            } else {
                // Zone 3a (Mid-Distant On-Screen 32/50u..110u): 15 Hz
                cadence = 2u;
            }
        }
    } else {
        // Graceful fallback to WorldAoMap live_center if !has_live_cam
        float dx = ax - s_st.live_center_x;
        float dz = az - s_st.live_center_z;
        float dist_sq = dx * dx + dz * dz;
        if (!isfinite(dist_sq) || dist_sq < 4900.0f) {
            return 1u; // < 70.0 units: foreground/midground 100% 30 Hz
        }
        cadence = (dist_sq >= 13225.0f) ? 3u : 2u;
    }

    return cadence;
}

bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    uint32_t cadence = perf_actor_phase_cadence(mem, actor_va, phase);
    if (cadence <= 1u) return false;
    uint32_t a32 = (uint32_t)actor_va;

    // 5. Lock-Free Multi-Core 8-Frame First-Seen Warmup (2-way x 1024 = 2048 entries)
    uint32_t cur_frame = s_st.cur_frame;
    if (!perf_age_ready_2way(s_st.actor_age, a32, cur_frame, 8u)) {
        return false;
    }

    // 6. Checkerboard Cadence Spread
    bool should_skip;
    if (cadence == 5u) {
        should_skip = (((a32 >> 6) + cur_frame) % 5u) != 0u;
    } else if (cadence == 3u) {
        should_skip = (((a32 >> 6) + cur_frame) % 3u) != 0u;
    } else {
        should_skip = ((((a32 >> 6) + cur_frame) & 1u) != 0u);
    }

    if (should_skip) {
        // Plain non-atomic telemetry increment (ZERO lwarx/stwcx. on PPC32!)
        s_stats.actor_phase_skips++;
        return true;
    }
    return false;
}

// 6E. Wave 18 Stage B2 + Wave 25 Strict Non-Visual Component-Vtable Gating
//     (called from ActorComponentList::exec):
// HARD INVARIANT:
//   - NEVER skip ModelComponent (0x01044020, 0x01043e50), StateMachine (0x01055e20),
//     ModelResLoader, ModelBindLightComponent (0x0104b9d0), BodyComponent (0x0102e370/80),
//     FtrActionRoot (0x015e6010/60), Field/Critter (0x01885940/a70/b50, 0x018bc180), or ANY unknown PC!
//   - ONLY active when perf_phase3_dense_active() && has_live_cam && cam_cut_cooldown == 0.
//   - Shields Player/PlayerParts/Camera/Villager/NPC/UI/EventFlow/Door/Demo/Manager actors and non-active actors.
//   - Fires independently even when enable_actor_phase_stagger == false (perf_actor_phase_cadence returns 1u).
//   - Gates ONLY the 8 strictly non-visual target PCs (XLink, LocalWind, Clock) after 8-frame 2-way actor_age warmup.
bool acnh_perf_should_skip_component(const Cpu *c, uint64_t comp_va, uint64_t target_pc, uint32_t phase) {
    // Ultra-fast PC whitelist classification BEFORE touching guest memory or global state:
    uint32_t kind = 0u;
    if (target_pc == 0x01071570ull) {
        if (phase != 2u) return false;
        kind = 1u; // XLinkComponent::calcPhase2 (sound/effect link update; zero transforms/models/lighting)
    } else if (target_pc == 0x010716b0ull) {
        if (phase != 3u) return false;
        kind = 2u; // XLinkComponent::calcPhase3 (W24: removed 0x0104b9d0 ModelBindLightComponent)
    } else if (target_pc == 0x01032e60ull || target_pc == 0x01032e80ull ||
               target_pc == 0x010332e0ull || target_pc == 0x01033300ull) {
        if (phase != 0u && phase != 2u) return false;
        kind = 4u; // LocalWind P0/P2 (0x01032e60/32e0 are pure ret thunks; 0x01032e80/3300 update wind scalars only)
    } else if (target_pc == 0x0102f5f0ull || target_pc == 0x0102fb80ull) {
        if (phase != 2u) return false;
        kind = 5u; // Clock P2 (real-time minute-clock listener 0x011fb9c0; 100% non-visual)
    } else {
        return false; // HARD INVARIANT: NEVER skip ModelComponent, Body, FtrActionRoot, Field/Critter, StateMachine, or any unknown PC!
    }

    perf_ensure_init();
    if (!s_cfg.enabled || !s_cfg.gate_comp_vtable ||
        !perf_phase3_dense_active() ||
        !s_st.has_live_cam || s_st.cam_cut_cooldown > 0u ||
        c == NULL || c->mem == NULL || !perf_va_ok(comp_va, 0x50ull)) {
        return false;
    }

    const uint8_t *mem = c->mem;
    uint32_t comp32 = (uint32_t)comp_va;
    uint64_t actor = le_ld64(mem + comp32 + 0x48u);
    if (actor == 0ull || !perf_va_ok(actor, 0x278ull)) {
        return false;
    }
    uint32_t a32 = (uint32_t)actor;

    // Lifecycle, death, post-phase1, and Player/Camera/Villager/UI/EventFlow ActorProfileId shields
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u ||
        le_ld8(mem + a32 + 0x260u) != 0u) {
        return false;
    }
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (pid >= 158u || (k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) != 0u) {
        return false;
    }

    // The containing actor phase already owns the temporal cadence when enabled.
    // When enable_actor_phase_stagger == false, perf_actor_phase_cadence() returns 1u so
    // strictly non-visual component gating remains 100% active on dense Island!
    if (perf_actor_phase_cadence(mem, actor, phase) > 1u) return false;

    uint32_t cadence = 1u;
    if (kind == 4u) {
        // LocalWind P0/P2 -> 10 Hz (cadence 3)
        cadence = 3u;
    } else if (kind == 5u) {
        // Clock P2 -> 6 Hz (cadence 5)
        cadence = 5u;
    } else {
        uint64_t xf = le_ld64(mem + a32 + 0x68u);
        if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) {
            return false;
        }
        uint32_t xf32 = (uint32_t)xf;
        bool stationary = (le_ldf32(mem + xf32 + 0x290u) == 0.0f && le_ld8(mem + xf32 + 0x2c8u) == 0u);
        if (kind == 1u) {
            // XLinkComponent::calcPhase2: stationary -> 6 Hz (cadence 5) regardless of distance
            if (!stationary) return false;
            cadence = 5u;
        } else {
            // kind == 2u: XLinkComponent::calcPhase3:
            // behind-camera (nz < -12.0f) OR side-frustum (|vx| > 0.85*nz + 16.0f) -> 6 Hz;
            // distant (dist_at >= 28.0f -> 784.0f) -> 15 Hz; foreground (< 28.0f) -> 30 Hz!
            float ax = le_ldf32(mem + xf32 + 0x278u);
            float ay = le_ldf32(mem + xf32 + 0x27cu);
            float az = le_ldf32(mem + xf32 + 0x280u);
            float dx = ax - s_st.cam_at_x;
            float dy = ay - s_st.cam_at_y;
            float dz = az - s_st.cam_at_z;
            float dist_at_sq = dx * dx + dy * dy + dz * dz;
            float vx = s_st.cam_view_r0[0] * ax +
                       s_st.cam_view_r0[1] * ay +
                       s_st.cam_view_r0[2] * az +
                       s_st.cam_view_r0[3];
            float nz = -(s_st.cam_view_r2[0] * ax +
                         s_st.cam_view_r2[1] * ay +
                         s_st.cam_view_r2[2] * az +
                         s_st.cam_view_r2[3]);
            if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
                return false;
            }
            if (nz < -12.0f || fabsf(vx) > 0.85f * nz + 16.0f) {
                cadence = 5u;
            } else if (dist_at_sq >= 784.0f) {
                cadence = 2u;
            } else {
                return false;
            }
        }
    }

    // 8-frame 2-way actor_age warmup (guarantees newly spawned actors run full 30 Hz for 8 frames)
    uint32_t cur_frame = s_st.cur_frame;
    if (!perf_age_ready_2way(s_st.actor_age, a32, cur_frame, 8u)) {
        return false;
    }

    bool should_skip;
    if (cadence == 5u) {
        should_skip = (((comp32 >> 6) + cur_frame) % 5u) != 0u;
    } else if (cadence == 3u) {
        should_skip = (((comp32 >> 6) + cur_frame) % 3u) != 0u;
    } else {
        should_skip = ((((comp32 >> 6) + cur_frame) & 1u) != 0u);
    }

    if (should_skip) {
        s_stats.comp_skips++;
        return true;
    }
    return false;
}

// 6D. Zero-Glitch ModelComponent::calcCullingAndVisibility (0x01044e20):
// Disassembly proof (0x01044e20..0x01045648, 0x01047660, 0x02ab81e0, 0x01795640, 0x01794f30,
// 0x01795740, 0x0173ca90, 0x0173cd10):
//   - [mc+0x8b0] == 0: main view ONLY (w24 == 0).
//   - ([mc+0x8f8] & 0x1000) == 0: no parent-visibility inheritance (bit 12 = [mc+0x8f9] & 0x10).
//   - [mc+0x938] == 0: no custom cull callback.
//   - [mc+0x48]: mOwnerActor -> [actor+0x68] TransformComponent* (stationary: [xf+0x290]==0 && [xf+0x2c8]==0).
//   - [mc+0x8f8] bit 1 (0x002, prev_vis), bit 9 (0x200, main_vis), bit 10 (0x400, shadow_vis).
//   - Path A (W25 on-screen visible fast-return): (mc_flags & 0x202) == 0x202 && nz > 0 && dense ->
//     returns x0 = 1 (10 Hz static / 15 Hz walking); draw submits immediately -> 0 pop-in, 0 shadow flicker.
//   - Path B (W28 mathematically-exact dual-frustum deep-outside culled fast-return):
//     When (mc_flags & 0x602) == 0 (prev_vis==0 && main_vis==0 && shadow_vis==0) AND (mc_flags & 0x1008) == 0,
//     0x01045300(mc, 0, 0, 0) ALREADY cleared all ModelUnit visibility bits and returned 0 on the prior frame.
//     If the object's cached TransformComponent position (px, py, pz) is bit-exact unchanged AND its bounding
//     sphere (0x02ab81e0) is provably outside BOTH the live WorldCurve-warped main frustum (0x0173ca90 +
//     0x01047660) AND the live Z-warped shadow frustum (0x0173cd10 + 0x01045144..0x01045198) by safety margin
//     (10.0u static at cadence 6 where max_drift <= 0.3u; 20.0u moving at cadence 3 where max_drift <= 4.5u),
//     fast-returning x0 = 0 is 100% bit-identical to 0x01044e20 with ZERO pop-in and ZERO shadow flicker!
//   - Shadow-only models (prev_vis==1 && main_vis==0) and any model within margin of EITHER frustum
//     ALWAYS run full-rate 30 Hz!
static inline uint32_t perf_mc_set_hash(uint32_t va) {
    return ((va >> 6) ^ (va >> 15) ^ (va >> 23)) & (ACNH_ACTOR_AGE_SETS - 1u);
}

static bool perf_mc_age_ready_4way(ActorAgeEntry tbl[ACNH_ACTOR_AGE_SETS][4],
                                   uint32_t va, uint32_t cur_frame, uint32_t min_age) {
    uint32_t set = perf_mc_set_hash(va);
    ActorAgeEntry *ways = tbl[set];
    ActorAgeEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].va == va) {
            ways[w].last_frame = cur_frame;
            uint32_t age = cur_frame - ways[w].first_frame;
            return (age >= min_age && age <= 0x80000000u);
        }
        if (ways[w].va == 0u) {
            evict = &ways[w];
            worst_idle = 0xffffffffu;
        } else if (worst_idle != 0xffffffffu) {
            uint32_t idle = cur_frame - ways[w].last_frame;
            if (idle >= worst_idle) {
                worst_idle = idle;
                evict = &ways[w];
            }
        }
    }
    evict->first_frame = cur_frame;
    evict->last_frame  = cur_frame;
    __asm__ volatile("" ::: "memory");
    evict->va = va;
    return false;
}

static inline bool perf_mc_pos_match_or_update(uint32_t mc32, uint32_t cur_frame,
                                               uint32_t pxb, uint32_t pyb, uint32_t pzb) {
    uint32_t set = perf_mc_set_hash(mc32);
    McCullPosEntry *ways = s_st.mc_pos_cache[set];
    McCullPosEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].mc_va == mc32) {
            ways[w].last_frame = cur_frame;
            if (ways[w].px_bits == pxb && ways[w].py_bits == pyb && ways[w].pz_bits == pzb) {
                return true;
            }
            ways[w].px_bits = pxb;
            ways[w].py_bits = pyb;
            ways[w].pz_bits = pzb;
            return false;
        }
        if (ways[w].mc_va == 0u) {
            evict = &ways[w];
            worst_idle = 0xffffffffu;
        } else if (worst_idle != 0xffffffffu) {
            uint32_t idle = cur_frame - ways[w].last_frame;
            if (idle >= worst_idle) {
                worst_idle = idle;
                evict = &ways[w];
            }
        }
    }
    evict->mc_va      = mc32;
    evict->last_frame = cur_frame;
    evict->px_bits    = pxb;
    evict->py_bits    = pyb;
    evict->pz_bits    = pzb;
    return false;
}

static inline bool perf_mcull_outside_shadow_entry(const uint8_t *mem, uint64_t entry,
                                                   float cx, float cy, float sz, float eff_r) {
    if (!perf_va_ok(entry, 0x380ull)) return false;
    uint64_t shd_frust = le_ld64(mem + (uint32_t)entry + 0x378u);
    if (!perf_va_ok(shd_frust, 0x440ull)) return false;
    int32_t n_planes = (int32_t)le_ld32(mem + (uint32_t)shd_frust + 0x438u);
    if (n_planes < 1 || n_planes > 24) return false;
    if (!perf_va_ok(shd_frust, 0x43cull + (uint64_t)n_planes * 16ull)) return false;
    uint32_t sp32 = (uint32_t)shd_frust + 0x43cu;
    for (int32_t p = 0; p < n_planes; p++) {
        uint32_t po = sp32 + ((uint32_t)p << 4);
        float snx = le_ldf32(mem + po + 0x0u);
        float sny = le_ldf32(mem + po + 0x4u);
        float snz = le_ldf32(mem + po + 0x8u);
        float sd  = le_ldf32(mem + po + 0xcu);
        float d   = cx * snx + cy * sny + sz * snz - sd;
        if (!isfinite(d)) return false;
        if (d > eff_r) return true; // Exact 0x01045190: fcmp radius, s4; b.mi culled (s4 > radius)
    }
    return false;
}

static bool perf_mcull_sphere_outside_both_frustums(const uint8_t *mem, uint32_t model32, float margin) {
    // 1. World bounding sphere (exact 0x02ab81e0)
    float cx, cy, cz, r;
    uint64_t bs_ptr = le_ld64(mem + model32 + 0x88u);
    if (bs_ptr != 0ull) {
        if (!perf_va_ok(bs_ptr, 16ull)) return false;
        uint32_t b32 = (uint32_t)bs_ptr;
        cx = le_ldf32(mem + b32 + 0x0u);
        cy = le_ldf32(mem + b32 + 0x4u);
        cz = le_ldf32(mem + b32 + 0x8u);
        r  = le_ldf32(mem + b32 + 0xcu);
    } else {
        cx = le_ldf32(mem + model32 + 0x290u);
        cy = le_ldf32(mem + model32 + 0x294u);
        cz = le_ldf32(mem + model32 + 0x298u);
        r  = le_ldf32(mem + model32 + 0x29cu);
    }
    if (!isfinite(cx) || !isfinite(cy) || !isfinite(cz) || !isfinite(r) ||
        !(r > 0.0f) || r > 250.0f) {
        return false;
    }

    // 2. Live View/Frustum manager via GOT 0x042d0780
    uint64_t mgr_slot = le_ld64(mem + (uint32_t)ACNH_PERF_FRUSTUM_GOT_VA);
    if (!perf_va_ok(mgr_slot, 8ull)) return false;
    uint64_t mgr = le_ld64(mem + (uint32_t)mgr_slot);
    if (!perf_va_ok(mgr, 0x80ull)) return false;
    uint64_t mgr_sub = le_ld64(mem + (uint32_t)mgr + 0x58u);
    if (!perf_va_ok(mgr_sub, 0xe98ull)) return false;

    // 3. Exact ACNH WorldCurve transform for main (0x0173ca90) & shadow Z warp (0x0173cd10)
    float mx = cx, my = cy, mz = cz, sz = cz;
    uint64_t warp = le_ld64(mem + (uint32_t)mgr + 0x78u);
    if (warp != 0ull) {
        if (!perf_va_ok(warp, 0x44ull)) return false;
        uint32_t w32     = (uint32_t)warp;
        float z_off      = le_ldf32(mem + w32 + 0x38u);
        float blend      = le_ldf32(mem + w32 + 0x3cu);
        float curve_deg  = le_ldf32(mem + w32 + 0x40u);
        if (!isfinite(z_off) || !isfinite(blend) || !isfinite(curve_deg)) return false;
        sz = cz * (1.0f - blend) + blend * (cz + z_off);
        if (blend != 0.0f) {
            if (fabsf(curve_deg) < 1e-6f) return false;
            float  theta    = ((cz + z_off) / 160.0f) * (curve_deg * 0.01745329238474369f);
            double denom    = (double)curve_deg * 6.2831854820251465;
            double R        = 57600.0 / denom;
            float  ry       = (float)(R + (double)cy);
            float  cth      = cosf(theta);
            if (cth == 0.0f) cth = 0.0010000000474974513f;
            float  sth      = sinf(theta);
            float  y_curved = (float)((double)(cth * ry) + (-57600.0 / denom));
            my = cy * (1.0f - blend) + y_curved * blend;
            mz = cz * (1.0f - blend) + (sth * ry) * blend;
        }
        if (!isfinite(my) || !isfinite(mz) || !isfinite(sz)) return false;
    }

    float eff_r = r + margin;

    // 4. Live Main Frustum (0x01795640(mgr, 0) = mgr_sub + 0x138, exact 0x01047660)
    uint32_t f32 = (uint32_t)(mgr_sub + 0x138ull);
    float vx = le_ldf32(mem + f32 + 0x00u) * mx + le_ldf32(mem + f32 + 0x04u) * my +
               le_ldf32(mem + f32 + 0x08u) * mz + le_ldf32(mem + f32 + 0x0cu);
    float vy = le_ldf32(mem + f32 + 0x10u) * mx + le_ldf32(mem + f32 + 0x14u) * my +
               le_ldf32(mem + f32 + 0x18u) * mz + le_ldf32(mem + f32 + 0x1cu);
    float vz = le_ldf32(mem + f32 + 0x20u) * mx + le_ldf32(mem + f32 + 0x24u) * my +
               le_ldf32(mem + f32 + 0x28u) * mz + le_ldf32(mem + f32 + 0x2cu);
    float nz     = -vz;
    float near_z = le_ldf32(mem + f32 + 0xe0u);
    float far_z  = le_ldf32(mem + f32 + 0xe4u);
    if (!isfinite(vx) || !isfinite(vy) || !isfinite(vz) ||
        !isfinite(near_z) || !isfinite(far_z)) {
        return false;
    }
    bool out_main = (nz < near_z - eff_r) || (nz > far_z + eff_r);
    for (uint32_t k = 0u; !out_main && k < 4u; k++) {
        float pnx = le_ldf32(mem + f32 + 0x104u + k * 12u);
        float pny = le_ldf32(mem + f32 + 0x108u + k * 12u);
        float pnz = le_ldf32(mem + f32 + 0x10cu + k * 12u);
        float pd  = le_ldf32(mem + f32 + 0x134u + (k << 2));
        float d   = vx * pnx + vy * pny + vz * pnz - pd;
        if (!isfinite(d)) return false;
        if (d >= eff_r) out_main = true;
    }
    if (!out_main) return false;

    // 5. Live Shadow Frustum (0x01794f30 + 0x01795740 + 0x01045120..0x01045198)
    uint64_t shd_holder = le_ld64(mem + (uint32_t)mgr_sub + 0xe88u);
    if (!perf_va_ok(shd_holder, 0x1a80ull)) return false;
    uint32_t shd_cnt = le_ld32(mem + (uint32_t)shd_holder + 0x1a70u);
    uint64_t shd_arr = le_ld64(mem + (uint32_t)shd_holder + 0x1a78u);
    if (shd_cnt == 0u || shd_cnt > 16u || !perf_va_ok(shd_arr, (uint64_t)shd_cnt * 0x1010ull)) {
        return false;
    }
    // Always verify entry 0 (fallback when layer0 is not Layer3D or vidx == 0).
    if (!perf_mcull_outside_shadow_entry(mem, shd_arr, cx, cy, sz, eff_r)) {
        return false;
    }
    // If multiple shadow views exist, also verify the active Layer3D view index ([layer0+0xd48]).
    // Per 0x01045134..0x01045138 (`cmp shd_cnt, vidx; csel entry[vidx], entry[0], hi`),
    // whenever 0x01795740 returns < 0 (e.g., -1 for non-Layer3D layer0) or >= shd_cnt,
    // 0x01044e20 selects entry 0 (which we already proved outside above!).
    if (shd_cnt > 1u) {
        uint64_t r_slot = le_ld64(mem + (uint32_t)ACNH_PERF_RENDERER_GOT_VA);
        if (!perf_va_ok(r_slot, 8ull)) return false;
        uint64_t renderer = le_ld64(mem + (uint32_t)r_slot);
        if (!perf_va_ok(renderer, 0x30ull)) return false;
        uint32_t lcnt = le_ld32(mem + (uint32_t)renderer + 0x20u);
        uint64_t larr = le_ld64(mem + (uint32_t)renderer + 0x28u);
        if (lcnt == 0u || !perf_va_ok(larr, 8ull)) return false;
        uint64_t layer0 = le_ld64(mem + (uint32_t)larr);
        if (!perf_va_ok(layer0, 0xd49ull)) return false;
        int8_t raw_vidx = (int8_t)le_ld8(mem + (uint32_t)layer0 + 0xd48u);
        if (raw_vidx > 0 && (uint32_t)raw_vidx < shd_cnt) {
            uint64_t entry = shd_arr + (uint64_t)(uint32_t)raw_vidx * 0x1010ull;
            if (!perf_mcull_outside_shadow_entry(mem, entry, cx, cy, sz, eff_r)) {
                return false;
            }
        }
    }
    return true;
}

void acnh_perf_gate_model_cull(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_MODEL_COMP_CALC_CULL);
    if (!orig) return;

    uint64_t mc = c->x[0];
    if (!s_cfg.enabled || !s_cfg.gate_model_cull ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < 250u ||
        !s_st.has_live_cam || s_st.cam_cut_cooldown > 0u ||
        s_st.cam_move_dist >= 1.5f ||
        c->mem == NULL || !perf_va_ok(mc, 0x940ull)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    const uint8_t *mem = c->mem;
    uint32_t mc32      = (uint32_t)mc;
    uint32_t mc_flags  = le_ld32(mem + mc32 + 0x8f8u);

    bool is_vis_fast = ((mc_flags & 0x202u) == 0x202u) && perf_phase3_dense_active();
    // W29 ARM64 proof (0x01044f60..0x010452fc): bit 3 (0x0008) only adds a read-only pre-frustum
    // clip-plane cull BEFORE WorldCurve + Main Frustum (0x01047660) + Shadow Frustum (0x01045144).
    // When Path B proves the sphere is outside BOTH frustums, 0x01044e20 is guaranteed to return 0
    // with main_vis=0 and shadow_vis=0 regardless of bit 3!
    bool is_cul_fast = ((mc_flags & 0x602u) == 0u);
    if (!is_vis_fast && !is_cul_fast) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Main view only, no parent-vis inheritance (bit 12 = [mc+0x8f9] & 0x10), no custom cull callback
    if (le_ld32(mem + mc32 + 0x8b0u) != 0u ||
        (mc_flags & 0x1000u) != 0u ||
        le_ld64(mem + mc32 + 0x938u) != 0ull) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Disassembly-verified ComponentBase::mOwnerActor at [mc+0x48] -> TransformComponent at [actor+0x68]
    uint64_t actor = le_ld64(mem + mc32 + 0x48u);
    if (actor == 0ull || !perf_va_ok(actor, 0x70ull)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }
    uint64_t xf = le_ld64(mem + (uint32_t)actor + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }
    uint32_t xf32 = (uint32_t)xf;
    if (le_ldf32(mem + xf32 + 0x290u) != 0.0f || le_ld8(mem + xf32 + 0x2c8u) != 0u) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Lock-free 4-way x 1024 (4096-entry) LRU 8-frame warmup table
    uint32_t cur_frame = s_st.cur_frame;
    if (!perf_mc_age_ready_4way(s_st.mc_age, mc32, cur_frame, 8u)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    if (is_vis_fast) {
        float ax = le_ldf32(mem + xf32 + 0x278u);
        float ay = le_ldf32(mem + xf32 + 0x27cu);
        float az = le_ldf32(mem + xf32 + 0x280u);
        float nz = -(s_st.cam_view_r2[0] * ax +
                     s_st.cam_view_r2[1] * ay +
                     s_st.cam_view_r2[2] * az +
                     s_st.cam_view_r2[3]);
        if (!isfinite(nz) || nz <= 0.0f) {
            s_stats.model_cull_runs++;
            orig(c);
            return;
        }

        // Static camera (< 0.05u/f): 10 Hz (skip 2/3 — mathematically identical!)
        // Smooth walking (< 1.5u/f): 15 Hz (skip 1/2 — returns x0=1 so draw submits immediately, 0 pop-in!)
        bool should_skip = (s_st.cam_move_dist < 0.05f)
                           ? ((((mc32 >> 6) + cur_frame) % 3u) != 0u)
                           : ((((mc32 >> 6) + cur_frame) & 1u) != 0u);
        if (should_skip) {
            c->x[0] = 1ull;
            s_stats.model_cull_skips++;
            return;
        }

        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Path B (W28/W29): Stationary culled model (prev_vis==0 && main_vis==0 && shadow_vis==0).
    // Immediately invalidate if object position changed even 1 ULP since last check!
    uint32_t pxb = le_ld32(mem + xf32 + 0x278u);
    uint32_t pyb = le_ld32(mem + xf32 + 0x27cu);
    uint32_t pzb = le_ld32(mem + xf32 + 0x280u);
    if (!perf_mc_pos_match_or_update(mc32, cur_frame, pxb, pyb, pzb)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Cadence check before frustum math:
    //   Static cam (< 0.05u/f): cadence 6 (83.3% skip), margin 10.0u (max drift 0.3u << 10.0u)
    //   Moving cam (< 1.50u/f): cadence 3 (66.7% skip), margin 20.0u (max drift 4.5u << 20.0u)
    bool static_cam  = (s_st.cam_move_dist < 0.05f);
    bool should_skip = static_cam
                       ? ((((mc32 >> 6) + cur_frame) % 6u) != 0u)
                       : ((((mc32 >> 6) + cur_frame) % 3u) != 0u);
    if (should_skip) {
        uint64_t model = le_ld64(mem + mc32 + 0x8a8u);
        if (model != 0ull && perf_va_ok(model, 0x2a0ull)) {
            float margin = static_cam ? 10.0f : 20.0f;
            if (perf_mcull_sphere_outside_both_frustums(mem, (uint32_t)model, margin)) {
                c->x[0] = 0ull;
                s_stats.model_cull_skips++;
                return;
            }
        }
    }

    s_stats.model_cull_runs++;
    orig(c);
}

// 6B. Foliage / Field Wind Flow Solver Stagger (called by hle_game_0171abb0 in t5):
//     0x0171abb0 writes persistent per-particle flow vel/rot/uv/pos buffers (void, zero alloc).
//     Checkerboard 50/50 stagger cuts 50% of #1 hottest wind solver CPU at butter-smooth 15 Hz!
bool acnh_perf_should_stagger_foliage(uint64_t obj_va) {
    perf_ensure_init();
    if (!s_cfg.enable_foliage_stagger || !perf_phase3_dense_active() || obj_va == 0ull) {
        return false;
    }
    if ((((uint32_t)(obj_va >> 6) ^ s_st.cur_frame) & 1u) != 0u) {
        s_stats.foliage_skips++;
        return true;
    }
    return false;
}

// 6C. Distant / Stationary Non-Character Skeleton World-Matrix Stagger
//     (called by hle_game_02960c30 in t3 ONLY for stationary props with 2..24 bones):
//     First-seen table guarantees frame 0 ALWAYS runs so world bone buffers are initialized.
bool acnh_perf_should_stagger_distant_skel(uint64_t obj_va) {
    perf_ensure_init();
    if (!s_cfg.enable_skel_stagger || !perf_phase3_dense_active() || obj_va == 0ull) {
        return false;
    }
    uint32_t key = (uint32_t)obj_va;
    if (!perf_mark_seen_u32(s_st.skel_seen_inst, ACNH_SEEN_256_SLOTS - 1u, key)) {
        return false;
    }
    if ((((key >> 6) ^ s_st.cur_frame) & 1u) != 0u) {
        s_stats.skel_skips++;
        return true;
    }
    return false;
}

bool acnh_perf_should_stagger_skel_distant_rig(uint64_t obj_va, float px, float py, float pz, bool stationary) {
    perf_ensure_init();
    if (!s_cfg.enable_skel_stagger || !perf_phase3_dense_active() ||
        !s_st.has_live_cam || s_st.cam_cut_cooldown > 0u || obj_va == 0ull ||
        !isfinite(px) || !isfinite(py) || !isfinite(pz)) {
        return false;
    }
    float dx = px - s_st.cam_at_x;
    float dy = py - s_st.cam_at_y;
    float dz = pz - s_st.cam_at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    float nz = -(s_st.cam_view_r2[0] * px +
                 s_st.cam_view_r2[1] * py +
                 s_st.cam_view_r2[2] * pz +
                 s_st.cam_view_r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(nz)) {
        return false;
    }
    (void)stationary;
    if (nz >= -12.0f || dist_at_sq < 1225.0f) {
        return false; // Every on-screen rig, including stationary roots, keeps its original pose cadence.
    }
    uint32_t key = (uint32_t)obj_va;
    if (!perf_mark_seen_u32(s_st.skel_seen_inst, ACNH_SEEN_256_SLOTS - 1u, key)) {
        return false;
    }
    if ((((key >> 6) ^ s_st.cur_frame) & 1u) != 0u) {
        s_stats.skel_skips++;
        return true;
    }
    return false;
}

// ============================================================================
// 7. Wave 20 Big-Swing Gates:
//    - 0x02055e70 : SoundMgr::calc (built-in 15 Hz SoundUpdate skip flag +0x1a96d8)
//    - 0x01044d00 : ModelComponent::syncTransform (exact static dirty-check Tier 1 + Tier 2 6 Hz)
//    - 0x02f5fb80 : PhiveCloth::calc (full-rate visible / conserved-dt off-screen cadence 2)
//    (All three also listed in gen.py NO_DIRECT_CALL!)
// ============================================================================

// 7A. SoundMgr::calc (0x02055e70):
// Disassembly proof (0x0205647c..0x02056544):
//   - Nintendo built-in 1-frame skip flag at [SoundMgr + 0x1a96d8]: when nonzero, skips
//     AppJobMgr::request("SoundUpdate") (0x010d1e00) and unconditionally resets [x19 + 0x1a96d8] = 0
//     at 0x0205653c before returning!
//   - Always invokes orig(c) so listener/transition state stays 100% up to date and +0x1a96d8 clears.
void hle_perf_sound_mgr_calc(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SOUND_MGR_CALC);
    if (!orig) return;

#ifndef ACNH_PERF_HOOKS_STANDALONE
    // Wave 21: Sync any deferred SoundUpdate from the previous frame RIGHT BEFORE enqueuing
    // the next frame's SoundUpdate (full-frame overlap across calc + draw + GX2 swap!),
    // strictly preserving incoming argument registers c->x[0..2].
    {
        uint64_t saved_x0 = c->x[0];
        uint64_t saved_x1 = c->x[1];
        uint64_t saved_x2 = c->x[2];
        game_hot_hle_t14_sync_deferred_sound(c);
        c->x[0] = saved_x0;
        c->x[1] = saved_x1;
        c->x[2] = saved_x2;
    }
#endif

    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    bool skipped = false;
    if (s_cfg.enabled && s_cfg.gate_sound_update &&
        s_st.last_frame_draws >= ACNH_PHASE3_MIN_DRAWS &&
        s_st.pressure >= ACNH_PHASE3_MIN_PRESSURE &&
        s_st.warmup_remaining == 0u &&
        (s_st.cur_frame & 1u) != 0u &&
        c->mem != NULL && x0 != 0ull && x1 != 0ull &&
        perf_va_ok(x0, 0x1a96dcull) && perf_va_ok(x1, 2ull)) {
        uint8_t *m   = c->mem;
        uint32_t s32 = (uint32_t)x0;
        uint32_t c32 = (uint32_t)x1;
        if (le_ld32(m + s32 + 0x1a96d4u) == 0u &&
            le_ld8(m + s32 + 0x215ebu) == 0u &&
            le_ld8(m + c32 + 0u) != 0u &&
            le_ld8(m + c32 + 1u) != 0u) {
            le_st32(m + s32 + 0x1a96d8u, 1u);
            s_stats.sound_update_skips++;
            skipped = true;
        }
    }
    if (!skipped) {
        s_stats.sound_update_runs++;
    }
    orig(c);
}

// 7B. ModelComponent::syncTransform (0x01044d00 -> 0x02ab7c50 -> 0x02ab7c60):
// Disassembly proof (hot_0_t0_000.c:3712, main_p0_002.c:4643 & 14110, hot_0_t0_001.c:3441):
//   - Returns void; zero side effects outside writing [model+0x238..0x273], setting [model+0x280]|=1,
//     and calling gsys::Model::calcMtx(model, 7) (0x02ab7c50 -> 0x02ab7c60).
//   - Wave 21 Bug 1A fix: [model+0x58] is NEVER NULL — every ModelComponent installs
//     asys::ModelCalcCallback (0x0415a640 static, 0x0415a4a0 or 0x040225f0 animated)!
//       * cb_std_ok (gates Tier 2 behind-cam 6 Hz): cb==0 || vtbl in {0x0415a640, 0x0415a4a0, 0x040225f0}
//       * cb_static_idle (gates Tier 1 exact static skip): cb==0 || (vtbl==0x0415a640 &&
//         [cb+0x171]==0 && [cb+0x172]==0 && [cb+0x18]==0x0415a510 &&
//         for k=0..4: [cb+0x178+k]==0 || [cb+0xb8+k*0x20]==0x0415a510).
//         On Tier-1 skip, clears [cb+0x174] = 0 if nonzero!
//   - Wave 21 Bug 1B fix: gate ONLY on vfn_190 == 0x010262f0 (all 22/22 TransformComponent subclasses!):
//       * Zero-call Euler fast path for vfn_188 in {0x0102e580, 0x01025a10} (pure pos/rot/scale compare).
//       * Universal subclass fast path for all other 16 vfn_188 overrides: allocate 48B on guest stack,
//         call vfn_188(x0=xf, x8=tmp_mtx) ONCE, compare 48B matrix + 12B scale + scale_sec + dirty_clean;
//         skip 0x02ab7c50 on Tier-1/Tier-2 match, or copy tmp_mtx/scale + dirty|=1 and call 0x02ab7c50(model, 7)
//         directly (NEVER calling vfn_188 twice!).
static inline uint32_t perf_mtx_sig_48(const uint8_t *p) {
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0u; i < 12u; i++) {
        uint32_t w;
        memcpy(&w, p + (i << 2), 4u);
        h ^= w;
        h *= 0x01000193u;
    }
    return h;
}

static inline uint32_t perf_msync_set_hash(uint32_t mc32) {
    return ((mc32 >> 6) ^ (mc32 >> 15) ^ (mc32 >> 23)) & (ACNH_MSYNC_SETS - 1u);
}

static inline MsyncEntry *perf_msync_find(uint32_t mc32, uint32_t cur_frame) {
    MsyncEntry *ways = s_st.msync_cache[perf_msync_set_hash(mc32)];
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].mc_va == mc32) {
            ways[w].last_frame = cur_frame;
            return &ways[w];
        }
    }
    return NULL;
}

static inline MsyncEntry *perf_msync_alloc(uint32_t mc32, uint32_t cur_frame) {
    MsyncEntry *ways = s_st.msync_cache[perf_msync_set_hash(mc32)];
    MsyncEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].mc_va == mc32) return &ways[w];
        if (ways[w].mc_va == 0u) {
            evict = &ways[w];
            worst_idle = 0xffffffffu;
        } else if (worst_idle != 0xffffffffu) {
            uint32_t idle = cur_frame - ways[w].last_frame;
            if (idle >= worst_idle) {
                worst_idle = idle;
                evict = &ways[w];
            }
        }
    }
    return evict;
}

// W29 ARM64-proven check for ASModelCalcCallback (0x0415a4a0 / 0x040225f0) when [outer+0xa4] != 0:
// At 0x02660a00..0x02660a1c, [outer+0xa4] is initialized to ([anim_mgr+0x80] != 0) even when
// ALL skeletal slots & AS layers are idle!
// Disassembly proof (0x02664e40 -> 0x02661520/0x02f27c80 + 0x02661530/0x02f27d20 -> 0x02f2ada0 + 0x02f26610):
//   - 0x02f27c80(as_ctrl): no-op when ([as_ctrl+0x1d09]&4)!=0 OR n_layers<=0 OR all layers have [layer+0x28]==0.
//   - 0x02f27d20(as_ctrl): calls 0x02f2ada0([as_ctrl+0x30], &args) (no-op when [as_ctrl+0x28]==0 OR
//     [blender+0x18]==0), then clears [layer+0x8c]=0 for each layer (no-op when already 0).
// Trees/wind-sway/NPC/player/cloth always have active [layer+0x28] and [blender+0x18]!=0, so NEVER skip!
static inline bool perf_msync_as_ctrl_idle(const uint8_t *m, uint32_t outer32) {
    if (le_ld8(m + outer32 + 0xa4u) == 0u) {
        return true;
    }
    uint64_t as_ctrl = le_ld64(m + outer32 + 0x70u);
    if (!perf_va_ok(as_ctrl, 0x1d10ull)) {
        return false;
    }
    uint32_t as32     = (uint32_t)as_ctrl;
    uint64_t skel_tgt = le_ld64(m + as32 + 0x28u);
    if (skel_tgt != 0ull) {
        uint64_t blender = le_ld64(m + as32 + 0x30u);
        if (!perf_va_ok(blender, 0x20ull) || le_ld8(m + (uint32_t)blender + 0x18u) != 0u) {
            return false;
        }
    }
    int32_t n_layers = (int32_t)le_ld32(m + as32 + 0x18u);
    if (n_layers <= 0) {
        return true;
    }
    if (n_layers > 16) {
        return false;
    }
    uint64_t larr = le_ld64(m + as32 + 0x20u);
    if (!perf_va_ok(larr, (uint64_t)n_layers * 0x10ull)) {
        return false;
    }
    bool skip_c80 = ((le_ld8(m + as32 + 0x1d09u) & 4u) != 0u);
    uint32_t larr32 = (uint32_t)larr;
    for (int32_t i = 0; i < n_layers; i++) {
        uint64_t layer = le_ld64(m + larr32 + ((uint32_t)i << 4));
        if (!perf_va_ok(layer, 0x90ull)) {
            return false;
        }
        uint32_t l32 = (uint32_t)layer;
        if (!skip_c80 && le_ld64(m + l32 + 0x28u) != 0ull) {
            return false;
        }
        if (le_ld8(m + l32 + 0x8cu) != 0u) {
            return false;
        }
    }
    return true;
}

static inline bool perf_msync_cb_base_idle(const uint8_t *m, uint32_t cb32) {
    // 0x02669200 -> 0x02669020 (no-op when [cb+0x170]!=0 && [cb+0x171]==0) -> 0x02668ee0 (no-op when [cb+0x171]==0)
    // 0x026692a0: when [cb+0x172]!=0, checks 4 delegates at cb+0x38+k*0x20 gated by [cb+0x178+k], then clears [cb+0x174]=0.
    if (le_ld8(m + cb32 + 0x171u) != 0u) {
        return false;
    }
    if (le_ld8(m + cb32 + 0x172u) != 0u) {
        if (le_ld8(m + cb32 + 0x170u) == 0u) {
            return false;
        }
        for (uint32_t k = 0u; k < 4u; k++) {
            if (le_ld8(m + cb32 + 0x178u + k) != 0u &&
                le_ld64(m + cb32 + 0x38u + (k << 5)) != 0x0415a510ull) {
                return false;
            }
        }
    }
    return true;
}

static inline bool perf_msync_try_skip(uint8_t *m, uint32_t mc32, uint32_t model32, uint32_t cur_frame) {
    // W28/W29 ARM64-proven Tier-1 static callback proof across ALL 3 asys::ModelCalcCallback vtables:
    //   - 0x0415a640 (asys::ModelCalcCallback): +0x00=0x02669240, +0x08=0x026692a0, +0x10=0x026693b0,
    //     +0x40=0x01047b30(ret), +0x48=0x02669200, +0x50=0x02669620(ret).
    //   - 0x0415a4a0 (asys::ASModelCalcCallback, embedded at outer+0xb8) & 0x040225f0 (identical
    //     +0x00/+0x08/+0x10/+0x40/+0x48/+0x50): +0x48=0x02664f90 -> 0x02664e40(outer=cb-0xb8).
    //     Checks perf_msync_as_ctrl_idle(outer) so static props with empty skeletal slots ([outer+0xa4]==1
    //     but zero active AS layers & inactive bone blender) ALSO hit 100% exact Tier-1 skip!
    uint64_t cb = le_ld64(m + model32 + 0x58u);
    bool cb_std_ok      = (cb == 0ull);
    bool cb_static_idle = (cb == 0ull);
    if (cb != 0ull && perf_va_ok(cb, 8ull)) {
        uint32_t cb32    = (uint32_t)cb;
        uint64_t cb_vtbl = le_ld64(m + cb32);
        if (cb_vtbl == 0x0415a640ull || cb_vtbl == 0x0415a4a0ull || cb_vtbl == 0x040225f0ull) {
            cb_std_ok = true;
        }
        if (cb_vtbl == 0x0415a640ull && perf_va_ok(cb, 0x180ull) &&
            perf_msync_cb_base_idle(m, cb32) &&
            le_ld64(m + cb32 + 0x18u) == 0x0415a510ull) {
            bool slots_ok = true;
            for (uint32_t k = 0u; k < 4u; k++) {
                if (le_ld8(m + cb32 + 0x178u + k) != 0u &&
                    le_ld64(m + cb32 + 0xb8u + (k << 5)) != 0x0415a510ull) {
                    slots_ok = false;
                    break;
                }
            }
            cb_static_idle = slots_ok;
        } else if ((cb_vtbl == 0x0415a4a0ull || cb_vtbl == 0x040225f0ull) &&
                   cb >= PERF_VA_LO + 0xb8ull &&
                   perf_va_ok(cb - 0xb8ull, 0x2bcu) &&
                   perf_msync_as_ctrl_idle(m, cb32 - 0xb8u) &&
                   perf_msync_cb_base_idle(m, cb32) &&
                   le_ld64(m + cb32 + 0x18u) == 0x0415a510ull &&
                   le_ld64(m + cb32 + 0x78u) == 0x0415a510ull) {
            bool slots_ok = true;
            for (uint32_t k = 0u; k < 4u; k++) {
                if (le_ld8(m + cb32 + 0x178u + k) != 0u &&
                    (le_ld64(m + cb32 + 0xb8u + (k << 5)) != 0x0415a510ull ||
                     le_ld64(m + cb32 + 0x180u + (k << 5)) != 0x0415a510ull)) {
                    slots_ok = false;
                    break;
                }
            }
            cb_static_idle = slots_ok;
        }
    }

    if (!cb_static_idle && (!s_gate_model_sync_t2 || !cb_std_ok)) {
        return false;
    }

    // W28/W29 ARM64-proven empty-slot anim_idle check (0x02abd050 skl, 0x02abdb20 mat, 0x02abd760 vis):
    // Many static props allocate empty material/visibility/skeletal slot arrays (all entries -1 / 0).
    uint64_t anim_mgr = le_ld64(m + model32 + 0x50u);
    bool anim_idle = false;
    if (anim_mgr == 0ull) {
        anim_idle = true;
    } else if (perf_va_ok(anim_mgr, 0xf0ull)) {
        uint32_t a32 = (uint32_t)anim_mgr;
        uint8_t  pnd = le_ld8(m + a32 + 0xedu);
        if (pnd == 0u) {
            int32_t skl = (int32_t)le_ld32(m + a32 + 0x80u);
            bool skl_idle = (skl <= 0);
            if (!skl_idle) {
                uint32_t num_units = le_ld32(m + a32 + 0x08u);
                uint64_t uarr      = le_ld64(m + a32 + 0x10u);
                if (num_units >= 1u && num_units <= 32u && uarr != 0ull &&
                    perf_va_ok(uarr, (uint64_t)num_units * 0x18ull)) {
                    skl_idle = true;
                    for (uint32_t i = 0u; i < num_units; i++) {
                        if (le_ld16(m + (uint32_t)uarr + i * 0x18u + 0x10u) != 0u) {
                            skl_idle = false;
                            break;
                        }
                    }
                }
            }

            uint32_t mat = le_ld32(m + a32 + 0x48u);
            bool mat_idle = (mat == 0u);
            if (!mat_idle && skl_idle) {
                uint64_t marr = le_ld64(m + a32 + 0x50u);
                if (mat <= 64u && marr != 0ull && perf_va_ok(marr, (uint64_t)mat * 0x30ull)) {
                    mat_idle = true;
                    for (uint32_t i = 0u; i < mat; i++) {
                        uint32_t sl = (uint32_t)marr + i * 0x30u;
                        if ((int16_t)le_ld16(m + sl + 0x00u) != -1 &&
                            (int16_t)le_ld16(m + sl + 0x02u) != -1 &&
                            (int16_t)le_ld16(m + sl + 0x18u) != -1) {
                            mat_idle = false;
                            break;
                        }
                    }
                }
            }

            int32_t vis = (int32_t)le_ld32(m + a32 + 0xb0u);
            bool vis_idle = (vis <= 0);
            if (!vis_idle && skl_idle && mat_idle) {
                uint32_t vis_cnt = le_ld32(m + a32 + 0x58u);
                uint64_t varr    = le_ld64(m + a32 + 0x60u);
                uint64_t vsub    = le_ld64(m + a32 + 0xb8u);
                if (vis_cnt >= 1u && vis_cnt <= 64u && varr != 0ull &&
                    perf_va_ok(varr, (uint64_t)vis_cnt * 0x98ull)) {
                    vis_idle = true;
                    for (uint32_t i = 0u; i < vis_cnt; i++) {
                        uint32_t sl = (uint32_t)varr + i * 0x98u;
                        int16_t s0 = (int16_t)le_ld16(m + sl + 0x00u);
                        int16_t s2 = (int16_t)le_ld16(m + sl + 0x02u);
                        if (s0 != -1 && s2 != -1) {
                            // Also check 0x02abd80c..0x02abd82c: [vis_sub[s2] + 8] < 1 skips slot!
                            bool sub_empty = false;
                            if (vsub != 0ull && s2 >= 0 && (int32_t)s2 < vis &&
                                perf_va_ok(vsub + ((uint64_t)(uint32_t)s2 << 5), 0x10ull)) {
                                if ((int32_t)le_ld32(m + (uint32_t)vsub + ((uint32_t)s2 << 5) + 8u) < 1) {
                                    sub_empty = true;
                                }
                            }
                            if (!sub_empty) {
                                vis_idle = false;
                                break;
                            }
                        }
                    }
                }
            }

            anim_idle = (skl_idle && mat_idle && vis_idle);
        }
    }

    // Tier 1: 100% visually exact static skip (even in foreground!)
    if (anim_idle && cb_static_idle) {
        if (cb != 0ull && le_ld32(m + (uint32_t)cb + 0x174u) != 0u) {
            le_st32(m + (uint32_t)cb + 0x174u, 0u);
        }
        s_stats.msync_skips++;
        return true;
    }

    // Tier 2: Behind-camera animated models (nz < -12 && dist_at >= 35) -> 6 Hz (cadence 5).
    // W24: Disabled by default (s_gate_model_sync_t2 == false) so behind-camera shadow-casting
    // trees and villagers never cause choppy/flickering shadows!
    if (s_gate_model_sync_t2 && cb_std_ok && s_st.has_live_cam) {
        float mx = le_ldf32(m + model32 + 0x244u);
        float my = le_ldf32(m + model32 + 0x254u);
        float mz = le_ldf32(m + model32 + 0x264u);
        float dx = mx - s_st.cam_at_x;
        float dy = my - s_st.cam_at_y;
        float dz = mz - s_st.cam_at_z;
        float dist_at_sq = dx * dx + dy * dy + dz * dz;
        float nz = -(s_st.cam_view_r2[0] * mx +
                     s_st.cam_view_r2[1] * my +
                     s_st.cam_view_r2[2] * mz +
                     s_st.cam_view_r2[3]);
        if (isfinite(dist_at_sq) && isfinite(nz) &&
            nz < -12.0f && dist_at_sq >= 1225.0f &&
            (((mc32 >> 6) + cur_frame) % 5u) != 0u) {
            s_stats.msync_skips++;
            s_stats.msync_t2_skips++;
            return true;
        }
    }

    return false;
}

static inline void perf_msync_post_clear_dirty(uint8_t *m, uint32_t model32) {
    // Clear gsys::Model::calcMtx Path-3 residual dirty bit (animMgr != 0 && cb == 0)
    // after 0x02ab7c60 just ran and updated all ModelUnits cleanly.
    if (le_ld64(m + model32 + 0x50u) != 0ull && le_ld64(m + model32 + 0x58u) == 0ull) {
        uint8_t flg = le_ld8(m + model32 + 0x280u);
        if ((flg & 1u) != 0u) {
            le_st8(m + model32 + 0x280u, (uint8_t)(flg & 0xfeu));
        }
    }
}

void hle_perf_model_sync_transform(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_MODEL_SYNC_TRANSFORM);
    if (!orig) return;

    uint64_t mc = c->x[0];
    uint64_t xf = c->x[1];
    if (!s_cfg.enabled || !s_cfg.gate_model_sync ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < 250u ||
        (s_st.has_live_cam && s_st.cam_cut_cooldown > 0u) ||
        c->mem == NULL || mc == 0ull || xf == 0ull ||
        !perf_va_ok(mc, 0x8b0ull) || !perf_va_ok(xf, 0x2d0ull)) {
        s_stats.msync_runs++;
        orig(c);
        return;
    }

    uint8_t *m     = c->mem;
    uint32_t mc32  = (uint32_t)mc;
    uint32_t xf32  = (uint32_t)xf;
    uint64_t model = le_ld64(m + mc32 + 0x8a8u);
    if (model == 0ull || !perf_va_ok(model, 0x284ull)) {
        s_stats.msync_runs++;
        orig(c);
        return;
    }

    uint64_t xf_vtbl = le_ld64(m + xf32);
    if (!perf_va_ok(xf_vtbl, 0x198ull)) {
        s_stats.msync_runs++;
        orig(c);
        return;
    }
    uint64_t vfn_188 = le_ld64(m + (uint32_t)xf_vtbl + 0x188u);
    uint64_t vfn_190 = le_ld64(m + (uint32_t)xf_vtbl + 0x190u);
    if (vfn_190 != 0x010262f0ull) {
        s_stats.msync_runs++;
        orig(c);
        return;
    }

    uint32_t model32   = (uint32_t)model;
    uint32_t cur_frame = s_st.cur_frame;
    MsyncEntry *ent    = perf_msync_find(mc32, cur_frame);
    bool warmed = (ent != NULL && ent->xf_va == xf32 && ent->model_va == model32 &&
                   ((cur_frame - ent->first_frame) >= 8u) &&
                   ((cur_frame - ent->first_frame) <= 0x80000000u));

    bool fast_euler = (vfn_188 == 0x0102e580ull || vfn_188 == 0x01025a10ull);

    if (warmed && fast_euler) {
        // Zero-call Euler fast path (0x0102e580 & 0x01025a10 thunk)
        bool xf_unchanged =
            (le_ld32(m + xf32 + 0x278u) == le_ld32(m + model32 + 0x244u)) &&
            (le_ld32(m + xf32 + 0x27cu) == le_ld32(m + model32 + 0x254u)) &&
            (le_ld32(m + xf32 + 0x280u) == le_ld32(m + model32 + 0x264u)) &&
            (memcmp(m + xf32 + 0x2a0u, m + model32 + 0x268u, 12u) == 0) &&
            (memcmp(m + xf32 + 0x2b0u, ent->rot, 24u) == 0) &&
            (memcmp(m + model32 + 0x274u, ent->scale_sec, 12u) == 0) &&
            (perf_mtx_sig_48(m + model32 + 0x238u) == ent->mtx_sig);
        bool dirty_clean = ((le_ld8(m + model32 + 0x280u) & 1u) == 0u);
        if (xf_unchanged && dirty_clean && perf_msync_try_skip(m, mc32, model32, cur_frame)) {
            return;
        }
    } else if (warmed && vfn_188 != 0ull &&
               c->sp >= PERF_VA_LO + 0x30ull && perf_va_ok(c->sp - 0x30ull, 0x30ull)) {
        // Universal subclass fast path (all 16 other vfn_188 overrides: FtrActorBody, NpcActorBody, Body, etc.)
        uint64_t saved_sp = c->sp;
        uint64_t tmp_va   = saved_sp - 0x30ull;
        uint32_t tmp_mtx  = (uint32_t)tmp_va;
        c->sp   = tmp_va;
        c->x[0] = xf;
        c->x[1] = tmp_va;
        c->x[8] = tmp_va; // Exact AAPCS64 48-byte Matrix34f indirect return pointer (f_1044d00:3735-3737)
        guest_call(c, vfn_188);

        uint64_t model_post = le_ld64(m + mc32 + 0x8a8u);
        if (model_post == model) {
            bool sub_unchanged =
                (memcmp(m + tmp_mtx, m + model32 + 0x238u, 48u) == 0) &&
                (memcmp(m + xf32 + 0x2a0u, m + model32 + 0x268u, 12u) == 0) &&
                (memcmp(m + model32 + 0x274u, ent->scale_sec, 12u) == 0) &&
                ((le_ld8(m + model32 + 0x280u) & 1u) == 0u);
            if (sub_unchanged && perf_msync_try_skip(m, mc32, model32, cur_frame)) {
                c->sp = saved_sp;
                return;
            }
        }

        // Not skipped: mirror f_1044d00:3738..3762 and call 0x02ab7c50(model, 7) directly
        // so vfn_188 is NEVER called twice!
        s_stats.msync_runs++;
        if (model_post != 0ull && perf_va_ok(model_post, 0x284ull)) {
            uint32_t mp32 = (uint32_t)model_post;
            memcpy(m + mp32 + 0x238u, m + tmp_mtx,        48u);
            memcpy(m + mp32 + 0x268u, m + xf32 + 0x2a0u,  12u);
            le_st8(m + mp32 + 0x280u, (uint8_t)(le_ld8(m + mp32 + 0x280u) | 1u));
            c->sp   = saved_sp;
            c->x[0] = model_post;
            c->x[1] = 7ull;
            guest_call(c, ACNH_PERF_VA_MODEL_CALC_MTX);
            perf_msync_post_clear_dirty(m, mp32);
            ent->model_va = mp32;
            memcpy(ent->rot,       m + xf32 + 0x2b0u, 24u);
            memcpy(ent->scale_sec, m + mp32 + 0x274u, 12u);
            ent->mtx_sig = perf_mtx_sig_48(m + mp32 + 0x238u);
        } else {
            c->sp = saved_sp;
        }
        return;
    }

    s_stats.msync_runs++;
    orig(c);

    perf_msync_post_clear_dirty(m, model32);

    if (ent == NULL || ent->xf_va != xf32 || ent->model_va != model32) {
        ent = perf_msync_alloc(mc32, cur_frame);
        ent->mc_va       = mc32;
        ent->first_frame = cur_frame;
        ent->xf_va       = xf32;
        ent->model_va    = model32;
    }
    ent->last_frame = cur_frame;
    memcpy(ent->rot,       m + xf32 + 0x2b0u,    24u);
    memcpy(ent->scale_sec, m + model32 + 0x274u, 12u);
    ent->mtx_sig = perf_mtx_sig_48(m + model32 + 0x238u);
}

// 7C. Phive Cloth Manager Gate (0x02f5fb80 -> b 0x02f5ec70, sole caller ClothComponent 0x010319d0):
// Disassembly proof (main_p0_003.c:2349..2366, main_p8_012.c:675, main_p8_011.c:36606):
//   - Returns void; args: x0=cloth, x1=model ([ModelComp+0x8a8]), x2=wind, x3=parent, s0=dt.
//   - Spawn/teleport settle loop ([comp+0x33c] != 0) calls 0x02f5fb80 10x in the same frame for
//     the same x0 -> detected via calls_in_frame > 1 and passed through unthrottled without dt scaling!
//   - Heavy 3D Island (draws >= 350 && warmup == 0):
//       * Strictly behind camera (nz < -12, dist >= 35): cadence 2 with the full elapsed dt.
//       * Every visible/unknown-position instance runs at original cadence and original dt.
//     The former cadence 6 + dt clamp discarded 2/3 of simulation time; visible 15 Hz cloth
//     also visibly lagged character animation. Keep the optimization only off-screen.
//   - Sets thread-local s_in_phive_cloth_active = 1 around orig(c) so leaf 0x0311d710/0x0311eda0
//     never double-skip on frames where 0x02f5fb80 decided to run!
static inline PhiveClothEntry *perf_phive_cloth_slot(uint32_t cloth32) {
    uint32_t mask = ACNH_PHIVE_CLOTH_SLOTS - 1u;
    uint32_t slot = ((cloth32 >> 6) ^ (cloth32 >> 12)) & mask;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        PhiveClothEntry *e = &s_st.phive_cloth[(slot + probe) & mask];
        if (e->cloth_va == cloth32 || e->cloth_va == 0u) return e;
    }
    return &s_st.phive_cloth[slot];
}

void hle_perf_phive_cloth_calc(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PHIVE_CLOTH_CALC);
    if (!orig) return;

    uint32_t cloth32   = (uint32_t)c->x[0];
    uint32_t cur_frame = s_st.cur_frame;
    bool gate_active   = (s_cfg.enabled && s_cfg.gate_phive_cloth);

    bool first_4f       = true;
    bool is_settle_loop = false;
    PhiveClothEntry *e = NULL;
    if (cloth32 != 0u) {
        e = perf_phive_cloth_slot(cloth32);
        if (e->cloth_va != cloth32) {
            e->cloth_va       = cloth32;
            e->first_frame    = cur_frame;
            e->last_frame     = cur_frame;
            e->calls_in_frame = 1u;
            e->pending_dt     = 0.0f;
            first_4f          = true;
            is_settle_loop    = false;
        } else {
            uint32_t age = cur_frame - e->first_frame;
            first_4f = !(age >= 4u && age <= 0x80000000u);
            if (e->last_frame == cur_frame) {
                e->calls_in_frame++;
                is_settle_loop = (e->calls_in_frame > 1u);
            } else {
                e->last_frame     = cur_frame;
                e->calls_in_frame = 1u;
                is_settle_loop    = false;
            }
        }
    }

    if (!gate_active ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < 350u ||
        (s_st.has_live_cam && s_st.cam_cut_cooldown > 0u) ||
        cloth32 == 0u || first_4f || is_settle_loop) {
        s_stats.phive_cloth_runs++;
        uint32_t cslot = perf_cpu_slot(c);
        uint8_t prev_active = s_in_phive_cloth_active[cslot];
        if (gate_active) s_in_phive_cloth_active[cslot] = 1u;
        if (e && e->pending_dt > 0.0f) {
            float dt = v_getf32(&c->v[0], 0);
            if (isfinite(dt) && dt > 0.0f) v_set32(&c->v[0], f32_bits(dt + e->pending_dt));
            e->pending_dt = 0.0f;
        }
        orig(c);
        s_in_phive_cloth_active[cslot] = prev_active;
        return;
    }

    uint32_t cadence = 1u; // Visible cloth follows every animation/render frame.
    uint64_t model   = c->x[1];
    if (s_st.has_live_cam && c->mem != NULL && perf_va_ok(model, 0x268ull)) {
        const uint8_t *m = c->mem;
        uint32_t m32 = (uint32_t)model;
        float mx = le_ldf32(m + m32 + 0x244u);
        float my = le_ldf32(m + m32 + 0x254u);
        float mz = le_ldf32(m + m32 + 0x264u);
        if (isfinite(mx) && isfinite(my) && isfinite(mz) &&
            (fabsf(mx) + fabsf(my) + fabsf(mz) > 1e-3f)) {
            float dx = mx - s_st.cam_at_x;
            float dy = my - s_st.cam_at_y;
            float dz = mz - s_st.cam_at_z;
            float dist_at_sq = dx * dx + dy * dy + dz * dz;
            float nz = -(s_st.cam_view_r2[0] * mx +
                         s_st.cam_view_r2[1] * my +
                         s_st.cam_view_r2[2] * mz +
                         s_st.cam_view_r2[3]);
            if (isfinite(dist_at_sq) && isfinite(nz) &&
                nz < -12.0f && dist_at_sq >= 1225.0f) {
                cadence = 2u; // Strictly behind camera: <= 1/15 s per simulated step at 30 Hz.
            }
        }
    }

    float incoming_dt = v_getf32(&c->v[0], 0);
    if (!isfinite(incoming_dt) || incoming_dt <= 0.0f || incoming_dt > (1.0f / 30.0f + 1e-6f)) {
        cadence = 1u;
    }
    uint32_t phase = ((cloth32 >> 6) + cur_frame) % cadence;
    if (phase != 0u) {
        if (e) e->pending_dt += incoming_dt;
        s_stats.phive_cloth_skips++;
        return;
    }

    // Accumulate actual skipped time rather than multiplying by cadence. That is exact on
    // the first gated frame and across camera cuts, visibility changes, and settle loops.
    if (e && e->pending_dt > 0.0f) {
        v_set32(&c->v[0], f32_bits(incoming_dt + e->pending_dt));
        e->pending_dt = 0.0f;
    }

    s_stats.phive_cloth_runs++;
    uint32_t cslot = perf_cpu_slot(c);
    uint8_t prev_active = s_in_phive_cloth_active[cslot];
    s_in_phive_cloth_active[cslot] = 1u;
    orig(c);
    s_in_phive_cloth_active[cslot] = prev_active;
}

// ============================================================================
// 8. Wave 21 Layer3D Clean Pass Cuts:
//    - 0x02b26ad0 / 0x02b26ca0 : SSAO draw / release (fallback slot 15 = WHITE 1.0)
//    - 0x02b1eb10 / 0x02b1eb80 : Planar Reflection draw / release (fallback slot 13 = BLACK 0.0)
//    Disassembly proof (hot_0_t1_008.c:3095-3232, hot_0_t1_010.c:3013-3045,
//    main_p7_007.c:26702-26715, hot_0_t2_010.c:2392-2407):
//      - 0x02b26ad0(x0=this, x1=draw_ctx, x2=view, x3=target_buf): writes [view+0x98] (slot 15)
//      - 0x02b26ca0(x0=this, x1=view): frees SSAO DynTex + tail-calls 0x02ade7a0(view, 15)
//      - 0x02b1eb10(x0=this, x1=draw_ctx, x2=view): writes [view+0x88] (slot 13)
//      - 0x02b1eb80(x0=this, x1=view): frees Planar Reflection DynTex via 0x02a87900
//      - 0x02ade7a0(x0=view, w1=slot): binds gsys built-in fallback texture at [view+0x20+slot*8]
//        (slot 15 = WHITE 1.0, slot 13 = BLACK 0.0) -> ZERO DynTex aliasing, ZERO flicker, ZERO RAM!
// ============================================================================

void hle_perf_ssao_draw(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SSAO_DRAW);
    if (!orig) return;

    uint64_t view = c->x[2];
    if (!s_cfg.enabled || !s_cfg.gate_ssao || s_st.warmup_remaining > 0u) {
        s_st.ssao_cut_latched = false;
    } else if (!s_st.ssao_cut_latched) {
        if (s_st.last_frame_draws >= 400u && s_st.pressure >= 0.45f) {
            s_st.ssao_cut_latched = true;
        }
    } else {
        // Hysteresis release band: never chatter ON/OFF when pressure hovers around 0.45
        // or draws hover around 400 during dense-island dialogue/transitions.
        if (s_st.last_frame_draws < 340u || s_st.pressure <= 0.25f) {
            s_st.ssao_cut_latched = false;
        }
    }

    if (s_st.ssao_cut_latched && view != 0ull) {
        s_st.ssao_skipped_this_frame = true;
        // W24: Clear ssao_obj+0x6c8 = 0 while SSAO is skipped so unhooked f_2b265b0 (ShadowMask)
        // does NOT bind the freed 512x288 R8 TexA as input while allocating TexA as its own RT!
        s_st.ssao_saved_obj = 0ull;
        if (c->mem != NULL && perf_va_ok(c->x[0], 0x428ull)) {
            uint64_t ssao_obj = le_ld64(c->mem + (uint32_t)c->x[0] + 0x420u);
            if (ssao_obj != 0ull && perf_va_ok(ssao_obj, 0x6c9ull)) {
                s_st.ssao_saved_obj = ssao_obj;
                s_st.ssao_saved_en  = le_ld8(c->mem + (uint32_t)ssao_obj + 0x6c8u);
                le_st8(c->mem + (uint32_t)ssao_obj + 0x6c8u, 0u);
            }
        }
        uint64_t saved_x0 = c->x[0];
        uint64_t saved_x1 = c->x[1];
        c->x[0] = view;
        c->x[1] = 15ull; // slot 15 (+0x98) = gsys built-in WHITE 1.0 fallback texture
        guest_call(c, ACNH_PERF_VA_VIEW_SET_FALLBACK_TEX);
        c->x[0] = saved_x0;
        c->x[1] = saved_x1;
        s_stats.ssao_skips++;
        return;
    }

    s_st.ssao_skipped_this_frame = false;
    s_st.ssao_saved_obj = 0ull;
    s_stats.ssao_runs++;
    orig(c);
}

void hle_perf_ssao_release(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SSAO_RELEASE);
    if (!orig) return;

    if (s_st.ssao_skipped_this_frame) {
        if (s_st.ssao_saved_obj != 0ull && c->mem != NULL && perf_va_ok(s_st.ssao_saved_obj, 0x6c9ull)) {
            le_st8(c->mem + (uint32_t)s_st.ssao_saved_obj + 0x6c8u, s_st.ssao_saved_en);
        }
        s_st.ssao_saved_obj = 0ull;
        s_st.ssao_skipped_this_frame = false;
        return;
    }
    orig(c);
}

void hle_perf_planar_refl_draw(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PLANAR_REFL_DRAW);
    if (!orig) return;

    uint64_t view = c->x[2];
    if (!s_cfg.enabled || !s_cfg.gate_planar_refl || s_st.warmup_remaining > 0u) {
        s_st.refl_cut_latched = false;
    } else if (!s_st.refl_cut_latched) {
        if (s_st.last_frame_draws >= 420u && s_st.pressure >= 0.50f) {
            s_st.refl_cut_latched = true;
        }
    } else {
        // Hysteresis release band: never chatter ON/OFF when pressure hovers around 0.50
        // or draws hover around 420 during dense-island dialogue/transitions.
        if (s_st.last_frame_draws < 360u || s_st.pressure <= 0.30f) {
            s_st.refl_cut_latched = false;
        }
    }

    if (s_st.refl_cut_latched && view != 0ull) {
        s_st.refl_skipped_this_frame = true;
        uint64_t saved_x0 = c->x[0];
        uint64_t saved_x1 = c->x[1];
        c->x[0] = view;
        c->x[1] = 13ull; // slot 13 (+0x88) = gsys built-in BLACK 0.0 fallback texture
        guest_call(c, ACNH_PERF_VA_VIEW_SET_FALLBACK_TEX);
        c->x[0] = saved_x0;
        c->x[1] = saved_x1;
        s_stats.refl_skips++;
        return;
    }

    s_st.refl_skipped_this_frame = false;
    s_stats.refl_runs++;
    orig(c);
}

void hle_perf_planar_refl_release(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PLANAR_REFL_RELEASE);
    if (!orig) return;

    if (s_st.refl_skipped_this_frame) {
        s_st.refl_skipped_this_frame = false;
        return;
    }
    orig(c);
}

// ============================================================================
// Explicit registration (call from loader.c after game_hot_hle_*_register)
// ============================================================================

void acnh_perf_register(void) {
    perf_ensure_init();
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_DRAW,  acnh_perf_gate_depth_shadow,      "perf::DepthShadow::draw");
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_CALC,  acnh_perf_gate_depth_shadow_calc, "perf::DepthShadow::calc");
    hle_override(ACNH_PERF_VA_ENVMAP_DRAW,        acnh_perf_gate_envmap,            "perf::CubeMapMgr::draw");
    hle_override(ACNH_PERF_VA_HAVOK_CLOTH_SIM,    acnh_perf_gate_havok_cloth,       "perf::hclSimulateOperator::operate");
    hle_override(ACNH_PERF_VA_HAVOK_CLOTH_THUNK,  acnh_perf_gate_havok_cloth,       "perf::hclSimulateOperator::thunk");
    hle_override(ACNH_PERF_VA_APP_GF_PROC_FRAME,  acnh_perf_realtime_proc_frame,    "perf::AppGF::procFrame_");
    hle_override(ACNH_PERF_VA_WORLDAO_SET_CENTER, hle_perf_worldao_set_center,      "perf::WorldAoMap::setCenter");
    hle_override(ACNH_PERF_VA_WORLDAO_DRAW_IMPL,  hle_perf_worldao_draw_impl,       "perf::WorldAoMap::drawImpl");

    // Phase 2 hooks
    hle_override(ACNH_PERF_VA_ENV_PALETTE_CALC,   acnh_perf_gate_env_palette,       "perf::EnvPalette::calc");
    hle_override(ACNH_PERF_VA_SKY_ATMO_CALC,      acnh_perf_gate_sky_atmo,          "perf::SkyAtmo::calc");
    hle_override(ACNH_PERF_VA_SPAWN_CHECK_0,      acnh_perf_gate_spawn_check,       "perf::SpawnScanner::check");
    hle_override(ACNH_PERF_VA_SPAWN_SCAN_1,       acnh_perf_gate_spawn_scan1,       "perf::SpawnScanner::roll1");
    hle_override(ACNH_PERF_VA_SPAWN_SCAN_2,       acnh_perf_gate_spawn_scan2,       "perf::SpawnScanner::roll2");
    hle_override(ACNH_PERF_VA_WEATHER_WIND_CALC,  acnh_perf_gate_weather_clear,     "perf::WeatherMgr::calcWind");
    hle_override(ACNH_PERF_VA_WATER_WAVE_CALC,    acnh_perf_gate_water_wave,        "perf::WaterModelMgr::calcWave");
    hle_override(ACNH_PERF_VA_PUTITEM_PRIORITY,   acnh_perf_gate_putitem_priority,  "perf::PutItemMgr::priority");
    hle_override(ACNH_PERF_VA_PROC_GRASS,         acnh_perf_gate_proc_grass,        "perf::mProcGrass");
    hle_override(ACNH_PERF_VA_FIELD_OUTSIDE_OBJ,  acnh_perf_gate_field_outside,     "perf::FieldOutsideObj");
    hle_override(ACNH_PERF_VA_WEATHER_BB_SYNC,    acnh_perf_gate_weather_bb,        "perf::WeatherBB::sync");

    // Wave 17 hooks (Phase-3 ModelComponent cull cache + SkyDome/SkyEnv/SoundAtten decimation)
    hle_override(ACNH_PERF_VA_MODEL_COMP_CALC_CULL, acnh_perf_gate_model_cull,      "perf:ModelComp::calcCull");
    hle_override(ACNH_PERF_VA_SKYDOME_CALC,         acnh_perf_gate_skydome,         "perf::ParkVR::skyDome");
    hle_override(ACNH_PERF_VA_SKY_ENV_CTRL,         acnh_perf_gate_sky_env_ctrl,    "perf::SkyEnv::ctrl");
    hle_override(ACNH_PERF_VA_SOUND_EMITTER_ATTEN,  acnh_perf_gate_sound_atten,     "perf::SoundEmitter::atten");

    // Wave 18 hooks (PanoramaEnv ParamList lerp 3 Hz cache + distance-culled cloth instance eval)
    hle_override(ACNH_PERF_VA_PANORAMA_ENV_LERP,    acnh_perf_gate_panorama_env,    "perf::PanoramaEnv::lerp");
    hle_override(ACNH_PERF_VA_HAVOK_CLOTH_EVAL,     acnh_perf_gate_cloth_instance,  "perf::hclClothInstance::eval");

    // Wave 20 big-swing hooks (also listed in gen.py NO_DIRECT_CALL: 0x02055e70, 0x01044d00, 0x02f5fb80)
    hle_override(ACNH_PERF_VA_SOUND_MGR_CALC,       hle_perf_sound_mgr_calc,        "perf::SoundMgr::calc");
    hle_override(ACNH_PERF_VA_MODEL_SYNC_TRANSFORM, hle_perf_model_sync_transform,  "perf::ModelComp::syncTransform");
    hle_override(ACNH_PERF_VA_PHIVE_CLOTH_CALC,     hle_perf_phive_cloth_calc,      "perf::PhiveCloth::calc");

    // Wave 21 Layer3D clean pass cuts (SSAO + Planar Reflection)
    hle_override(ACNH_PERF_VA_SSAO_DRAW,            hle_perf_ssao_draw,             "perf::Layer3D::ssaoDraw");
    hle_override(ACNH_PERF_VA_SSAO_RELEASE,         hle_perf_ssao_release,          "perf::Layer3D::ssaoRelease");
    hle_override(ACNH_PERF_VA_PLANAR_REFL_DRAW,     hle_perf_planar_refl_draw,      "perf::Layer3D::planarReflDraw");
    hle_override(ACNH_PERF_VA_PLANAR_REFL_RELEASE,  hle_perf_planar_refl_release,   "perf::Layer3D::planarReflRelease");

    // Opt-in delegates: ONLY register if explicitly enabled in config (avoids double-counted shadow_runs & dispatch overhead!)
    if (s_cfg.gate_depth_shadow_cb) {
        hle_override(ACNH_PERF_VA_DEPTH_SHADOW_CB, acnh_perf_gate_depth_shadow_cb,  "perf::DepthShadow::drawCb");
    }
    if (s_cfg.gate_reflection) {
        hle_override(ACNH_PERF_VA_REFLECTION_CB,   acnh_perf_gate_reflection_cb,    "perf::Reflection::drawCb");
    }
    LOG("[perf-hooks] registered 32 engine performance hooks (shadow+calc/envmap/cloth+phive/worldao/p2-w18/p3-mcull+comp/w20-snd+msync/w21-ssao+refl)\n");
}
