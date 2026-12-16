// ACNH v1.0.0 Engine CPU Pass-Gating, Havok Cloth Throttling, Smart Small-Prop Culling,
// Phase 2 Environment/Spawner/Water Caching & Phase 3 Dense-Island Checkerboard Staggering
// (Wii U Espresso PPC32 Big-Endian safe).
//
// All hook targets and struct offsets are verified directly from ACNH v1.0.0 `main` NSO disassembly:
//   - 0x02aa1200 : agl::DepthShadow::draw              (atomic clear + Model(DepthShadow/ZOnly) + unbind)
//   - 0x02aa1380 : agl::DepthShadow::calc              (lockstep cascade/light matrix & frustum calc; bl 0x02aa32e0 @ 0x02aa1450)
//   - 0x02b23970 : Model(DepthShadow/ZOnly) delegate   (opt-in fallback; not hooked unless enabled)
//   - 0x02b205a0 : CubeMapMgr::draw                    (per-face time-sliced Model(CubeMap/Opa+Xlu) + Sky)
//   - 0x02aee9e0 : Model(Reflection/Opa+Xlu) delegate  (opt-in only; reflection_color is DynTex-aliased)
//   - 0x0311eda0 : hclSimulateOperator::operate        (Havok Cloth simulation; thunk at 0x0311ed90)
//   - 0x02c70310 : App::GameFramework::procFrame_      (30 Hz fixed-step real-time speed preservation)
//   - 0x017a0d00 : WorldAoMap::setCenter               (lockstep AO center update; writes [this+0x734..0x73c])
//   - 0x0179fb50 : WorldAoMap::drawImpl                (386x386 WorldAoMap RT draw pass; ~1,100-1,450 draws/f)
//   - 0x0174d230 : EnvPalette::calc                    (hourly env palette interpolation; 2 instances/f)
//   - 0x0178e580 : SkyAtmo::calc                       (pure float3->float4 sky atmosphere scattering)
//   - 0x0159bc70 : SpawnScanner::check                 (fish/insect spawn check; returns bool w0=0 on no-spawn)
//   - 0x015b98b0 : SpawnScanner::rollTable1            (writes *(u32*)x1 = 0xfffe, returns w0=0 on no-spawn)
//   - 0x015ba4c0 : SpawnScanner::rollTable2            (writes *(u32*)x1 = 0xfffe, returns w0=0 on no-spawn)
//   - 0x01204b70 : WeatherMgr::calcWind                (date/time wind vectors; 6 Hz when wind delta < 0.25)
//   - 0x01715bf0 : WaterModelMgr::calcWaveMesh         (ping-pong wave mesh worker; returns w0=1; draw 0x017191c0 runs 30Hz)
//   - 0x01619560 : PutItemMgr::updatePriorityInfoListParralel_ (void; 15 Hz gate; read-only consumer 0x01618b30)
//   - 0x0166b970 : mProcGrass / RiverFlowSakura/Mist/Foam      (void; 15 Hz gate)
//   - 0x01573380 : FieldOutsideObject off-island sync          (void; 15 Hz per-x0 checkerboard gate)
//   - 0x0109be90 : Weather/Wind blackboard sync                (void; 10 Hz gate)
//   - 0x01044e20 : ModelComponent::calcCullingAndVisibility    (bool; Phase-3 stationary cull cache; prev_vis=1 -> x0=1)
//   - 0x017371c0 : ParkVR_m SkyDome calc                       (void; w1!=0 always runs; w1==0 decimated to 6 Hz)
//   - 0x01777d40 : Sky/Env Controller                          (void; 10 Hz moving / 6 Hz static; instant cut/clock/AO refresh)
//   - 0x020410c0 : 3D Sound Emitter attenuation                (void; 15 Hz checkerboard stagger on Core 2)
//   - 0x01768dc0 : PanoramaEnv ParamList lerp (LR=0x016840b0)  (void; 3 Hz / 10f cache when srcA/srcB/t unchanged)
//   - 0x0311d710 : hclClothSetupObject::evaluate               (void; far/behind-cam decimated to 5 Hz via m_transformSets)
//   - 0x02055e70 : SoundMgr::calc                              (void; sets built-in 1-frame skip flag +0x1a96d8 at 15 Hz)
//   - 0x01044d00 : ModelComponent::syncTransform               (void; exact static dirty-check Tier 1 + behind-cam 6 Hz Tier 2)
//   - 0x02f5fb80 : PhiveCloth::calc (b 0x02f5ec70)             (void; 15 Hz fg / 5 Hz behind-cam|far with scaled dt, settle-loop safe)
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- Feature flags
#define ACNH_PERF_HAS_WORLDAO              1
#define ACNH_PERF_HAS_PHASE23              1

// ---- Verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_DEPTH_SHADOW_DRAW       0x02aa1200ull
#define ACNH_PERF_VA_DEPTH_SHADOW_CALC       0x02aa1380ull
#define ACNH_PERF_VA_DEPTH_SHADOW_CROP       0x02aa3570ull
#define ACNH_PERF_VA_DEPTH_SHADOW_CROP_LR    0x02aa4928ull
#define ACNH_PERF_VA_DEPTH_SHADOW_RELEASE    0x02aa0d90ull
#define ACNH_PERF_VA_DEPTH_SHADOW_RELEASE_LR 0x02b26decull
#define ACNH_PERF_VA_DEPTH_SHADOW_BIND     0x02a6de00ull
#define ACNH_PERF_VA_DEPTH_SHADOW_UNBIND   0x02a6e100ull
#define ACNH_PERF_VA_DEPTH_SHADOW_CB       0x02b23970ull
#define ACNH_PERF_VA_DEPTH_SHADOW_DIR_LR   0x02b264e8ull
#define ACNH_PERF_VA_ENVMAP_DRAW           0x02b205a0ull
#define ACNH_PERF_VA_REFLECTION_CB         0x02aee9e0ull
#define ACNH_PERF_VA_HAVOK_CLOTH_THUNK     0x0311ed90ull
#define ACNH_PERF_VA_HAVOK_CLOTH_SIM       0x0311eda0ull
#define ACNH_PERF_VA_APP_GF_PROC_FRAME     0x02c70310ull
#define ACNH_PERF_VA_TASKMGR_BEFORE_CALC   0x0297ce80ull
#define ACNH_PERF_VA_WORLDAO_SET_CENTER    0x017a0d00ull
#define ACNH_PERF_VA_WORLDAO_DRAW_IMPL     0x0179fb50ull

// Phase 2 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_ENV_PALETTE_CALC      0x0174d230ull
#define ACNH_PERF_VA_SKY_ATMO_CALC         0x0178e580ull
#define ACNH_PERF_VA_SPAWN_CHECK_0         0x0159bc70ull
#define ACNH_PERF_VA_SPAWN_SCAN_1          0x015b98b0ull
#define ACNH_PERF_VA_SPAWN_SCAN_2          0x015ba4c0ull
#define ACNH_PERF_VA_WEATHER_WIND_CALC     0x01204b70ull
#define ACNH_PERF_VA_WATER_WAVE_CALC       0x01715bf0ull
#define ACNH_PERF_VA_PUTITEM_PRIORITY      0x01619560ull
#define ACNH_PERF_VA_PROC_GRASS            0x0166b970ull
#define ACNH_PERF_VA_FIELD_OUTSIDE_OBJ     0x01573380ull
#define ACNH_PERF_VA_WEATHER_BB_SYNC       0x0109be90ull

// Wave 17 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_MODEL_COMP_CALC_CULL  0x01044e20ull
#define ACNH_PERF_VA_SKYDOME_CALC          0x017371c0ull
#define ACNH_PERF_VA_SKY_ENV_CTRL          0x01777d40ull
#define ACNH_PERF_VA_SOUND_EMITTER_ATTEN   0x020410c0ull

// Wave 18 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_HAVOK_CLOTH_EVAL      0x0311d710ull
#define ACNH_PERF_VA_PANORAMA_ENV_LERP     0x01768dc0ull
#define ACNH_PERF_VA_PANORAMA_ENV_LR       0x016840b0ull
#define ACNH_PERF_VA_PANORAMA_ENV_REC_LR   0x01769b00ull

// Wave Q5 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_DOF_DRAW              0x029f9720ull
#define ACNH_PERF_VA_DRAWLIST_SORT         0x02ae3d90ull
#define ACNH_PERF_VA_WORLDAO_SORT_LR       0x0179fcccull

// Wave 20 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_SOUND_MGR_CALC        0x02055e70ull
#define ACNH_PERF_VA_MODEL_SYNC_TRANSFORM  0x01044d00ull
#define ACNH_PERF_VA_PHIVE_CLOTH_CALC      0x02f5fb80ull

// Wave 21 verified ACNH v1.0.0 guest virtual addresses
#define ACNH_PERF_VA_SSAO_DRAW             0x02b26ad0ull
#define ACNH_PERF_VA_SSAO_RELEASE          0x02b26ca0ull
#define ACNH_PERF_VA_PLANAR_REFL_DRAW      0x02b1eb10ull
#define ACNH_PERF_VA_PLANAR_REFL_RELEASE   0x02b1eb80ull
#define ACNH_PERF_VA_VIEW_SET_FALLBACK_TEX 0x02ade7a0ull
#define ACNH_PERF_VA_MODEL_CALC_MTX        0x02ab7c50ull

// ---- Runtime-configurable tuning knobs
typedef struct AcnhPerfConfig {
    bool     enabled;                     // Master enable switch (default: true)
    bool     gate_depth_shadow;           // Gate pinned 768x768 DepthShadow::draw (default: false; opt-in only)
    bool     gate_depth_shadow_calc;      // Lockstep gate on DepthShadow::calc 0x02aa1380 (default: false; opt-in only)
    bool     gate_depth_shadow_cb;        // Gate 0x02b23970 delegate fallback (default: false; prefer 0x02aa1200)
    bool     gate_envmap;                 // Time-slice CubeMap/EnvMap to 1 face / N frames (default: true)
    bool     gate_reflection;             // Gate 0x02aee9e0 Reflection delegate (default: false; DynTex-aliased!)
    bool     gate_havok_cloth;            // Gate 0x0311eda0 Havok cloth sim (default: true)
    bool     gate_worldao;                // Lockstep gate on WorldAoMap::setCenter + drawImpl (default: true)
    bool     enable_realtime_catchup;     // Bounded 30 Hz procCalc_ catch-up (default: false)
    bool     enable_small_prop_cull;      // Adaptive distant tiny-prop/tiny-shadow culling (default: true)

    // Phase 2 environment / spawner / water switches
    bool     gate_env_palette;            // Cache EnvPalette::calc 0x0174d230 up to 10f / 3 Hz (default: true)
    bool     gate_sky_atmo;               // Cache SkyAtmo 0x0178e580 RGB up to 10f when dir delta < 1e-4 (default: false; opt-in only)
    bool     gate_spawners;               // Decimate fish/insect spawn scanners to 6 Hz under load (default: true)
    bool     gate_weather_clear;          // Decimate WeatherMgr::calcWind 0x01204b70 to 6 Hz when wind delta < 0.25 (default: true)
    bool     gate_water_wave;             // Decimate WaterModelMgr wave mesh worker 0x01715bf0 to 15 Hz (default: false; opt-in only)

    // Phase 3 dense-island checkerboard 15 Hz staggering switches
    bool     enable_actor_phase_stagger;  // Bulletproof ActorProfileId whitelist + distance + 8f warmup stagger (default: true)
    bool     enable_foliage_stagger;      // Legacy checkerboard 15 Hz wind/foliage flow (default: false; loses fixed-step time)
    bool     enable_skel_stagger;         // Checkerboard 15 Hz on stationary non-char SkeletonObj 0x02960c30 (default: true)

    uint32_t warmup_frames;               // Unthrottled frames after boot/scene change (default: 10)
    uint32_t island_draw_threshold;       // Draw count threshold for dense 3D island (default: 400)
    uint32_t scene_3d_draw_threshold;     // Below this = loading/2D menu -> resets warmup (default: 55)

    float    cpu_pressure_lo_ms;          // CPU ms where adaptive pressure begins (default: 25.0)
    float    cpu_pressure_hi_ms;          // CPU ms where adaptive pressure reaches 1.0 (default: 35.0)

    uint32_t shadow_cadence_normal;       // Active 1 in N frames when moving (default: 1 = every frame)
    uint32_t shadow_cadence_static;       // Active 1 in N frames when static + heavy CPU (default: 1 = every frame)
    float    shadow_cut_threshold;        // Light-matrix max_diff triggering instant refresh (default: 2.5)

    uint32_t envmap_frame_interval;       // Render 1 cubemap face every N frames (default: 4)
    uint32_t envmap_heavy_interval;       // Render 1 cubemap face every N frames if heavy CPU (default: 12)

    uint32_t cloth_cadence_normal;        // Cloth active 1 in N frames when draws >= 400 (default: 2 = 15 Hz)
    uint32_t cloth_cadence_heavy;         // Cloth active 1 in N frames when CPU >= 35 ms (default: 3 = 10 Hz)

    uint32_t worldao_cadence_moving;      // WorldAoMap active 1 in N frames while moving (default: 8 = 3.75 Hz)
    uint32_t worldao_cadence_static;      // WorldAoMap active 1 in N frames when static (default: 24 = 1.25 Hz)
    float    worldao_cut_dist;            // XZ distance triggering immediate WorldAoMap refresh (default: 15.0)

    uint32_t catchup_min_interval_frames; // Min rendered frames between catch-up calc ticks (default: 3)
    float    catchup_min_dt_ms;           // Deficit starts accumulating above this frame ms (default: 34.5)
    float    catchup_max_dt_ms;           // Ignore stalls/loads longer than this frame ms (default: 55.0)

    float    prop_cull_max_radius;        // NEVER cull objects with spr >= this (default: 7.5)
    float    prop_cull_min_dist;          // NEVER cull objects closer than this view Z (default: 80.0)
    float    prop_cull_max_ang;           // Max spr/nz ratio culled at pressure=1.0 (default: 0.048)
    float    prop_cull_far_tighten;       // Max far-plane tighten fraction for spr < 6.5 (default: 0.30)
    float    shadow_prop_max_radius;      // Max spr for tiny distant shadow-caster cull (default: 7.5; trees/villagers >= 8.0)
    float    shadow_prop_min_dist;        // Min view Z for tiny shadow-caster cull (default: 60.0)

    // Wave 16 Phase-2 environment/item priority/outside-object switches (under draws>=300 && warmup==0 && pres>=0.35)
    bool     gate_putitem_priority;       // Decimate PutItemMgr::updatePriorityInfoListParralel_ 0x01619560 to 15 Hz (default: true)
    bool     gate_proc_grass;             // Decimate mProcGrass / RiverFlow 0x0166b970 to 15 Hz (default: true)
    bool     gate_field_outside;          // Checkerboard 15 Hz on FieldOutsideObject 0x01573380 (default: true)
    bool     gate_weather_bb;             // Decimate Weather/Wind blackboard sync 0x0109be90 to 10 Hz (default: false; opt-in only)

    // Wave 17 Phase-3 model cull cache & env/audio decimation switches
    bool     gate_model_cull;             // Stationary ModelComponent::calcCull 0x01044e20 cache (default: true)
    bool     gate_skydome;                // Decimate ParkVR_m SkyDome 0x017371c0 (w1==0 only) to 6 Hz (default: false; opt-in only)
    bool     gate_sky_env_ctrl;           // Decimate Sky/Env Controller 0x01777d40 to 10 Hz moving / 6 Hz static (default: false; opt-in only)
    bool     gate_sound_atten;            // Checkerboard 15 Hz on 3D Sound Emitter atten 0x020410c0 (default: false; Wave T disabled to prevent SeaEnvSound surf dropout)

    // Wave 18 Stage B2 component-vtable gating & PanoramaEnv switches
    bool     gate_comp_vtable;            // Safe non-visual component-vtable gating in ActorComponentList::exec (default: true)
    bool     gate_panorama_env;           // Cache PanoramaEnv ParamList lerp 0x01768dc0 (LR=0x016840b0) up to 10f / 3 Hz when |t-last_t|<1e-4 (default: true)

    // Wave 20 big-swing switches
    bool     gate_sound_update;           // Built-in 15 Hz SoundUpdate skip flag at SoundMgr+0x1a96d8 in 0x02055e70 (default: true)
    bool     gate_model_sync;             // Exact static dirty-check & behind-cam 6 Hz gate on ModelComponent::syncTransform 0x01044d00 (default: true)
    bool     gate_phive_cloth;            // Phive Cloth Manager 0x02f5fb80 15 Hz fg / 5 Hz behind-cam|far gate (default: true)

    // Wave 21 Layer3D pass-cut switches
    bool     gate_ssao;                   // Clean SSAO pass cut (0x02b26ad0/ca0 -> fallback slot 15 WHITE) (default: true)
    bool     gate_planar_refl;            // Clean Planar Reflection pass cut (0x02b1eb10/b80 -> fallback slot 13 BLACK) (default: false; opt-in via gate_planar_refl=1)

    // Wave B2: Zero-Twitch 4-Layer Shadow & Secondary-Pass Phase-Stagger switches
    // (All overridable via /vol/external01/acnh_mem.cfg: shadow_small_cull, shadow_zoff_comp,
    //  shadow_static_cache, shadow_phase_stagger)
    bool     enable_shadow_small_cull;    // L1: Projected-texel small-caster culling (30 Hz, 0 twitch) (default: true)
    bool     enable_shadow_zoff_comp;     // L2: Split-cascade C1 cache w/ exact 0-ULP WorldCurve->z_off comp + 15% margin (default: true)
    bool     enable_shadow_static_cache;  // L3: Strict stationary shadow cache (<1e-4 cam/z_off/sun/player) (default: true)
    bool     enable_phase_stagger;        // L4: Strict 1-face/f EnvMap + frame%3 EnvMap/WorldAoMap/C1 phase-stagger (default: true)
    bool     enable_zprepass_skip;        // Skip non-selectable ZPrePass (cfg+0x1100==0) on dense Island at gov>=2 (default: true; rollback: gate_zprepass=0)
    // Wave P: Camera-frustum-aware zero-flicker off-screen shadow caster culling (main_vis==0 ONLY)
    bool     enable_shadow_offscreen_cull; // Cull far behind-cam/side/horizon off-screen shadow-only casters (default: true; rollback: shadow_offscreen_cull=0)
    // Wave Q5/Q10.5: Gameplay DoF & Bloom PostFX cuts on dense Outdoor Island (rollback: gate_dof=0, gate_bloom=0, gate_bloom_tail=0)
    bool     gate_dof;                     // Skip gameplay DoF (mode==0) on dense outdoor Island/Flyover (default: true; 100% ON in CharaMake/Airport/interiors/photo)
    bool     gate_bloom;                   // Clean zero-bloom bypass on dense outdoor Island/Flyover (default: true; 100% ON in CharaMake/Airport/interiors)
    bool     gate_bloom_tail;              // Trim Bloom 64x36 mip-2 tail to 128x72 w/ renormalized weights when Bloom runs (default: true)
    // Wave Q16: Zero-bug-risk outdoor dense-Island CPU relief switches (rollback: q16_rigid_cloth=0, q16_actor_trim=0, gate_sound_update=0)
    bool     q16_rigid_cloth;              // Route PlayerParts & ALL NPCs to 30 Hz rigid root-bone reprojection (0 Havok solves) on dense outdoor Island gov>=3 !ev !cam_cut (default: true)
    bool     q16_actor_trim;               // Enable Wave Q16 dense outdoor gov>=3 actor trim helpers (default: true; rollback: q16_actor_trim=0)
    // Wave Q17: Clean DepthShadow OFF on dense outdoor Island gov>=3 !ev !cam_cut (rollback: gate_depth_shadow_off=0)
    bool     gate_depth_shadow_off;        // Clean DepthShadow OFF (1.0f white D16 clear every frame, 0 shadow draws/calc) on dense outdoor Island gov>=3 !ev !cam_cut (default: true; rollback: gate_depth_shadow_off=0)
    // Wave T B1: Guarded mid-range non-player actor 15 Hz decimation on dense outdoor Island gov>=3 !ev !cam_cut (rollback: b1_midrange_decim=0)
    bool     b1_midrange_decim;            // Selective 15 Hz mid-range non-player actor decimation on dense outdoor Island (default: true on real Wii U / cfg override; rollback: b1_midrange_decim=0)
    // Wave T2: Native 30 Hz foreground NPC animations when close/few on-screen (<=6 visible <=55u or dialogue), keeping invisible cosmetics 15 Hz & off-screen 6-15 Hz (rollback: fg_npc_30hz=0)
    bool     fg_npc_30hz;                  // Native 30 Hz foreground NPC animation/skeleton/LookAt/SpringBone when <=6 visible or in dialogue (default: true; rollback: fg_npc_30hz=0)
    // Wave W2: Close-up outdoor dialogue culling, mcull Path-C->B promotion, WorldCurve horizon plane, & msync far/offscreen trim
    bool     outdoor_ev_cull;              // Distance-bounded close-up outdoor dialogue shadow/0x400/>35u actor culling (default: true; rollback: outdoor_ev_cull=0)
    bool     mcull_path_c_promote;         // Promote Path-C 0x400 models to Path-B O(1) cache when DepthShadow clean-off && WorldAO skipped (default: true; rollback: mcull_path_c_promote=0)
    bool     mcull_horizon_cull;           // Exact conservative WorldCurve horizon plane (0x0173ca00) test in mcull Path-B/C (default: true; rollback: mcull_horizon_cull=0)
    bool     msync_far_trim;               // Safe msync off-screen (>45u cad 24, near behind-cam cad 4) & >40u visible wind prop 6 Hz trim (default: true; rollback: msync_far_trim=0)
} AcnhPerfConfig;

// ---- Live counters & diagnostics
typedef struct AcnhPerfStats {
    uint64_t frames_observed;
    uint32_t warmup_remaining;
    uint32_t last_frame_draws;
    float    cpu_ema_ms;
    float    pressure;

    uint64_t shadow_runs;
    uint64_t shadow_skips;
    uint64_t shadow_camera_cuts;
    uint64_t shadow_calc_runs;
    uint64_t shadow_calc_skips;

    uint64_t envmap_runs;
    uint64_t envmap_skips;
    uint64_t envmap_faces_clamped;

    uint64_t reflection_runs;
    uint64_t reflection_skips;

    uint64_t cloth_runs;
    uint64_t cloth_skips;

    uint64_t catchup_ticks;
    uint64_t catchup_frames_measured;
    uint64_t catchup_debt_ns;

    uint64_t prop_cull_tested;
    uint64_t prop_cull_culled;
    uint64_t shadow_prop_culled;

    uint64_t worldao_runs;
    uint64_t worldao_skips;
    uint64_t worldao_cuts;

    // Phase 2 & 3 counters
    uint64_t env_palette_runs;
    uint64_t env_palette_skips;
    uint64_t sky_atmo_runs;
    uint64_t sky_atmo_skips;
    uint64_t spawner_runs;
    uint64_t spawner_skips;
    uint64_t weather_runs;
    uint64_t weather_skips;
    uint64_t water_wave_runs;
    uint64_t water_wave_skips;

    uint64_t actor_phase_skips;
    uint64_t foliage_skips;
    uint64_t skel_skips;

    // Wave 16 Phase-2 counters
    uint64_t putitem_runs;
    uint64_t putitem_skips;
    uint64_t procgrass_runs;
    uint64_t procgrass_skips;
    uint64_t outside_runs;
    uint64_t outside_skips;
    uint64_t wthr_bb_runs;
    uint64_t wthr_bb_skips;

    // Wave 17 counters
    uint64_t model_cull_runs;
    uint64_t model_cull_skips;
    uint64_t skydome_runs;
    uint64_t skydome_skips;
    uint64_t sky_env_runs;
    uint64_t sky_env_skips;
    uint64_t sound_atten_runs;
    uint64_t sound_atten_skips;

    // Wave 18 counters
    uint64_t comp_skips;
    uint64_t panorama_env_runs;
    uint64_t panorama_env_skips;

    // Wave 20 counters
    uint64_t sound_update_runs;
    uint64_t sound_update_skips;
    uint64_t msync_runs;
    uint64_t msync_skips;
    uint64_t msync_t2_skips;
    uint64_t phive_cloth_runs;
    uint64_t phive_cloth_skips;

    // Wave 21 counters
    uint64_t ssao_runs;
    uint64_t ssao_skips;
    uint64_t refl_runs;
    uint64_t refl_skips;

    // Wave B2 counters (L1 projected-texel cull, L2 split-cascade C1, L2-1C single-cascade C0, L3 strict stationary, L4 phase-stagger, ZPrePass)
    uint64_t shadow_l1_texel_culled;
    uint64_t shadow_c1_runs;
    uint64_t shadow_c1_skips;
    uint64_t shadow_c1_invalidations;
    uint64_t shadow_c0_skips;
    uint64_t shadow_retains;
    uint64_t shadow_static_skips;
    uint64_t phase_stagger_defers;
    uint64_t zprepass_skips;
    // Wave P counters
    uint64_t shadow_offscreen_culled;
    // Wave Q5/Q10.5 counters
    uint64_t dof_runs;
    uint64_t dof_skips;
    uint64_t bloom_runs;
    uint64_t bloom_skips;
    uint64_t worldao_clutter_culled;
} AcnhPerfStats;

// ---- Lifecycle & configuration
void acnh_perf_init(void);
void acnh_perf_register(void);
void acnh_perf_reset_stats(void);

// Call once per presented frame from gx2_device.c / gx2_replay.c (optional: procFrame hook
// also self-clocks via wiiu_time_ns() if not wired).
void acnh_perf_on_frame_end(uint64_t frame_count, uint32_t frame_draws, uint64_t cpu_frame_ns);

// Forces a fresh unthrottled warmup (e.g. on scene load or teleport).
void acnh_perf_notify_scene_change(void);

void acnh_perf_get_config(AcnhPerfConfig *out);
void acnh_perf_set_config(const AcnhPerfConfig *cfg);
void acnh_perf_apply_cfg_buf(const char *buf);
void acnh_perf_get_stats(AcnhPerfStats *out);
void acnh_perf_log_stats(void);

// ---- HLE override entry points (registered by acnh_perf_register)
void acnh_perf_gate_depth_shadow(Cpu *c);         // 0x02aa1200 agl::DepthShadow::draw
void acnh_perf_gate_depth_shadow_calc(Cpu *c);    // 0x02aa1380 agl::DepthShadow::calc (lockstep)
void acnh_perf_gate_shadow_crop(Cpu *c);          // 0x02aa3570 agl::DepthShadow::calcCropMatrix (L2/L2-1C/L3 0-ULP z_off comp)
void acnh_perf_gate_depth_shadow_release(Cpu *c); // 0x02aa0d90 agl::DepthShadow::release (leak-proof 1-frame retention)
void acnh_perf_gate_depth_shadow_cb(Cpu *c);   // 0x02b23970 Model(DepthShadow/ZOnly) delegate
void acnh_perf_gate_envmap(Cpu *c);            // 0x02b205a0 CubeMapMgr::draw
void acnh_perf_gate_reflection_cb(Cpu *c);     // 0x02aee9e0 Model(Reflection/Opa+Xlu) delegate
void acnh_perf_gate_havok_cloth(Cpu *c);       // 0x0311eda0 (+0x0311ed90) hclSimulateOperator::operate
void acnh_perf_realtime_proc_frame(Cpu *c);    // 0x02c70310 App::GameFramework::procFrame_
void hle_perf_worldao_set_center(Cpu *c);      // 0x017a0d00 WorldAoMap::setCenter
void hle_perf_worldao_draw_impl(Cpu *c);       // 0x0179fb50 WorldAoMap::drawImpl

// Phase 2 HLE override entry points
void acnh_perf_gate_env_palette(Cpu *c);       // 0x0174d230 EnvPalette::calc
void acnh_perf_gate_sky_atmo(Cpu *c);          // 0x0178e580 SkyAtmo::calc
void acnh_perf_gate_spawn_check(Cpu *c);       // 0x0159bc70 SpawnScanner::check
void acnh_perf_gate_spawn_scan1(Cpu *c);       // 0x015b98b0 SpawnScanner::rollTable1
void acnh_perf_gate_spawn_scan2(Cpu *c);       // 0x015ba4c0 SpawnScanner::rollTable2
void acnh_perf_gate_weather_clear(Cpu *c);     // 0x01204b70 WeatherMgr::calcWind
void acnh_perf_gate_water_wave(Cpu *c);        // 0x01715bf0 WaterModelMgr::calcWaveMesh
void acnh_perf_gate_putitem_priority(Cpu *c);  // 0x01619560 PutItemMgr::updatePriorityInfoListParralel_
void acnh_perf_gate_proc_grass(Cpu *c);        // 0x0166b970 mProcGrass / RiverFlowSakura/Mist/Foam
void acnh_perf_gate_field_outside(Cpu *c);     // 0x01573380 FieldOutsideObject off-island sync
void acnh_perf_gate_weather_bb(Cpu *c);        // 0x0109be90 Weather/Wind blackboard sync

// Wave 17 HLE override entry points
void acnh_perf_gate_model_cull(Cpu *c);        // 0x01044e20 ModelComponent::calcCullingAndVisibility
void acnh_perf_gate_skydome(Cpu *c);           // 0x017371c0 ParkVR_m SkyDome calc
void acnh_perf_gate_sky_env_ctrl(Cpu *c);      // 0x01777d40 Sky/Env Controller
void acnh_perf_gate_sound_atten(Cpu *c);       // 0x020410c0 3D Sound Emitter attenuation

// Wave 18 HLE override entry points
void acnh_perf_gate_cloth_instance(Cpu *c);    // 0x0311d710 hclClothSetupObject::evaluate (far/behind-cam 5 Hz)
void acnh_perf_gate_panorama_env(Cpu *c);      // 0x01768dc0 PanoramaEnv ParamList lerp (LR=0x016840b0, 3 Hz)

// Wave 20 HLE override entry points
void hle_perf_sound_mgr_calc(Cpu *c);          // 0x02055e70 SoundMgr::calc (built-in 15 Hz SoundUpdate skip flag)
void hle_perf_model_sync_transform(Cpu *c);    // 0x01044d00 ModelComponent::syncTransform (exact static dirty-check + Tier 2)
void hle_perf_phive_cloth_calc(Cpu *c);        // 0x02f5fb80 PhiveCloth::calc (15 Hz fg / 5 Hz behind-cam|far)

// Wave 21 HLE override entry points (Layer3D SSAO & Planar Reflection clean pass cuts)
void hle_perf_ssao_draw(Cpu *c);               // 0x02b26ad0 Layer3D SSAO draw (fallback slot 15 WHITE)
void hle_perf_ssao_release(Cpu *c);            // 0x02b26ca0 Layer3D SSAO release
void hle_perf_planar_refl_draw(Cpu *c);        // 0x02b1eb10 Layer3D Planar Reflection draw (fallback slot 13 BLACK)
void hle_perf_planar_refl_release(Cpu *c);     // 0x02b1eb80 Layer3D Planar Reflection release

// Wave Q5 HLE override entry points (Gameplay DoF cut & WorldAoMap mr < 5.5f clutter filter)
void hle_perf_dof_draw(Cpu *c);                      // 0x029f9720 agl::pfx::DepthOfField::draw
void hle_perf_drawlist_sort_worldao_filter(Cpu *c);  // 0x02ae3d90 gsys::DrawList::heapSortAndGatherFlags (LR=0x0179fccc filter)

// Wave 21 Core-1 upstream shadow-skip, WorldAO-skip, & ZPrePass-skip predicates
bool acnh_perf_is_shadow_skipped(void);
bool acnh_perf_is_worldao_skipped(void);
bool acnh_perf_should_skip_zprepass(void);
void acnh_perf_note_zprepass_skipped(void);

// True live 3D main camera capture (called from sead::LookAtCamera::doUpdateMatrix 0x029a5230)
void acnh_perf_update_live_camera(float ex, float ey, float ez,
                                  float ax, float ay, float az,
                                  float r00, float r01, float r02, float r03,
                                  float r10, float r11, float r12, float r13,
                                  float r20, float r21, float r22, float r23);

// ---- Quality-preserving distant tiny-prop & tiny-shadow culling helpers
// Designed to be called directly inside hle_game_01761420 / hle_game_0166cf30 (game_hot_hle_t3.c)
// after curved-world sphere (cx, cy, cz, spr) is computed and frustum_va != 0.
bool acnh_perf_should_cull_small_prop(const uint8_t *mem, uint32_t frustum_va,
                                      float cx, float cy, float cz, float spr);
bool acnh_perf_should_cull_small_prop_wf(const uint8_t *mem, uint32_t frustum_va,
                                         float cx, float cy, float cz, float spr);
bool acnh_perf_should_cull_small_prop_precomp(float spr, float nz, float dz, float dist_at_sq);
bool acnh_perf_should_cull_small_shadow(const uint8_t *mem, uint32_t frustum_va,
                                        float cx, float cy, float cz, float spr);
bool acnh_perf_should_cull_offscreen_shadow(const uint8_t *mem, uint32_t frustum_va,
                                            float cx, float cy, float cz, float spr);
// Wave W.6 Rank #2: Dense outdoor off-screen shadow-only 4x4 block early-reject parameters
// (true when enabled, post-warmup, dense outdoor gov >= 3; populates live sun dir if available).
bool acnh_perf_offscreen_shadow_blk_params(bool *out_has_sun,
                                           float *out_lx, float *out_ly, float *out_lz);
bool acnh_perf_should_cull_far_horizon_shadow(const uint8_t *mem, uint32_t frustum_va,
                                              float cx, float cy, float cz, float spr);
bool acnh_perf_should_skip_flat_terrain_shadow(float wy, float local_y, float spr,
                                               bool main_vis, float nz);
void acnh_perf_note_shadow_prop_culled(void);

// Wave B2 L1: Projected-texel small-caster culling (30 Hz, 0 twitch)
bool acnh_perf_shadow_small_caster_enabled(void);
bool acnh_perf_should_cull_shadow_texel(float spr, float casc_width, float map_res, uint32_t cascade_idx);
void acnh_perf_note_shadow_l1_texel_culled(void);

// ---- Phase 3 dense-island checkerboard 15 Hz staggering helpers
// Active strictly under dense Island load (draws >= 400 && pres >= 0.45 && warmup == 0).
bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase);
bool acnh_perf_should_skip_component(const Cpu *c, uint64_t comp_va, uint64_t target_pc, uint32_t phase);
bool acnh_perf_should_stagger_foliage(uint64_t obj_va);
bool acnh_perf_should_stagger_distant_skel(uint64_t obj_va);
bool acnh_perf_should_stagger_skel_distant_rig(uint64_t obj_va, float px, float py, float pz, bool stationary);
bool acnh_perf_model_forbids_skel_stagger(const uint8_t *m, uint64_t model, uint64_t mc_hint);
void acnh_perf_skel_stagger_inhibit_push(void);
void acnh_perf_skel_stagger_inhibit_pop(void);
// Wave H: Off-screen Villager cosmetic-only P2/P3 skip (SpringBone/LookAt/Facial/WindQuery/Footstep).
// Returns true ONLY when (mc_flags & 0x600u) == 0u (outside both main & shadow frustums),
// dist_at > 15.0f, !in_event_cutscene, and cam_cut_cooldown == 0. Never skips P1 AI or root transform.
bool acnh_perf_is_offscreen_cosmetic_skip(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags);
// Wave W.6 Rank #4: Main-view-offscreen ((mc_flags & 0x200u) == 0u) micro-cosmetic skip
// (EyeWink/TalkMouth/LookAt/SpringBone/idle NpcXLink — 100% invisible on shadow maps!).
// Same hard shields as acnh_perf_is_offscreen_cosmetic_skip + mc+0x8b0==0 UI preview shield.
bool acnh_perf_is_offscreen_main_cosmetic_skip(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags);

// Wave I shared perf hook APIs (strong defs in acnh_perf_hooks.c; callers provide weak fallbacks).
bool acnh_perf_is_ssao_cut(void);
bool acnh_perf_is_refl_cut(void);
bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va);
bool acnh_perf_should_throttle_attach_model(const uint8_t *mem, uint32_t mc_va, uint32_t parent_mc_va);
bool acnh_perf_should_throttle_offscreen_npc_xlink(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags);
bool acnh_perf_villager_as_conserved_dt(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags,
                                        float incoming_dt, float *out_dt);

// Wave I + Wave Q5 MainScene Core-2 parallel helper latch (strong defs in game_hot_hle_t12_sys.c).
bool t12_c2_mainscene_submit(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                             uint64_t arg0, uint64_t arg1);
bool t12_c2_mainscene_submit_bg(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                                uint64_t arg0, uint64_t arg1);
void t12_c2_mainscene_join(void);

// Wave J shared cross-TU hooks (strong defs in acnh_perf_hooks.c / t14_wait.c / gx2_device.c;
// standalone host tests provide weak fallbacks).
void     game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c);
uint32_t acnh_perf_cpu_gov_level(void);
bool     acnh_perf_dense_island_active(void);
bool     acnh_perf_is_cam_cut_cooldown(void);
float    acnh_perf_get_cam_dist(void);
uint32_t acnh_perf_get_frame_count32(void);
bool     acnh_perf_should_throttle_distant_fish(const uint8_t *mem, uint32_t actor_va,
                                                float px, float pz);
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence);
void     acnh_perf_mark_attach_model_static(uint32_t mc_va);
// Wave L shared cross-TU hooks (strong defs in acnh_perf_hooks.c; callers provide weak fallbacks).
bool     acnh_perf_will_skip_phive_cloth(const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj);
void     acnh_perf_set_phive_cloth_mc_hint(uint32_t mc_va);
bool     acnh_perf_is_distant_onscreen_villager(const uint8_t *mem, uint64_t actor_va, float min_dist);
// Wave M shared cross-TU hooks (strong defs in acnh_perf_hooks.c; callers provide weak fallbacks).
int      acnh_perf_was_mc_skipped_this_frame(uint32_t mc_va);
bool     acnh_perf_try_skip_phive_cloth_fast(const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj, float dt);
bool     acnh_perf_should_skip_static_offscreen_cull(const uint8_t *mem, uint32_t mc_va);
bool     acnh_perf_should_throttle_insect_p2(const uint8_t *mem, uint32_t actor_va,
                                             uint32_t mc_flags, bool stationary);
// Wave N shared cross-TU hooks (strong defs in acnh_perf_hooks.c / game_hot_hle_t12_sys.c;
// callers in standalone host tests provide weak fallbacks).
bool     acnh_perf_villager_bg_15hz_skip(const uint8_t *mem, uint64_t actor_va,
                                         uint32_t mc_flags, bool allow_moving);
void     acnh_perf_record_mc_skipped(uint32_t mc_va);
void     acnh_perf_shadow_stage1_preeval(const uint8_t *mem);
bool     acnh_perf_shadow_preeval_will_skip(void);
bool     acnh_perf_shadow_frame_skipped_this_frame(void);
bool     acnh_perf_should_throttle_distant_fish_p1(const uint8_t *mem, uint32_t actor_va,
                                                   float px, float pz);
bool     t12_audren_is_active(void);
// Wave Q5 shared cross-TU hooks (strong defs in acnh_perf_hooks.c; callers provide weak fallbacks).
uint32_t acnh_perf_get_cloth_lod(uint32_t core_idx);
void     acnh_perf_set_cloth_lod(uint32_t core_idx, uint32_t lod);
bool     acnh_perf_villager_mode_a_skipped(uint64_t actor_va);
bool     acnh_perf_should_skip_gameplay_dof(const uint8_t *mem);
bool     acnh_perf_should_skip_bloom(void);
bool     acnh_perf_should_trim_bloom_tail(void);
// Wave Q16 shared cross-TU hooks (strong defs in acnh_perf_hooks.c; all existing signatures unchanged).
bool     acnh_perf_q16_sound_15hz_active(void);
bool     acnh_perf_q16_actor_trim_active(void);
// Wave Q17 shared cross-TU hook (strong def in acnh_perf_hooks.c; standalone TUs provide weak fallback).
bool     acnh_perf_depth_shadow_clean_off_active(void);
// Wave T B1 shared cross-TU hooks (strong defs in acnh_perf_hooks.c; standalone TUs provide weak fallbacks).
bool     acnh_perf_b1_midrange_decim_enabled(void);
bool     acnh_perf_b1_should_skip_midrange_actor(const uint8_t *mem, uint64_t actor_va,
                                                 uint32_t mc_flags, float px, float pz);
// Wave W2 shared cross-TU hooks (strong defs in acnh_perf_hooks.c; standalone TUs provide weak fallbacks).
bool     acnh_perf_outdoor_dialogue_ev_active(void);
bool     acnh_perf_get_cam_at_xz(float *out_x, float *out_z);
// Wave W.2: Core-1 DepthShadow async dispatch gate & bookkeeping (strong def in acnh_perf_hooks.c;
// weak fallback in game_hot_hle_t22_render_smp.c).
bool     acnh_perf_shadow_async_prepare(Cpu *c, uint64_t ds_obj);
// Wave W.4 Tent Light Fix 2A & 2B:
//   - t14_drain_non_sound_app_jobs: strong def in game_hot_hle_t14_wait.c (drains DynamicLightMgr::postCalc
//     before ModelScene::calc Stage 1 without stealing SoundUpdate 0x020512f0).
//   - acnh_perf_set_bind_light_models / acnh_perf_model_has_bind_light: lock-free double-buffered
//     64-entry table of active ModelBindLight owner gsys::Model* VAs (strong defs in acnh_perf_hooks.c).
void     t14_drain_non_sound_app_jobs(Cpu *c);
void     acnh_perf_set_bind_light_models(const uint32_t *mdls, uint32_t count);
bool     acnh_perf_model_has_bind_light(uint32_t mdl_va);
extern volatile uint32_t g_gx2_fifo_pending;

// Wave H: Compile-time master switch for high-frequency diagnostic profilers
// ([phase], [other-prof], [eui-prof], [eui-top], [jq-prof], [grp-prof], [nongrp-prof],
// [p1-smp], [p1-sm-top], [t22-smp]). Production / certification builds use 0 so zero
// ~700-800 wiiu_time_ns()/frame tax burns Core 1; [ACNH/5S], [ACNH] GX2, [stage],
// [perf-hooks], and [mem] remain 100% active for tools/wiiu_perf_model.py.
#ifndef ACNH_DIAG_PROFILERS
#define ACNH_DIAG_PROFILERS 0
#endif

// Lightweight 32-bit timebase counter for low-overhead internal scheduling/timeouts
// (62.15625 MHz on Espresso Wii U: ~62.156 ticks/us, 65.5us ~= 4073 ticks; wraps every ~69s).
// On non-Wii-U hosts, scales wiiu_time_ns() to the same ~62.5 MHz (~16ns/tick) units.
#ifndef ACNH_WIIU_TB32_DEFINED
#define ACNH_WIIU_TB32_DEFINED 1
#if !defined(__WIIU__)
extern uint64_t wiiu_time_ns(void);
#endif
static inline uint32_t wiiu_tb32(void) {
#if defined(__WIIU__)
    uint32_t t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
#else
    return (uint32_t)(wiiu_time_ns() >> 4);
#endif
}
#endif

// ---- W22: per-phase MAIN-thread wall-clock timers (Core-1 relief telemetry).
// Accumulators are monotonic u32 counters in units of 1024 ns (dt_ns >> 10), written ONLY by
// the main (ActorMgr::calc) thread with plain 32-bit stores (single-copy atomic on PPC32,
// no lwarx/stwcx., no TLS). The 5 s logger keeps its own previous snapshot and reports deltas,
// so "reset" never races the writer. Wrap-safe for intervals < ~73 min.
#ifndef ACNH_PHASE_TIMERS
#define ACNH_PHASE_TIMERS ACNH_DIAG_PROFILERS
#endif

enum {
    ACNH_PH_AMC = 0, // hle_game_0104a1d0 ActorMgr::calc total (entry -> exit)
    ACNH_PH_LST,     //   list loops 1..4 (before ActorMultiCalc::calc)
    ACNH_PH_P0,      //   Phase 0 on main (worker kick + claims + its barrier)
    ACNH_PH_P1,      //   Phase 1 serial (CS + list walk)
    ACNH_PH_PRE,     //   priority-group prescan
    ACNH_PH_P23,     //   Phase 2+3 on main (incl. barriers)
    ACNH_PH_GRP,     //   small-group runs executed by main (subset of P23)
    ACNH_PH_BAR,     //   T12FastBarrier wait on main (subset of P0+P23)
    ACNH_PH_JQ,        // main-thread share of hle_game_029b6550 sead::FixedSizeJQ::run
    ACNH_PH_EUI,       // hle_game_02dd43b0 eui::Calc (entry -> exit)
    ACNH_PH_JQ_SYNC,   // hle_game_029b6e40 sead::WorkerMgr::sync total on main (incl. worker wait)
    ACNH_PH_EUI_DRAW,  // hle_game_02dd44c0 eui::Draw total on main
    ACNH_PH_EV_FLOW,   // hle_game_014616d0 EventFlowMgr::calc on main
    ACNH_PH_MAIN_CALC, // hle_game_01fe5dc0 MainScene::calc total on main
    ACNH_PH_RDR_DRAW,  // hle_game_02a27e80 agl::lyr::RenderDisplay::draw total on main
    ACNH_PH_COUNT
};

typedef struct AcnhPhaseTimers {
    volatile uint32_t acc[ACNH_PH_COUNT];
    volatile uint32_t amc_calls;    // ActorMgr::calc calls (== frames)
    volatile uint32_t jq_calls;     // FixedSizeJQ::run calls on main thread
    volatile uint32_t eui_calls;    // eui::Calc calls on main thread
    volatile uint32_t eui_nm_calls; // eui::Calc calls on a non-main thread (not timed)
    volatile uint32_t grp_claims;   // small-group runs claimed by main
    volatile uint32_t grp_runs;     // small-group runs seen by main (claimed by anyone)
    const void *volatile main_cpu;  // Cpu* of the thread running ActorMgr::calc
} AcnhPhaseTimers;

extern AcnhPhaseTimers g_acnh_phase_timers;

static inline void acnh_phase_acc(uint32_t idx, uint64_t dt_ns) {
    g_acnh_phase_timers.acc[idx] += (uint32_t)(dt_ns >> 10);
}

typedef struct AcnhPhaseSnapshot {
    uint32_t us[ACNH_PH_COUNT]; // microseconds accumulated in the interval
    uint32_t amc_calls;
    uint32_t jq_calls;
    uint32_t eui_calls;
    uint32_t eui_nm_calls;
    uint32_t grp_claims;
    uint32_t grp_runs;
} AcnhPhaseSnapshot;

// Returns the deltas since the previous call (single caller: acnh_perf_log_stats).
void acnh_phase_timers_snapshot_and_reset(AcnhPhaseSnapshot *out);

// ============================================================================
// Wave W.4: Single-word lock-free per-frame predicate cache (0 isync/lwsync!)
// & Opaque 2D overlay / Indoor pressure helpers
// ============================================================================
#define ACNH_PF_CLEAN_SHD_OFF      (1u << 0)
#define ACNH_PF_OUTDOOR_DLG_EV     (1u << 1)
#define ACNH_PF_B1_MIDRANGE_DECIM  (1u << 2)
#define ACNH_PF_DENSE_ISLAND       (1u << 3)
#define ACNH_PF_PROP_DENSE         (1u << 4)
#define ACNH_PF_DENSE_DRAWS        (1u << 5)
#define ACNH_PF_SHD_PREEVAL_SKIP   (1u << 6)
#define ACNH_PF_CAM_CUT_CD         (1u << 7)
#define ACNH_PF_IN_EV              (1u << 8)
#define ACNH_PF_Q16_ACTOR_TRIM     (1u << 9)
#define ACNH_PF_INDOOR_PRESSURE    (1u << 10)
#define ACNH_PF_OPAQUE_2D_OVERLAY  (1u << 11)
#define ACNH_PF_SHADOW_SKIPPED     (1u << 12)
#define ACNH_PF_WORLDAO_SKIPPED    (1u << 13)
#define ACNH_PF_SHD_SMALL_CASTER   (1u << 14)

extern volatile uint32_t g_acnh_perf_flags;
static inline uint32_t acnh_perf_fast_flags(void) {
    return __atomic_load_n(&g_acnh_perf_flags, __ATOMIC_RELAXED);
}
void acnh_perf_note_view0_3d_draw(void);
bool acnh_perf_opaque_2d_overlay_active(void);
bool acnh_perf_indoor_pressure_active(void);

// ============================================================================
// Wave W7: Always-on zero-overhead 6-phase Core-1 + Core-0/Core-2 SMP hardware
// telemetry ([ACNH/C1]). 1 cache line per core on Espresso PPC32 -> zero false
// sharing; uses wiiu_tb32() (mftb) directly even when ACNH_DIAG_PROFILERS == 0.
// ============================================================================
enum {
    ACNH_C1_AMC = 0,
    ACNH_C1_MDL,
    ACNH_C1_RDR,
    ACNH_C1_SHD,
    ACNH_C1_UI,
    ACNH_C1_SUB,
    ACNH_C1_COUNT
};
typedef struct __attribute__((aligned(32))) {
    volatile uint32_t tb[ACNH_C1_COUNT];
    const void *volatile main_cpu;
    uint32_t _pad;
} AcnhC1Tel;
typedef struct __attribute__((aligned(32))) {
    volatile uint32_t amc_tb, amc_cnt;
    volatile uint32_t rnd_tb, rnd_cnt;
    uint32_t _pad[4];
} AcnhC0Tel;
typedef struct __attribute__((aligned(32))) {
    volatile uint32_t amc_tb, amc_cnt;
    volatile uint32_t rnd_tb, rnd_cnt;
    volatile uint32_t shd_tb, shd_cnt;
    uint32_t _pad[2];
} AcnhC2Tel;
extern AcnhC1Tel g_acnh_c1_tel;
extern AcnhC0Tel g_acnh_c0_tel;
extern AcnhC2Tel g_acnh_c2_tel;
void acnh_c1_record_wait_ns(uint64_t dt_ns);
void acnh_c1_tel_log_5s(uint32_t frame_num, uint32_t frames,
                        float cpu_work_ms, float cpu_wait_ms, float rep_ms);

#if !defined(GAME_HOT_HLE_STANDALONE)
#if defined(__WIIU__)
// Out-of-line 2-insn `mftb r3; blr` reader in `.text.hot` (ACNH_HOT): guaranteed JIT-compiled
// in Cemu (avoids Cemu 2.6 interpreter 20x MFTB skew in functions with GCC `mcrf` & avoids 1-insn mftb BBs).
uint32_t acnh_read_tb32(void);
#define ACNH_C1_TB32() acnh_read_tb32()
#else
#define ACNH_C1_TB32() wiiu_tb32()
#endif
// 2.0 s upper bound (124,312,500 ticks @ 62.15625 MHz) filters cold-boot pre-JIT transition wraps.
#define ACNH_C1_TB_MAX_DT 124312500u
#define ACNH_C1_BEGIN() uint32_t _acnh_c1_t0 = ACNH_C1_TB32()
#define ACNH_C1_END(idx) do { \
    uint32_t _acnh_c1_dt = (uint32_t)(ACNH_C1_TB32() - _acnh_c1_t0); \
    if (__builtin_expect(_acnh_c1_dt > 0u && _acnh_c1_dt < ACNH_C1_TB_MAX_DT, 1)) g_acnh_c1_tel.tb[(idx)] += _acnh_c1_dt; \
} while (0)
#define ACNH_C1_SET_MAIN_CPU(cp) do { g_acnh_c1_tel.main_cpu = (cp); } while (0)
#define ACNH_C1_IS_MAIN_CPU(cp) ((const void *)(cp) == g_acnh_c1_tel.main_cpu)
#define ACNH_C0_ADD(fld, t0) do { \
    uint32_t _acnh_c0_dt = (uint32_t)(ACNH_C1_TB32() - (t0)); \
    if (__builtin_expect(_acnh_c0_dt > 0u && _acnh_c0_dt < ACNH_C1_TB_MAX_DT, 1)) g_acnh_c0_tel.fld##_tb += _acnh_c0_dt; \
    g_acnh_c0_tel.fld##_cnt++; \
} while (0)
#define ACNH_C2_ADD(fld, t0) do { \
    uint32_t _acnh_c2_dt = (uint32_t)(ACNH_C1_TB32() - (t0)); \
    if (__builtin_expect(_acnh_c2_dt > 0u && _acnh_c2_dt < ACNH_C1_TB_MAX_DT, 1)) g_acnh_c2_tel.fld##_tb += _acnh_c2_dt; \
    g_acnh_c2_tel.fld##_cnt++; \
} while (0)
#else
#define ACNH_C1_BEGIN() do {} while (0)
#define ACNH_C1_END(idx) do { (void)(idx); } while (0)
#define ACNH_C1_SET_MAIN_CPU(cp) do { (void)(cp); } while (0)
#define ACNH_C1_IS_MAIN_CPU(cp) ((void)(cp), false)
#define ACNH_C0_ADD(fld, t0) do { (void)(t0); } while (0)
#define ACNH_C2_ADD(fld, t0) do { (void)(t0); } while (0)
#endif

#ifdef __cplusplus
}
#endif
