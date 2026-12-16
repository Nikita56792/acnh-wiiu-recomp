// ACNH v1.0.0 Engine CPU Pass-Gating, Havok Cloth Throttling, Smart Small-Prop Culling,
// Phase 2 Environment/Spawner/Water Caching & Phase 3 Dense-Island Checkerboard Staggering.
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe: every guest memory read/write uses le_ld*/le_st*
// helpers from guest_mem.h with strict VA range validation.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "acnh_perf_hooks.h"
#include "cpu.h"
#include "guest_mem.h"

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#ifndef ACNH_PERF_HOOKS_STANDALONE
#include "rt.h"
#include "wiiu_platform.h"
#ifdef __WIIU__
#include <stdio.h>
#include <coreinit/cache.h>
#include <coreinit/filesystem.h>
#endif
#define PERF_VA_LO GUEST_LO
#define PERF_VA_HI GUEST_HI
#define ACNH_PERF_CLOCK_GOT_VA     0x042d1cd0ull
#define ACNH_PERF_FRUSTUM_GOT_VA   0x042d0780ull
#define ACNH_PERF_RENDERER_GOT_VA  0x042e8158ull
#define ACNH_PERF_EVENTFLOW_GOT_VA 0x042d3d98ull
#define ACNH_PERF_SINCOS_GOT_VA    0x042d1428ull
#define ACNH_PERF_NET_GOT_VA       0x042d0df0ull
#define ACNH_PERF_MTX34_ID_GOT_VA  0x042d17b0ull
// Runtime platform flag (strong bool in gx2_device.c: true on Real Wii U hardware, false on Cemu).
extern bool g_gx2_is_real_wiiu;
// Wave W5.6: HLE real-Wii-U policy override (strong def in gx2_device.c under __WIIU__ matching rt.h;
// weak fallback on non-Wii-U host builds -> 0 undef relocs).
#ifdef __WIIU__
extern bool g_hle_real_wiiu_policy;
#else
__attribute__((weak)) bool g_hle_real_wiiu_policy = false;
#endif
// Wave O.5: Core-0 GX2 replay EMA ms (strong def in gx2_device.c; 0.0f in standalone host tests).
__attribute__((weak)) volatile float g_gx2_last_rep_ms = 0.0f;
#ifdef __WIIU__
extern float __ieee754_sqrtf(float);
#define perf_sqrtf(x) __ieee754_sqrtf(x)
#else
#define perf_sqrtf(x) sqrtf(x)
#endif
// Optional Tier-9A native C HLE for 0x0178e580 (weak fallback body -> 0 undefined weak relocs!).
__attribute__((weak)) void hle_game_0178e580(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_SKY_ATMO_CALC);
    if (fn) fn(c);
}
// Wave 25: Tier-17 native C HLE for 0x0311eda0 (hclSimulateOperator::operate).
// acnh_perf_register() runs after game_hot_hle_t17_cloth_register(), so call it directly!
extern void hle_game_0311eda0(Cpu *c);
// Wave B2: Tier-2 native C HLE for 0x02aa3570 (agl::DepthShadow::calcCropMatrix).
// acnh_perf_register() runs after game_hot_hle_t2_register(), so call it directly!
extern void hle_game_02aa3570(Cpu *c);
// Wave T A2: Tier-53 native C HLE for 0x02aa1200 (agl::DepthShadow::draw in game_hot_hle_t53_wave_q4.c).
// acnh_perf_register() runs after game_hot_hle_t53_wave_q4_register(), so call it directly
// (calling dispatch_lookup(0x02aa1200) fell back to lifted f_2aa1200, bypassing clean_shadow_off!).
extern void hle_game_02aa1200(Cpu *c);
// Wave C+: Tier-33 native C HLEs for 0x0166b970, 0x01044e20, 0x02055e70 (weak fallback bodies -> 0 undef weaks!).
__attribute__((weak)) void hle_game_0166b970(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_PROC_GRASS);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_01044e20(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_MODEL_COMP_CALC_CULL);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_02055e70(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_SOUND_MGR_CALC);
    if (fn) fn(c);
}
// Wave W.6: Direct native C HLEs for CloudDrawer (t53), WeatherBB (t51), EnvPalette & PanoramaEnv (t55)
// (eliminates 4 lifted-code bypasses; weak fallback bodies -> 0 undef weaks!).
__attribute__((weak)) void hle_game_017371c0(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_SKYDOME_CALC);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_0109be90(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_WEATHER_BB_SYNC);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_0174d230(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_ENV_PALETTE_CALC);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_01768dc0(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_PANORAMA_ENV_LERP);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_02aa1380(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_CALC);
    if (fn) fn(c);
}
// Wave L WL-P23-2b: Direct native C HLE for 0x02f5ec70 (PhiveCloth::calcInner in t23_p1.c).
__attribute__((weak)) void hle_game_02f5ec70(Cpu *c) {
    GuestFn fn = dispatch_lookup(0x02f5ec70ull);
    if (fn) fn(c);
}
// Wave Q9-2C: Direct native C HLE for 0x02f5fa00 (PhiveCloth::updateBones in t20_cloth2.c;
// flag_w2=1 performs rigid 30 Hz root-bone reprojection on 15 Hz skipped frames!).
__attribute__((weak)) void hle_game_02f5fa00(Cpu *c) {
    GuestFn fn = dispatch_lookup(0x02f5fa00ull);
    if (fn) fn(c);
}
// Wave Q15: Blend==0-safe rigid 30 Hz root-bone reprojection wrapper (strong def in t20_cloth2.c).
__attribute__((weak)) void hle_game_02f5fa00_reproject(Cpu *c) {
    hle_game_02f5fa00(c);
}
// Wave 20: sync deferred SoundUpdate at frame-end (0x02c70310) before next frame's TaskMgr::beforeCalc
extern void game_hot_hle_t14_sync_deferred_sound(Cpu *c);
// Wave J1-A: weak fallback for deferred Doubutsugo voice synth drain (strong def in game_hot_hle_t14_wait.c)
__attribute__((weak)) void game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c) { (void)c; }
#ifdef __WIIU__
// Wave 69: register AcnhMain OSThread* for accurate Core-1 GPU-wait telemetry attribution (weak fallback body)
__attribute__((weak)) void gx2_register_cpu_main_thread(void) {}
#endif
#else
// Standalone host unit-test shims (provided by tools/test_acnh_perf_hooks.py)
#include <stdio.h>
#define LOG(...) ((void)0)
#define PERF_VA_LO 0x00001000ull
#define PERF_VA_HI 0x80000000ull
#define ACNH_PERF_CLOCK_GOT_VA     0x0000f000ull
#define ACNH_PERF_FRUSTUM_GOT_VA   0x0000f008ull
#define ACNH_PERF_RENDERER_GOT_VA  0x0000f010ull
#define ACNH_PERF_EVENTFLOW_GOT_VA 0x0000f018ull
#define ACNH_PERF_SINCOS_GOT_VA    0x0000f020ull
#define ACNH_PERF_NET_GOT_VA       0x0000f028ull
#define ACNH_PERF_MTX34_ID_GOT_VA  0x0000f030ull
__attribute__((weak)) void game_hot_hle_t14_sync_deferred_doubutsugo(Cpu *c) { (void)c; }
extern bool g_gx2_is_real_wiiu;
// Wave O.5: Core-0 GX2 replay EMA ms (strong def in gx2_device.c; 0.0f in standalone host tests).
__attribute__((weak)) volatile float g_gx2_last_rep_ms = 0.0f;
// Wave R0/R1/R2 + Wave T A1 + Wave W5.6 standalone shims matching rt.h
// (rt_heap_destroy_epoch / rt_scene_destroy_epoch / rt_is_real_wiiu).
#if !defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_TEST)
__attribute__((weak)) volatile uint32_t g_heap_destroy_epoch   = 1u;
__attribute__((weak)) volatile uint32_t g_scene_destroy_epoch  = 1u;
__attribute__((weak)) bool              g_hle_real_wiiu_policy = false;
#else
extern volatile uint32_t g_heap_destroy_epoch;
extern volatile uint32_t g_scene_destroy_epoch;
extern bool              g_hle_real_wiiu_policy;
#endif
static inline uint32_t rt_heap_destroy_epoch(void) {
    return __atomic_load_n(&g_heap_destroy_epoch, __ATOMIC_ACQUIRE);
}
static inline __attribute__((unused)) uint32_t rt_scene_destroy_epoch(void) {
    return __atomic_load_n(&g_scene_destroy_epoch, __ATOMIC_ACQUIRE);
}
static inline bool rt_is_real_wiiu(void) {
    return g_gx2_is_real_wiiu || __atomic_load_n(&g_hle_real_wiiu_policy, __ATOMIC_RELAXED);
}
#define perf_sqrtf(x) sqrtf(x)
GuestFn  dispatch_lookup(uint64_t addr);
void     guest_call(Cpu *c, uint64_t addr);
void     hle_override(uint64_t guest_addr, void (*fn)(Cpu *c), const char *name);
uint64_t wiiu_time_ns(void);
void     acnh_perf_test_set_core_id(uint32_t cid);
#endif

#ifndef ACNH_HOT
#define ACNH_HOT
#endif

static inline bool perf_is_real_wiiu_policy(void) {
    return rt_is_real_wiiu() || __atomic_load_n(&g_hle_real_wiiu_policy, __ATOMIC_RELAXED);
}

#define ACNH_PERF_CORES               3u
#define ACNH_CLOTH_SEEN_SLOTS         64u
#define ACNH_PHIVE_CLOTH_SLOTS        64u
#define ACNH_VILLAGER_AS_SLOTS        64u
#define ACNH_SEEN_256_SLOTS           256u
#define ACNH_ACTOR_AGE_SETS           1024u
#define ACNH_MSYNC_SETS               1024u
#define ACNH_ENVPAL_CACHE_SLOTS       4u
#define ACNH_PANORAMA_ENV_CACHE_SLOTS 8u
#define ACNH_SKY_ATMO_CACHE_SLOTS     2u
#define ACNH_SHD_MAX_CASC             4u
#define ACNH_SSAO_STACK_MAX           4u
#define ACNH_NON_3D_EXIT_DEBOUNCE_FRAMES 30u

// Wave B2: Core-1 per-frame shadow execution modes
#define ACNH_SHD_MODE_FULL            0u // Render all cascades (expand C1+ by +15%, or C0 by +10% on n_casc==1 when moving)
#define ACNH_SHD_MODE_C0_ONLY         1u // L2: Render C0 fresh (30 Hz), reuse C1+ with exact 0-ULP WorldCurve->z_off comp
#define ACNH_SHD_MODE_STATIC_SKIP     2u // L3: Strictly stationary (<1e-4 cam/z_off/sun/player) -> skip all cascades, lock M_shd
#define ACNH_SHD_MODE_C0_CACHED       3u // L2-1C: Single-cascade (n_casc==1) 15 Hz moving cache w/ 0-ULP WorldCurve->z_off comp

// Wave B2 L4: Disjoint frame % 3 phase-stagger slots (zero EnvMap / WorldAoMap / C1 stacking)
#define ACNH_PHASE_SLOT_ENVMAP        0u
#define ACNH_PHASE_SLOT_WORLDAO       1u
#define ACNH_PHASE_SLOT_CASC1         2u

typedef struct PerfShadowCascCache {
    bool  valid;
    bool  has_margin;    // True when P_light was rendered with +15% L2 guard margin & full {0,0,1,1} scissor
    float v_light[12];   // Unshifted [casc + 0x150..0x17f] (3x4 row-major) at render frame t_0
    float p_light[16];   // Texel-snapped [casc + 0x2a0..0x2df] (4x4 row-major) at render frame t_0
    float diag;          // Original [casc + 0x124] frustum diagonal at render frame t_0
    float zoff;          // WorldCurve->z_off ([h78 + 0x38]) at render frame t_0
    float blend;         // WorldCurve->blend ([h78 + 0x3c]) at render frame t_0
} PerfShadowCascCache;

// Target 30 Hz simulation tick period in nanoseconds (1,000,000,000 / 30)
#define ACNH_TICK_NS 33333333ull
// Minimum draws for distant tiny-clutter / tiny-shadow culling (dense outdoor Island ONLY, never interiors)
#define ACNH_PROP_CULL_MIN_DRAWS 800u
// Minimum draws for Phase 2 environment/spawner/water decimation (active 3D island)
#define ACNH_PHASE2_MIN_DRAWS    300u
// Minimum draws & pressure for Phase 3 dense-island gating
#define ACNH_PHASE3_MIN_DRAWS    400u
#define ACNH_PHASE3_MIN_PRESSURE 0.45f
// Minimum pressure for distance- & frustum-gated Island actor/skeleton staggering
#define ACNH_STAGGER_MIN_PRESSURE 0.35f
// Only engage wall-clock self-clock fallback if acnh_perf_on_frame_end() has been silent > 2 s
#define ACNH_EXT_FRAME_TIMEOUT_MS 2000

// ============================================================================
// Internal state
// ============================================================================

typedef struct EnvPaletteCacheSlot {
    uint64_t obj_va;
    uint64_t last_run_frame;
    uint32_t pal_sig;
    uint32_t epoch;
    float    last_tod;
} EnvPaletteCacheSlot;

typedef struct PanoramaEnvCacheSlot {
    uint64_t dst_va;
    uint64_t src_a;
    uint64_t src_b;
    uint64_t last_run_frame;
    uint32_t epoch;
    float    last_t;
} PanoramaEnvCacheSlot;

typedef struct SkyAtmoCacheSlot {
    uint64_t obj_va;
    uint64_t last_run_frame;
    uint32_t epoch;
    uint32_t consec_skips;
    float    in_x, in_y, in_z;
    uint32_t out_v0, out_v1, out_v2, out_v3;
} SkyAtmoCacheSlot;

typedef struct SeenU32Entry {
    uint32_t key;
    uint32_t epoch;
} SeenU32Entry;

typedef struct ActorAgeEntry {
    uint32_t va;
    uint32_t first_frame;
    uint32_t last_frame;
    uint32_t epoch;
    uint32_t p3_drift_epoch;
} ActorAgeEntry;

typedef struct McCullPosEntry {
    uint32_t mc_va;
    uint32_t last_frame;
    uint32_t epoch;
    uint32_t px_bits;
    uint32_t py_bits;
    uint32_t pz_bits;
    uint32_t proved_drift_epoch;  // Matches s_st.cam_drift_epoch when sphere proven outside both frustums
    uint32_t proved_frame_margin; // Wave Q14 Rank 7: [31:16]=cur_frame&0xffff, [15:0]=remaining clearance Q8 (32B cache line!)
} McCullPosEntry;

typedef struct MsyncEntry {
    uint32_t mc_va;
    uint32_t first_frame;
    uint32_t last_frame;
    uint32_t xf_va;
    uint32_t model_va;
    uint32_t mtx_sig;
    uint32_t epoch;
    uint8_t  rot[24];
    uint8_t  scale_sec[12];
} MsyncEntry;

typedef struct PhiveClothEntry {
    uint32_t cloth_va;
    uint32_t first_frame;
    uint32_t last_frame;
    uint32_t calls_in_frame;
    uint32_t epoch;
    float    pending_dt;     // timestep of a skipped manager call, consumed by the next real call
    bool     was_paused;     // Wave L: true while paused strictly off-screen (>20u, mc_flags&0x600==0) -> instant flush on wake
    bool     has_last_state; // true once last_mtx/last_wind have been captured from a real solve
    uint32_t idle_solves;    // consecutive real solves with unchanged root transform & wind velocity
    uint32_t idle_skips;     // consecutive idle skips since last periodic safety refresh
    float    last_mtx[12];   // last solved [model + 0x238..+0x267] 3x4 root transform
    float    last_wind[3];   // last solved [cloth + 0xa4..+0xaf] wind velocity
} PhiveClothEntry;

typedef struct VillagerAsEntry {
    uint32_t actor_va;
    uint32_t epoch;
    uint32_t last_frame;
    uint32_t last_flushed_frame; // Wave Q10.5: carries flushed dt from t16 -> t41 on same RUN frame!
    float    pending_dt;     // banked dt from skipped off-screen Villager AS ticks (flushed on tick/wake)
    float    last_flushed_dt;
} VillagerAsEntry;

// Wave Q6 + Wave Q10-3B: Per-NPC stationary position streak tracker for ev=1 silent cutscene
// bystanders (bucket 61 + scene_epoch; tight 0.002f float epsilon absorbs 1-ULP ground-snap/sway).
typedef struct VillagerStatEntry {
    uint32_t actor_va;
    uint32_t epoch;
    uint32_t last_frame;
    float    last_px;
    float    last_py;
    float    last_pz;
    uint32_t streak;
} VillagerStatEntry;

// Wave T2: Compact 16-entry visible foreground Villager/NPC counter (bucket 61 + scene_epoch).
typedef struct VillagerVisEntry {
    uint32_t actor_va;
    uint32_t last_frame;
    uint32_t epoch;
} VillagerVisEntry;

typedef struct PerfLiveCamSnap {
    float    eye_x, eye_y, eye_z;
    float    at_x,  at_y,  at_z;
    float    cam_dist;
    float    r0[4];
    float    r1[4];
    float    r2[4];
    float    move_dist;
    uint32_t cut_cooldown;
} PerfLiveCamSnap;

typedef struct PerfSsaoSavedEntry {
    uint64_t ssao_obj;
    uint32_t heap_epoch;
    uint32_t frame;
    uint8_t  saved_en;
    uint8_t  has_saved_obj;
    uint8_t  _pad[2];
} PerfSsaoSavedEntry;

typedef struct AcnhPerfState {
    bool     initialized;
    uint32_t cur_frame;              // Single-word atomic on PPC32 (Core 0 writes, Core 0/1/2 read)
    uint32_t scene_epoch;            // Monotonic non-zero epoch bumped on scene reset (replaces cross-core memset!)
    uint32_t cam_cut_epoch;          // Monotonic non-zero epoch bumped on camera cut & scene reset
    uint32_t cam_drift_epoch;        // Monotonic non-zero epoch bumped when camera drifts >= 3u from anchor
    uint32_t external_frame_seq;     // Incremented by acnh_perf_on_frame_end()
    uint32_t last_external_frame_ms; // wiiu_time_ns()/1e6 at last acnh_perf_on_frame_end() (atomic word on PPC32)
    bool     has_external_frame;     // True once acnh_perf_on_frame_end() has been called
    uint32_t warmup_remaining;
    uint32_t scene_reset_req;        // Wave W.2: Monotonic scene-reset request counter (Core 1/0 -> Core 0 drain, zero race!)
    uint32_t scene_reset_ack;        // Wave W.2: Core-0 acknowledged scene_reset_req (drained at top of acnh_perf_on_frame_end)
    uint32_t last_frame_draws;
    bool     was_in_3d;
    uint32_t non_3d_streak;          // Wave W1.3: Consecutive low-draw (<exit_thr) frames while in 3D (30f debounce)
    float    cpu_ema_ms;
    float    c1_active_ema_ms;       // Wave Q9-3A: Smoothed Core-1 active procFrame_ ms (from acnh_c1_active_snapshot)
    uint32_t c1_prev_act_k;          // Previous acnh_c1_active_snapshot 1024ns accumulator
    uint32_t c1_prev_act_f;          // Previous acnh_c1_active_snapshot frame counter
    float    pressure;               // Hysteresis-smoothed [0.0 .. 1.0]
    float    draws_ema;              // Smoothed draw-count EMA (alpha=0.15; rejects single-frame WorldAoMap spikes)
    bool     base_island_latched;    // Wave Q9 R1-D1 hysteresis latch: enter draws_ema>=480 && pres>=0.50 for >=4f, exit <240 || pres<0.35
    bool     dense_draws_latched;    // Wave Q9 R1-D1 outdoor governor latch: enter draws_ema>=480 || zoomed heavy outdoor for >=4f, exit <240 or <200x15f
    bool     prop_dense_latched;     // Wave Q9 R1-D1 geometry-density prop/shadow cull latch: enter draws_ema>=480 for >=4f, exit <240 or <200x15f
    bool     dense_island_latched;   // Wave Q9 R1-D1 hysteresis latch: enter (draws_ema>=480 || zoomed heavy outdoor) && (pres>=0.45 || gov>=1), exit <240 || (pres<0.30 && gov==0)
    uint32_t base_island_on_streak;  // Consecutive frames meeting base_island enter criteria
    uint32_t dense_draws_on_streak;  // Consecutive frames meeting dense_draws_latched enter criteria
    uint32_t prop_dense_on_streak;   // Consecutive frames meeting prop_dense_latched enter criteria
    uint32_t dense_island_on_streak; // Consecutive frames meeting dense_island enter criteria
    uint32_t low_draws_streak;       // Consecutive frames with draws < 200 (resets latches at >=15f)
    uint32_t low_p2_draws_streak;    // Wave L5: Consecutive frames with draws < 300 (0.5s debounce for Phase-2 draw gate)
    uint32_t cpu_gov_level;          // Wave C/H adaptive CPU governor level (0..3, atomic single-word)
    uint32_t cpu_gov_up_streak;      // 12-frame debounce counter for stepping up cpu_gov_level
    uint32_t cpu_gov_dn_streak;      // 12-frame debounce counter for stepping down cpu_gov_level
    uint32_t prop_gov_level;         // Wave O geometry-density prop/shadow cull governor tier (gated on prop_dense_latched)
    uint32_t prop_gov_up_streak;
    uint32_t prop_gov_dn_streak;
    uint32_t worldao_skips_u32;      // Wave H atomic u32 mirror of s_stats.worldao_skips (avoids 500B copy on Core 0!)
    uint32_t in_event_cutscene_cached; // Wave Q17: Cached EventFlowMgr+0x1da0 != 0 (0/1, single-word atomic)
    uint32_t ev_seq;                   // Wave W.2: Even/odd seqlock for EventFlow name cache (writers serialized via bucket lock 60)
    uint32_t ev_active_ptr_cached;     // Wave W2: Cached lower-32b active_ev ptr for O(1) EventFlow name cache (single-word atomic)
    uint32_t ev_name_ptr_cached;       // Wave W2: Cached lower-32b ev_name_ptr [active_ev+0x2df8] (single-word atomic)
    uint32_t ev_name_hash_cached;      // Wave W.2: Cached 32-bit FNV-1a fingerprint of EventFlow name (detects FixedSafeString<64> in-place reuse!)
    uint32_t ev_wide_cutscene_cached;  // Wave W2: Cached EventFlow deny-list classification (1=wide/unreadable, 0=close-up allowed; single-word atomic)
    uint32_t ev_overhead_ui_cached;    // Wave W5.6: Cached SNPC_ / stationary overhead outdoor UI classification (1=overhead UI bounds, 0=standard dialogue bounds)
    uint32_t ev_last_sync_frame;       // Wave W4.8: Frame when EventFlow name was last synced (avoids 1,200x/frame FNV1a + seqlock!)
    uint32_t ev_last_sync_valid;       // Wave W4.8: 1 once synced on ev_last_sync_frame; cleared on init/config/scene reset
    bool     depth_shadow_off_latched; // Wave R1 B1: Wide hysteresis latch on Real Wii U (>=35ms OFF, <=27ms ON -> 0 shadow popping!)
    bool     indoor_pressure_latched;  // Wave W4.8 Opt 3: Hysteresis-latched indoor tent pressure mode (4f enter / 15f exit)
    uint32_t indoor_pres_on_streak;
    uint32_t indoor_pres_off_streak;
    volatile uint32_t view0_3d_draws_frame; // Wave W4.8 Opt 4: Core-1 main-view 3D draw count in current frame
    bool     saw_view0_3d_in_scene;         // Wave W4.8 Opt 4: True once acnh_perf_note_view0_3d_draw() fired in current scene
    uint32_t opaque_2d_streak;              // Wave W4.8 Opt 4: Consecutive 0-3D-draw frames with >=16 2D draws (latches at >=2)
    bool     opaque_2d_overlay_latched;     // Wave W4.8 Opt 4: True while opaque full-screen 2D overlay covers paused 3D world
    volatile uint32_t shd_ran_this_frame;   // Wave W4.8 Opt 4: 1 if DepthShadow::draw ran in current frame
    volatile uint32_t dof_ran_this_frame;   // Wave W4.8 Opt 4: 1 if DepthOfField::draw ran in current frame
    volatile uint32_t blm_ran_this_frame;   // Wave W4.8 Opt 4: 1 if Bloom ran in current frame
    volatile uint32_t c1_proc_seq;          // Wave W5.6: Monotonic Core-1 procFrame_ completion seq (guards Core-0 vs Core-1 pipelined frame-end race)
    uint32_t last_c1_proc_seq_at_end;       // Wave W5.6: Core-0 last observed c1_proc_seq in acnh_perf_on_frame_end()

    // DepthShadow (0x02aa1200 draw + 0x02aa1380 calc lockstep) tracking
    uint64_t last_shadow_obj;
    uint32_t last_shadow_heap_epoch;
    uint64_t shadow_local_frame;     // Core-1 local frame counter (incremented in calc, reused in draw: zero cross-core desync)
    uint64_t last_shadow_draw_frame;
    uint64_t last_shadow_eval_frame;
    uint64_t last_shadow_draw_cur_frame;
    uint64_t last_shadow_eval_cur_frame;
    uint32_t shadow_calc_ext_frame;  // cur_frame when DepthShadow::calc began current Core-1 frame
    uint32_t shadow_draw_ext_frame;  // cur_frame when DepthShadow::draw ran (dup-draw detection)
    bool     shadow_calc_saw_frame;  // True between DepthShadow::calc and DepthShadow::draw on Core 1
    bool     has_shadow_drawn;
    bool     shadow_skip_this_frame;
    bool     shadow_skip_active;     // True ONLY inside [DepthShadow::calc(skip) .. DepthShadow::draw(skip)) window
    uint32_t shadow_static_streak;
    uint32_t shadow_run_streak;      // Consecutive post-warmup frames DepthShadow ran (allows WAO/EnvMap at >=4)
    bool     has_prev_shadow_mtx;
    uint8_t  prev_shadow_mtx[64];

    // Wave B2 L2/L3/L4 Core-1 shadow cache, strict-stationary tracker, and phase-stagger state
    uint32_t            shd_b2_epoch;            // Synced to scene_epoch on Core 1 (zero cross-core memset)
    uint64_t            shd_casc_arr;            // [last_shadow_obj + 0x378] cascade array base VA
    uint32_t            shd_n_casc;              // min(max([ds+0x238], 1), [ds+0x370])
    uint32_t            shd_frame_mode;          // ACNH_SHD_MODE_FULL / C0_ONLY / STATIC_SKIP / C0_CACHED
    uint64_t            shd_mode_eval_frame;     // shadow_local_frame when shd_frame_mode was evaluated
    bool                shd_mode_eval_valid;
    bool                shd_retain_next_frame;   // Leak-proof retention flag for 0x02aa0d90 (consumed on skip)
    bool                shd_retained_resident;   // Wave N: True after 0x02aa0d90 retains [ds+0x558] until freed/reset
    uint32_t            shd_skipped_this_frame;  // Wave N: Persists past 0x02aa1200 DepthShadow::draw for full frame
    uint32_t            shd_skipped_frame;       // Wave N: cur_frame when shd_skipped_this_frame was recorded
    uint32_t            shd_preeval_skip;        // Wave N/O: Stage-1/Step-9 conservative pre-eval skip prediction
    uint32_t            shd_preeval_frame;       // Wave N/O: cur_frame when shd_preeval_skip was evaluated
    bool                shd_preeval_valid;       // Wave O: per-frame idempotency guard for acnh_perf_shadow_stage1_preeval()
    uint64_t            last_c1_draw_frame;      // shadow_local_frame of last full C1 render
    uint64_t            last_c1_run_cur_frame;   // cur_frame of last full C1 render (UINT64_MAX = none)
    bool                has_c1_anchor;
    float               c1_anchor_eye[3];
    float               c1_anchor_at[3];
    float               c1_anchor_r0[3];
    float               c1_anchor_r1[3];
    float               c1_anchor_r2[3];
    uint32_t            shd_strict_static_streak;
    bool                shd_has_prev_strict_cam;
    float               shd_prev_eye[3];
    float               shd_prev_at[3];
    float               shd_prev_r0[4];
    float               shd_prev_r1[4];
    float               shd_prev_r2[4];
    bool                shd_has_prev_wc;
    float               shd_prev_zoff;
    float               shd_prev_blend;
    bool                shd_has_prev_center;
    float               shd_prev_center[3];
    PerfShadowCascCache shd_casc_cache[ACNH_SHD_MAX_CASC];
    uint64_t            last_envmap_run_cur_frame;  // cur_frame of last EnvMap run (UINT64_MAX = none)
    uint64_t            last_worldao_run_cur_frame; // cur_frame of last WorldAoMap run (UINT64_MAX = none)

    // Wave 21 Layer3D SSAO (0x02b26ad0/ca0) & Planar Reflection (0x02b1eb10/b80) skip flags
    // + Wave 24 hysteresis latches (prevent frame-to-frame ON/OFF flashing near threshold)
    // + 8/12-frame consecutive debounce (prevents Airport ATM/desk shadow blinking on single-frame draw spikes)
    // + Wave 24 ssao_obj+0x6c8 save/clear to prevent ShadowMask RT/Tex feedback loop on freed TexA
    bool     ssao_skipped_this_frame; // Core-1 ONLY! NEVER cleared from Core 0 in perf_reset_scene_caches()!
    bool     refl_skipped_this_frame; // Core-1 ONLY! NEVER cleared from Core 0 in perf_reset_scene_caches()!
    uint32_t ssao_epoch;              // Core-1 local epoch synced against scene_epoch
    uint32_t refl_epoch;              // Core-1 local epoch synced against scene_epoch
    bool     ssao_cut_latched;
    bool     ssao_cut_interior;      // True when SSAO cut entered via high-pressure interior path (draws>=60, pres>=0.85)
    bool     refl_cut_latched;
    uint32_t ssao_cut_active;        // Wave I atomic mirror: 1 while SSAO is actively cut (0 on scene change/interior/off)
    uint32_t refl_cut_active;        // Wave I atomic mirror: 1 while PlanarRefl is actively cut (0 on scene change/interior/off)
    uint32_t ssao_on_streak;
    uint32_t ssao_off_streak;
    uint32_t ssao_last_eval_frame;
    bool     has_ssao_eval_frame;
    uint32_t refl_on_streak;
    uint32_t refl_off_streak;
    uint32_t refl_last_eval_frame;
    bool     has_refl_eval_frame;
    PerfSsaoSavedEntry ssao_stack[ACNH_SSAO_STACK_MAX]; // Wave W4.8 Opt 3 T1-5: Depth-4 WorkCraft multi-view SSAO stack
    uint32_t ssao_stack_depth;                          // Core-1 ONLY! NEVER cleared from Core 0 in perf_reset_scene_caches()!

    // EnvMap / CubeMap (0x02b205a0) tracking
    uint64_t last_envmap_obj;
    uint32_t last_envmap_heap_epoch;
    uint64_t last_envmap_draw_frame;

    // Reflection delegate (0x02aee9e0) tracking
    uint64_t last_refl_draw_frame;

    // WorldAoMap lockstep gate (0x017a0d00 setCenter + 0x0179fb50 drawImpl)
    uint64_t last_worldao_obj;
    uint32_t last_worldao_heap_epoch;
    uint64_t last_worldao_draw_frame;
    uint64_t last_worldao_eval_frame;
    bool     has_worldao_drawn;
    bool     worldao_skip_this_frame;
    bool     worldao_cut_this_frame;
    bool     worldao_deferred_draw;
    bool     has_worldao_in_pos;
    float    last_worldao_in_x;
    float    last_worldao_in_z;
    float    last_worldao_snapped_x;
    float    last_worldao_snapped_z;

    // Unconditional live camera/player center captured on EVERY 0x017a0d00 entry
    float    live_center_x;
    float    live_center_y;
    float    live_center_z;
    bool     has_live_center;

    // Wave Q2: Live directional sun light-ray vector (unit world vector from sun -> ground)
    // captured from cascade-0 V_light row 2 ([casc0 + 0x170..0x178], negated) via seqlock.
    float    sun_ray_x;
    float    sun_ray_y;
    float    sun_ray_z;
    bool     has_sun_dir;

    // True live 3D main camera captured from sead::LookAtCamera::doUpdateMatrix (0x029a5230)
    // Protected by seqlock s_cam_seq + release/acquire has_live_cam!
    float    cam_eye_x, cam_eye_y, cam_eye_z;
    float    cam_at_x,  cam_at_y,  cam_at_z;
    float    cam_dist;
    float    cam_prev_eye_x, cam_prev_eye_y, cam_prev_eye_z;
    float    cam_prev_at_x,  cam_prev_at_y,  cam_prev_at_z;
    float    cam_anchor_eye_x, cam_anchor_eye_y, cam_anchor_eye_z;
    float    cam_anchor_at_x,  cam_anchor_at_y,  cam_anchor_at_z;
    float    cam_view_r0[4];
    float    cam_view_r1[4];
    float    cam_view_r2[4];
    float    cam_move_dist;
    uint32_t cam_last_update_frame;
    uint32_t cam_cut_cooldown;
    bool     has_live_cam;

    // Real-time 30 Hz catch-up state (0x02c70310)
    uint64_t prev_proc_frame_ns;
    uint64_t catchup_debt_ns;
    uint32_t catchup_cooldown;
    bool     in_catchup_tick;        // Re-entrancy guard

    // Per-core epoch-tagged first-seen hclClothInstance* table
    SeenU32Entry cloth_seen_inst[ACNH_PERF_CORES][ACNH_CLOTH_SEEN_SLOTS];

    // Phase 2 caches & state
    EnvPaletteCacheSlot envpal_cache[ACNH_ENVPAL_CACHE_SLOTS];
    SkyAtmoCacheSlot    sky_atmo_cache[ACNH_SKY_ATMO_CACHE_SLOTS];
    uint64_t            last_weather_obj;
    uint32_t            last_weather_heap_epoch;
    uint64_t            last_weather_frame;
    uint64_t            last_weather_skip_frame;
    uint32_t            last_weather_date_word;
    uint8_t             last_weather_hour;
    float               last_weather_wind;
    bool                has_weather_run;
    bool                has_weather_skip;
    uint64_t            last_water_obj;
    uint32_t            last_water_heap_epoch;
    uint64_t            last_water_frame;
    uint32_t            water_vis_packed;   // Wave Q14.2: bit31=water_vis, bit30=valid, bits29..22=ep8, bits21..0=frame
    bool                has_water_run;
    bool                last_water_was_dry;

    // Wave 16 Phase-2 state
    uint64_t            last_putitem_obj;
    uint32_t            last_putitem_heap_epoch;
    uint64_t            last_putitem_frame;
    bool                has_putitem_run;
    bool                last_putitem_was_static;
    uint64_t            last_procgrass_obj;
    uint32_t            last_procgrass_heap_epoch;
    uint64_t            last_procgrass_frame;
    bool                has_procgrass_run;
    uint64_t            last_wthr_bb_frame;
    bool                has_wthr_bb_run;

    // Wave 17 env/audio/model-cull state (per-core epoch-tagged seen tables)
    SeenU32Entry        skydome_seen_inst[ACNH_PERF_CORES][ACNH_CLOTH_SEEN_SLOTS];
    uint64_t            last_sky_env_obj;
    uint32_t            last_sky_env_heap_epoch;
    uint64_t            last_sky_env_frame;
    uint64_t            last_sky_env_clock_min;
    bool                has_sky_env_run;
    bool                has_sky_env_clock;
    bool                sky_env_weather_dirty; // Wave Q9-3A: Instant SkyEnv refresh on weather/wind change
    SeenU32Entry        sound_seen_inst[ACNH_PERF_CORES][ACNH_SEEN_256_SLOTS];

    // Wave 18 PanoramaEnv ParamList lerp cache
    PanoramaEnvCacheSlot pan_cache[ACNH_PANORAMA_ENV_CACHE_SLOTS];

    // Wave W.6 Rank #8: Core-1-local SoundUpdate 15 Hz toggle (eliminates Core 0/1 parity jitter on Real Wii U!)
    uint32_t            sound_update_epoch;
    bool                sound_update_last_skipped;

    // Phase 3 per-core sharded & epoch-tagged warmup/pos tables (ZERO cross-core contention or memset races!)
    SeenU32Entry        skel_seen_inst[ACNH_PERF_CORES][ACNH_SEEN_256_SLOTS];
    ActorAgeEntry       actor_age[ACNH_PERF_CORES][ACNH_ACTOR_AGE_SETS][2];
    ActorAgeEntry       mc_age[ACNH_PERF_CORES][ACNH_ACTOR_AGE_SETS][4];
    McCullPosEntry      mc_pos_cache[ACNH_PERF_CORES][ACNH_ACTOR_AGE_SETS][4];

    // Wave 20/29 ModelComponent::syncTransform (4-way x 1024 = 4096 LRU, bucket-locked + epoch)
    // & PhiveCloth / Wave I Villager AS conserved-dt tables (bucket-locked + epoch across Core 0/1/2!)
    MsyncEntry          msync_cache[ACNH_MSYNC_SETS][4];
    PhiveClothEntry     phive_cloth[ACNH_PHIVE_CLOTH_SLOTS];
    VillagerAsEntry     villager_as[ACNH_VILLAGER_AS_SLOTS];
    VillagerStatEntry   villager_stat[ACNH_VILLAGER_AS_SLOTS];
    VillagerVisEntry    villager_vis[16];
    uint32_t            villager_as_any_banked; // Atomic fast-path hint (0 = no actor has banked dt)
} AcnhPerfState;

static AcnhPerfConfig s_cfg;
static AcnhPerfState  s_st;
static AcnhPerfStats  s_stats;
static uint32_t       s_last_msync_t1_static_mc[4]; // Wave I per-core (ZERO TLS!) last Tier-1/2 skipped msync mc_va
static uint32_t       s_last_msync_t1_static_ep[4]; // Wave R0: rt_heap_destroy_epoch() tag for s_last_msync_t1_static_mc
static uint32_t       s_phive_cloth_mc_hint[4];     // Wave L per-core (ZERO TLS!) active ClothComp mc_va hint for 0x02f5fb80
static uint32_t       s_phive_cloth_mc_hint_ep[4];  // Wave R0: rt_heap_destroy_epoch() tag for s_phive_cloth_mc_hint
static uint32_t       s_cloth_lod_core[ACNH_PERF_CORES]; // Wave Q5 per-core (ZERO TLS!) 2-bit Havok cloth LOD (0/1/2)
static uint32_t       s_skel_stagger_inhibit[ACNH_PERF_CORES]; // Per-core nesting counter inhibiting 0x02960c30 stagger (ZERO TLS/locks!)
static bool           s_planar_refl_cfg_explicit = false; // Wave R2 C1: distinguishes explicit acnh_mem.cfg gate_planar_refl from Real Wii U default

// Wave Q12: Lock-free 512-entry per-core direct-mapped T1-static ModelComponent cache
// (ZERO locks, ZERO lwarx/stwcx., ZERO __thread!). Populated in perf_msync_try_skip when
// anim_idle && cb_static_idle && pure_kind != 0; queried from hle_game_01044020 (t23_p1.c)
// via acnh_perf_try_t1_static_mc_fast() to bypass 0x01044c70 + 0x01044d00 + 0x02ab7f90
// straight to 0x010455a0 (0-ULP bit-exact!). Invalidated O(1) via cam_cut_epoch.
#define ACNH_T1_STATIC_CACHE_SIZE 512u
typedef struct PerfT1StaticMcEntry {
    uint32_t mc_va;
    uint32_t scene_epoch;
    uint32_t xf_va;
    uint32_t mdl_va;
    uint32_t px, py, pz;
    uint32_t rx, ry, rz;
    uint32_t rx2, ry2, rz2;
    uint32_t sx, sy, sz;
    uint32_t scale_sec[3];
    uint32_t p890_st_hash;
    uint32_t mtx_sig;
    uint8_t  pure_kind;
    uint8_t  _pad[3];
} PerfT1StaticMcEntry;
static PerfT1StaticMcEntry s_t1_static_mc_cache[ACNH_PERF_CORES][ACNH_T1_STATIC_CACHE_SIZE];

// Wave M V1 + Wave Q5: Lock-free 64-entry (va, tag) hashes for AttachModel (040dd428) & Villager Mode-A lockstep.
// Uses ONLY 32-bit aligned atomic stores/loads (ZERO locks, ZERO lwarx/stwcx., ZERO 64-bit atomics).
// tag packs (cur_frame & 0x00ffffffu) | ((scene_epoch & 0xffu) << 24), with 0u reserved as empty/writing.
#define ACNH_MC_SKIP_HASH_SIZE 64u
typedef struct PerfMcSkipEntry {
    uint32_t mc_va;
    uint32_t tag;
} PerfMcSkipEntry;
static PerfMcSkipEntry s_mc_skip_hash[ACNH_MC_SKIP_HASH_SIZE] __attribute__((aligned(64)));
static PerfMcSkipEntry s_mode_a_actor_skip_hash[ACNH_MC_SKIP_HASH_SIZE] __attribute__((aligned(64)));
static bool           s_gate_model_sync_t2 = true;  // Safe Tier-2 off-cam invisible (main_vis==0 && shadow_vis==0) 6 Hz msync
static bool           s_cpu_governor       = true;  // Wave C adaptive CPU governor (rollback: cpu_governor=0 in acnh_mem.cfg)

// Wave W4.8 Opt 1: Single-word lock-free bitmask of all 15 ACNH_PF_* runtime predicates
// (updated atomically via perf_recompute_fast_flags() on every state transition).
volatile uint32_t g_acnh_perf_flags = 0u;

// Wave W4.8 Opt 2: Single-frame per-core pcloth decision cache bridging
// acnh_perf_will_skip_phive_cloth() -> acnh_perf_try_skip_phive_cloth_fast_cpu().
typedef struct PerfPclothDecCache {
    uint32_t cloth_va;
    uint32_t mc_va;
    uint32_t model_va;
    uint32_t mc_flags;
    uint32_t mtx_sig;
    uint32_t cur_frame;
    uint32_t scene_epoch;
    uint32_t flags_snap;
    uint32_t cam_seq_snap;
    uint32_t slot_idx;
    uint8_t  action;         // 0=run, 1=pause, 2=cad_skip, 3=reproj_q16/far, 4=reproj_stat, 5=reproj_npc, 6=reproj_p15
    uint8_t  need_fa00;
    uint8_t  bank_dt;        // 1 if pending_dt += dt (pause / cad_skip / p15 w/ banking)
    uint8_t  pause_flag;     // 1 if e->was_paused = true
    uint8_t  has_world_off;  // 1 if elem+27 & 0x10 requires parent_known
    uint8_t  has_bit17;      // 1 if cloth+0x48 & (1<<17) coupled parent scale check
    uint8_t  valid;
    uint8_t  _pad;
} PerfPclothDecCache;
static PerfPclothDecCache s_pcloth_dec_cache[ACNH_PERF_CORES];

static __attribute__((noinline)) void perf_recompute_fast_flags(void);

static inline uint32_t perf_cpu_gov_level(void) {
    if (!__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) return 0u;
    return __atomic_load_n(&s_st.cpu_gov_level, __ATOMIC_RELAXED);
}
static inline uint32_t perf_prop_gov_level(void) {
    if (!__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) return 0u;
    return __atomic_load_n(&s_st.prop_gov_level, __ATOMIC_RELAXED);
}
static volatile uint8_t s_in_phive_cloth_active[32];
static uint32_t       s_cam_seq    = 0u; // Seqlock for live 3D camera snapshot (odd = write in progress)
static uint32_t       s_center_seq = 0u; // Seqlock for live WorldAoMap center snapshot
static uint32_t       s_sun_seq    = 0u; // Seqlock for live directional sun-ray vector (single-writer Core 1)
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
static volatile uint32_t s_cam_non_c1_writer    = 0u;
static volatile uint32_t s_center_non_c1_writer = 0u;
static volatile uint32_t s_sun_non_c1_writer    = 0u;
#endif

#ifndef ACNH_PERF_HOOKS_STANDALONE
static inline uint32_t perf_core_idx(void) {
    uint32_t core = (uint32_t)wiiu_current_core();
    return (core < ACNH_PERF_CORES) ? core : (core % ACNH_PERF_CORES);
}
static inline void perf_bucket_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
static inline void perf_bucket_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }
#else
static _Thread_local uint32_t s_test_core_id = 0u;
void acnh_perf_test_set_core_id(uint32_t cid) {
    s_test_core_id = cid % ACNH_PERF_CORES;
}
static inline uint32_t perf_core_idx(void) {
    return s_test_core_id;
}
static volatile uint32_t s_standalone_locks[64];
static inline void perf_bucket_lock(uint32_t bucket) {
    volatile uint32_t *lk = &s_standalone_locks[bucket & 63u];
    while (__atomic_exchange_n(lk, 1u, __ATOMIC_ACQUIRE) != 0u) {
    }
}
static inline void perf_bucket_unlock(uint32_t bucket) {
    __atomic_store_n(&s_standalone_locks[bucket & 63u], 0u, __ATOMIC_RELEASE);
}
#endif

static __attribute__((noinline)) uint32_t perf_bump_epoch(uint32_t *ep) {
    uint32_t v = __atomic_add_fetch(ep, 1u, __ATOMIC_ACQ_REL);
    if (v == 0u) {
        v = __atomic_add_fetch(ep, 1u, __ATOMIC_ACQ_REL);
    }
    return v;
}

static inline uint32_t perf_cur_frame(void) {
    return __atomic_load_n(&s_st.cur_frame, __ATOMIC_RELAXED);
}

static __attribute__((noinline)) bool perf_read_live_camera_seqlock(PerfLiveCamSnap *out) {
    for (uint32_t tries = 0u; tries < 8u; tries++) {
        uint32_t seq0 = __atomic_load_n(&s_cam_seq, __ATOMIC_ACQUIRE);
        if ((seq0 & 1u) != 0u) {
            continue;
        }
        if (!__atomic_load_n(&s_st.has_live_cam, __ATOMIC_RELAXED)) {
            return false;
        }
        out->eye_x    = s_st.cam_eye_x;
        out->eye_y    = s_st.cam_eye_y;
        out->eye_z    = s_st.cam_eye_z;
        out->at_x     = s_st.cam_at_x;
        out->at_y     = s_st.cam_at_y;
        out->at_z     = s_st.cam_at_z;
        out->cam_dist = s_st.cam_dist;
        for (uint32_t i = 0u; i < 4u; i++) {
            out->r0[i] = s_st.cam_view_r0[i];
            out->r1[i] = s_st.cam_view_r1[i];
            out->r2[i] = s_st.cam_view_r2[i];
        }
        uint32_t cam_f    = s_st.cam_last_update_frame;
        out->move_dist    = (cam_f == perf_cur_frame()) ? s_st.cam_move_dist : 0.0f;
        out->cut_cooldown = __atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t seq1 = __atomic_load_n(&s_cam_seq, __ATOMIC_RELAXED);
        if (seq0 == seq1) {
            return true;
        }
    }
    return false;
}

static inline bool perf_read_live_camera(PerfLiveCamSnap *out) {
    if (__builtin_expect(!__atomic_load_n(&s_st.has_live_cam, __ATOMIC_RELAXED), 0)) {
        return false;
    }
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    if (__builtin_expect(wiiu_current_core() == 1 &&
                         __atomic_load_n(&s_cam_non_c1_writer, __ATOMIC_RELAXED) == 0u, 1)) {
        out->eye_x    = s_st.cam_eye_x;
        out->eye_y    = s_st.cam_eye_y;
        out->eye_z    = s_st.cam_eye_z;
        out->at_x     = s_st.cam_at_x;
        out->at_y     = s_st.cam_at_y;
        out->at_z     = s_st.cam_at_z;
        out->cam_dist = s_st.cam_dist;
        for (uint32_t i = 0u; i < 4u; i++) {
            out->r0[i] = s_st.cam_view_r0[i];
            out->r1[i] = s_st.cam_view_r1[i];
            out->r2[i] = s_st.cam_view_r2[i];
        }
        out->move_dist    = (s_st.cam_last_update_frame == perf_cur_frame()) ? s_st.cam_move_dist : 0.0f;
        out->cut_cooldown = __atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED);
        return true;
    }
#endif
    return perf_read_live_camera_seqlock(out);
}

static inline bool perf_cam_cut_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_CAM_CUT_CD) != 0u;
}

static inline bool perf_interior_pressure(float min_pres) {
    return s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold &&
           s_st.pressure >= min_pres;
}

// Wave L5 + Wave Q10-1C: Reject single-frame alternating shadow-skip draw dips from turning
// Phase-2 gates OFF, AND while latched on outdoor Island (prop_dense_latched || dense_draws_latched),
// floor effective draws at ACNH_PHASE2_MIN_DRAWS (300u) so post-cull Zoomed Island (287-290 draws)
// never self-disarms snd, wav, put, pal, pan, or spawner! Both latches clear immediately on scene
// transitions (acnh_perf_notify_scene_change) or <240 draws / <200x15f, keeping interiors/Airport/CharaMake 100% untouched.
static inline uint32_t perf_effective_draws(void) {
    uint32_t ema  = (s_st.draws_ema > 0.0f) ? (uint32_t)s_st.draws_ema : 0u;
    uint32_t base = (s_st.low_p2_draws_streak >= 15u)
                        ? s_st.last_frame_draws
                        : ((s_st.last_frame_draws > ema) ? s_st.last_frame_draws : ema);
    if (__atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) ||
        __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED)) {
        if (ema > base) base = ema;
        if (base < ACNH_PHASE2_MIN_DRAWS) base = ACNH_PHASE2_MIN_DRAWS;
    }
    return base;
}

static inline uint32_t perf_cpu_slot(const Cpu *c) {
    uintptr_t p = (uintptr_t)c;
    return (uint32_t)((p >> 10) ^ (p >> 15)) & 31u;
}

// Wave T A1: Perf-hook caches & scene-lifetime singleton trackers key on rt_scene_destroy_epoch()
// (bumps ONLY on scene/stage/>=2MiB heap tears, NOT every 2-3s transient actor/UI ExpHeap destroy!).
// Pointer-dereferencing UAF guards (ssao_saved_heap_epoch, s_phive_cloth_mc_hint_ep, s_last_msync_t1_static_ep)
// remain strictly on rt_heap_destroy_epoch().
static inline uint32_t perf_scene_destroy_epoch(void) {
    return __atomic_load_n(&g_scene_destroy_epoch, __ATOMIC_RELAXED);
}

static inline uint32_t perf_heap_destroy_epoch_relaxed(void) {
    return __atomic_load_n(&g_heap_destroy_epoch, __ATOMIC_RELAXED);
}

static inline uint32_t perf_combined_scene_epoch(void) {
    uint32_t se = __atomic_load_n(&s_st.scene_epoch, __ATOMIC_RELAXED);
    uint32_t he = perf_scene_destroy_epoch();
    uint32_t e  = (se & 0xffffu) | ((he & 0xffffu) << 16);
    return (e == 0u) ? 1u : e;
}

static inline uint32_t perf_combined_cut_epoch(void) {
    uint32_t ce = __atomic_load_n(&s_st.cam_cut_epoch, __ATOMIC_RELAXED);
    uint32_t he = perf_scene_destroy_epoch();
    uint32_t e  = (ce & 0xffffu) | ((he & 0xffffu) << 16);
    return (e == 0u) ? 1u : e;
}

static inline bool perf_va_ok(uint64_t va, uint64_t len) {
#if !defined(ACNH_PERF_HOOKS_STANDALONE) && defined(ACNH_RT_HAS_GUEST_VA_OK)
    if (__builtin_expect(len > 0xffffffffull, 0)) return false;
    return guest_va_ok(va, (uint32_t)len) != 0;
#elif !defined(ACNH_PERF_HOOKS_STANDALONE)
    uint64_t hi = (g_guest_arena_size > 0u)
                      ? ((uint64_t)GUEST_LO + (uint64_t)g_guest_arena_size)
                      : (uint64_t)PERF_VA_HI;
    if (hi > (uint64_t)PERF_VA_HI) hi = (uint64_t)PERF_VA_HI;
    return va >= PERF_VA_LO && len <= hi && va <= hi - len;
#else
    return va >= PERF_VA_LO && len <= PERF_VA_HI && va <= PERF_VA_HI - len;
#endif
}

// Wave W.4 Tent Light Fix 2B: Lock-free double-buffered 64-entry table of active
// ModelBindLight owner gsys::Model* VAs (updated once/frame in hle_game_0173fae0 on Core 1;
// read lock-free on Core 0/1/2 with ZERO locks and ZERO lwarx/stwcx.).
#define ACNH_PERF_MBL_MAX 64u
typedef struct PerfBindLightBuf {
    uint32_t count;
    uint32_t mdls[ACNH_PERF_MBL_MAX];
} PerfBindLightBuf;

static PerfBindLightBuf  s_mbl_bufs[2];
static volatile uint32_t s_mbl_active_idx = 0u;

void acnh_perf_set_bind_light_models(const uint32_t *mdls, uint32_t count) {
    uint32_t cur  = __atomic_load_n(&s_mbl_active_idx, __ATOMIC_RELAXED) & 1u;
    uint32_t next = cur ^ 1u;
    PerfBindLightBuf *dst = &s_mbl_bufs[next];
    uint32_t n = 0u;
    if (mdls != NULL && count != 0u) {
        uint32_t lim = (count > ACNH_PERF_MBL_MAX) ? ACNH_PERF_MBL_MAX : count;
        for (uint32_t i = 0u; i < lim; i++) {
            uint32_t v = mdls[i];
            if (v != 0u) {
                dst->mdls[n++] = v;
            }
        }
    }
    dst->count = n;
    __atomic_store_n(&s_mbl_active_idx, next, __ATOMIC_RELEASE);
}

ACNH_HOT bool acnh_perf_model_has_bind_light(uint32_t mdl_va) {
    if (__builtin_expect(mdl_va == 0u, 0)) return false;
    uint32_t idx = __atomic_load_n(&s_mbl_active_idx, __ATOMIC_ACQUIRE) & 1u;
    const PerfBindLightBuf *buf = &s_mbl_bufs[idx];
    uint32_t n = buf->count;
    if (__builtin_expect(n == 0u, 1)) return false;
    if (n > ACNH_PERF_MBL_MAX) n = ACNH_PERF_MBL_MAX;
    for (uint32_t i = 0u; i < n; i++) {
        if (buf->mdls[i] == mdl_va) return true;
    }
    return false;
}

// EventFlowMgr singleton cutscene check (*GOT[0x042d3d98] + 0x1da0 != 0 while cutscene/EventFlow active).
static inline uint64_t perf_active_eventflow_raw(const uint8_t *mem) {
    if (!mem || !perf_va_ok(ACNH_PERF_EVENTFLOW_GOT_VA, 8ull)) return 0ull;
    uint64_t efm_slot = le_ld64(mem + (uint32_t)ACNH_PERF_EVENTFLOW_GOT_VA);
    if (!perf_va_ok(efm_slot, 8ull)) return 0ull;
    uint64_t efm = le_ld64(mem + (uint32_t)efm_slot);
    if (!perf_va_ok(efm, 0x1da8ull)) return 0ull;
    return le_ld64(mem + (uint32_t)efm + 0x1da0u);
}

// Wave W2 Layer 2: 64-byte bounded deny-list scan on EventFlow name string [active_ev + 0x2df8].
// Conservatively returns true (wide cutscene) on empty, unreadable, non-ASCII, or any wide-camera
// cutscene/demo/ceremony/construction/interior/photo EventFlow name.
static bool perf_ev_name_is_wide(const char *raw) {
    if (raw == NULL) return true;
    char buf[65];
    size_t len = 0u;
    for (; len < 64u; len++) {
        unsigned char ch = (unsigned char)raw[len];
        if (ch == 0u) break;
        if (ch < 0x20u || ch > 0x7eu) return true;
        buf[len] = (char)ch;
    }
    if (len == 0u) return true;
    buf[len] = '\0';
    static const char *const k_wide_deny[] = {
        "Demo_", "Prologue", "System_Title", "System_Boot", "System_GrowUp",
        "Campfire", "Ceremony", "Concert", "Live", "Tkk",
        "StaffRoll", "Ending", "Tourney", "Fireworks", "Countdown",
        "Housing", "Tent", "Bridge", "Slope", "MoveHouse",
        "Relocate", "LandMake", "IslandDesigner", "Museum", "Airport",
        "Dream", "Photo", "Camera"
    };
    for (size_t i = 0u; i < (sizeof k_wide_deny / sizeof k_wide_deny[0]); i++) {
        if (strstr(buf, k_wide_deny[i]) != NULL) {
            return true;
        }
    }
    return false;
}

// Wave W5.6: Classify SNPC_ outdoor dialogues (SNPC_rct, SNPC_rco*) and stationary overhead outdoor UI
// flows (MailBox, RecycleBox, Workbench, Closet, Mirror, Smapho, ItemMenu) once per EventFlow change
// so Layer-3 camera bounds accommodate elevated overhead cameras (cd<=165, edy<=125) while wide-deny
// substrings in k_wide_deny (e.g. SNPC_Tkk_Talk, Demo_, Tent, Airport) remain strictly blocked!
static bool perf_ev_name_is_overhead_ui(const char *raw) {
    if (raw == NULL) return false;
    char buf[65];
    size_t len = 0u;
    for (; len < 64u; len++) {
        unsigned char ch = (unsigned char)raw[len];
        if (ch == 0u) break;
        if (ch < 0x20u || ch > 0x7eu) return false;
        buf[len] = (char)ch;
    }
    if (len == 0u) return false;
    buf[len] = '\0';
    static const char *const k_overhead_ui[] = {
        "SNPC_",
        "Ftr_MailBox", "Ftr_RecycleBox", "Ftr_Workbench",
        "Ftr_Closet", "Ftr_Mirror",
        "System_Smapho", "System_ItemMenu"
    };
    for (size_t i = 0u; i < (sizeof k_overhead_ui / sizeof k_overhead_ui[0]); i++) {
        if (strstr(buf, k_overhead_ui[i]) != NULL) {
            return true;
        }
    }
    return false;
}

static inline uint32_t perf_ev_name_fnv1a(const char *raw) {
    uint32_t h = 2166136261u;
    for (size_t i = 0u; i < 64u; i++) {
        unsigned char ch = (unsigned char)raw[i];
        if (ch == 0u) break;
        h ^= (uint32_t)ch;
        h *= 16777619u;
    }
    return h;
}

static __attribute__((noinline)) void perf_ev_cache_publish(uint32_t ev32, uint32_t name32,
                                                            uint32_t name_hash, uint32_t wide,
                                                            uint32_t overhead_ui) {
    perf_bucket_lock(60u);
    uint32_t seq = __atomic_load_n(&s_st.ev_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&s_st.ev_active_ptr_cached,    ev32,        __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_name_ptr_cached,      name32,      __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_name_hash_cached,     name_hash,   __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_wide_cutscene_cached, wide,        __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_overhead_ui_cached,   overhead_ui, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_seq, seq + 2u, __ATOMIC_RELEASE);
    perf_bucket_unlock(60u);
}

static __attribute__((noinline)) bool perf_ev_cache_snapshot(uint32_t *out_ev, uint32_t *out_name,
                                                             uint32_t *out_hash, uint32_t *out_wide,
                                                             uint32_t *out_overhead_ui) {
    for (uint32_t tries = 0u; tries < 8u; tries++) {
        uint32_t seq0 = __atomic_load_n(&s_st.ev_seq, __ATOMIC_ACQUIRE);
        if ((seq0 & 1u) != 0u) {
            continue;
        }
        uint32_t c_ev       = __atomic_load_n(&s_st.ev_active_ptr_cached,    __ATOMIC_RELAXED);
        uint32_t c_name     = __atomic_load_n(&s_st.ev_name_ptr_cached,      __ATOMIC_RELAXED);
        uint32_t c_hash     = __atomic_load_n(&s_st.ev_name_hash_cached,     __ATOMIC_RELAXED);
        uint32_t c_wide     = __atomic_load_n(&s_st.ev_wide_cutscene_cached, __ATOMIC_RELAXED);
        uint32_t c_overhead = __atomic_load_n(&s_st.ev_overhead_ui_cached,   __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t seq1 = __atomic_load_n(&s_st.ev_seq, __ATOMIC_RELAXED);
        if (seq0 == seq1) {
            if (out_ev)          *out_ev          = c_ev;
            if (out_name)        *out_name        = c_name;
            if (out_hash)        *out_hash        = c_hash;
            if (out_wide)        *out_wide        = c_wide;
            if (out_overhead_ui) *out_overhead_ui = c_overhead;
            return true;
        }
    }
    return false;
}

static __attribute__((noinline)) bool perf_sync_eventflow_slow(const uint8_t *mem,
                                                               uint64_t active_ev,
                                                               uint32_t cf) {
    bool ev = (active_ev != 0ull);
    uint32_t v = ev ? 1u : 0u;
    bool changed = (__atomic_load_n(&s_st.in_event_cutscene_cached, __ATOMIC_RELAXED) != v);
    if (changed) {
        __atomic_store_n(&s_st.in_event_cutscene_cached, v, __ATOMIC_RELAXED);
    }
    if (!ev || !perf_va_ok(active_ev, 0x2ec0ull)) {
        uint32_t c_ev = 0u, c_name = 0u, c_hash = 0u, c_wide = 0u, c_over = 1u;
        if (!perf_ev_cache_snapshot(&c_ev, &c_name, &c_hash, &c_wide, &c_over) ||
            c_ev != 0u || c_name != 0u || c_hash != 0u || c_wide != 1u || c_over != 0u) {
            perf_ev_cache_publish(0u, 0u, 0u, 1u, 0u);
            changed = true;
        }
    } else {
        uint32_t ev32      = (uint32_t)active_ev;
        uint64_t name_va   = le_ld64(mem + ev32 + 0x2df8u);
        uint32_t name32    = perf_va_ok(name_va, 64ull) ? (uint32_t)name_va : 0u;
        uint32_t name_hash = (name32 != 0u) ? perf_ev_name_fnv1a((const char *)(mem + name32)) : 0u;
        uint32_t c_ev = 0u, c_name = 0u, c_hash = 0u, c_wide = 1u, c_over = 0u;
        if (!perf_ev_cache_snapshot(&c_ev, &c_name, &c_hash, &c_wide, &c_over) ||
            c_ev != ev32 || c_name != name32 || c_hash != name_hash) {
            uint32_t wide = (name32 == 0u)
                            ? 1u
                            : (perf_ev_name_is_wide((const char *)(mem + name32)) ? 1u : 0u);
            uint32_t over = (wide == 0u && name32 != 0u &&
                             perf_ev_name_is_overhead_ui((const char *)(mem + name32))) ? 1u : 0u;
            perf_ev_cache_publish(ev32, name32, name_hash, wide, over);
            if (c_ev != ev32 || c_wide != wide || c_over != over) {
                changed = true;
            }
        }
    }
    __atomic_store_n(&s_st.ev_last_sync_frame, cf, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_last_sync_valid, 1u, __ATOMIC_RELAXED);
    if (changed) {
        perf_recompute_fast_flags();
    }
    return ev;
}

static inline bool perf_sync_eventflow_from_mem(const uint8_t *mem) {
    uint32_t cf        = perf_cur_frame();
    uint64_t active_ev = perf_active_eventflow_raw(mem);
    uint32_t ev32      = (uint32_t)active_ev;
    uint32_t c_in      = __atomic_load_n(&s_st.in_event_cutscene_cached, __ATOMIC_RELAXED);
    uint32_t c_ev      = __atomic_load_n(&s_st.ev_active_ptr_cached,    __ATOMIC_RELAXED);
    if (__builtin_expect((active_ev != 0ull) == (c_in != 0u) &&
                         __atomic_load_n(&s_st.ev_last_sync_valid, __ATOMIC_RELAXED) != 0u &&
                         __atomic_load_n(&s_st.ev_last_sync_frame, __ATOMIC_RELAXED) == cf &&
                         (active_ev == 0ull || c_ev == ev32), 1)) {
        return c_in != 0u;
    }
    return perf_sync_eventflow_slow(mem, active_ev, cf);
}

static inline bool perf_in_event_cutscene(const uint8_t *mem) {
    return perf_sync_eventflow_from_mem(mem);
}

#ifdef ACNH_PERF_HOOKS_STANDALONE
void acnh_perf_test_sync_eventflow(const uint8_t *mem) {
    (void)perf_sync_eventflow_slow(mem, perf_active_eventflow_raw(mem), perf_cur_frame());
}
#endif

static inline bool perf_msync_as_ctrl_idle(const uint8_t *m, uint32_t outer32);

static inline bool perf_is_player_or_parts_actor(const uint8_t *m, uint64_t act) {
    if (act == 0ull || !perf_va_ok(act, 0x160ull)) return false;
    uint32_t a32 = (uint32_t)act;
    uint32_t pid = le_ld32(m + a32 + 0x15cu);
    uint64_t vt  = le_ld64(m + a32);
    return (pid == 1u || vt == 0x040e3578ull ||
            (pid >= 101u && pid <= 125u) ||
            vt == 0x040e6488ull || vt == 0x040e6920ull);
}

static inline bool perf_is_npc_or_parts_actor(const uint8_t *m, uint64_t act) {
    if (act == 0ull || !perf_va_ok(act, 0x160ull)) return false;
    uint32_t a32 = (uint32_t)act;
    uint32_t pid = le_ld32(m + a32 + 0x15cu);
    uint64_t vt  = le_ld64(m + a32);
    return (vt == 0x040d58a0ull || vt == 0x040dd428ull ||
            pid == 5u || pid == 6u || pid == 25u ||
            (pid >= 126u && pid <= 130u));
}

static inline bool perf_is_strict_off_cam(const PerfLiveCamSnap *cam, float ax, float ay, float az) {
    float vx = cam->r0[0] * ax + cam->r0[1] * ay + cam->r0[2] * az + cam->r0[3];
    float nz = -(cam->r2[0] * ax + cam->r2[1] * ay + cam->r2[2] * az + cam->r2[3]);
    if (!isfinite(vx) || !isfinite(nz)) return false;
    float nz_pos = (nz > 0.0f) ? nz : 0.0f;
    return (nz < -12.0f) || (fabsf(vx) > 0.85f * nz_pos + 16.0f);
}

static inline uint32_t perf_mc_skip_tag(uint32_t cur_frame) {
    uint32_t ep  = perf_combined_scene_epoch();
    uint32_t ep8 = (ep ^ (ep >> 16)) & 0xffu;
    uint32_t tag = (cur_frame & 0x00ffffffu) | (ep8 << 24);
    return (tag == 0u) ? 1u : tag;
}

static __attribute__((noinline)) void perf_record_mode_a_actor_skipped(uint32_t actor32, uint32_t cur_frame) {
    if (actor32 == 0u) return;
    uint32_t tag  = perf_mc_skip_tag(cur_frame);
    uint32_t slot = ((actor32 >> 6) ^ (actor32 >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    PerfMcSkipEntry *e = &s_mode_a_actor_skip_hash[slot];
    uint32_t t0 = __atomic_load_n(&e->tag, __ATOMIC_RELAXED);
    uint32_t v0 = __atomic_load_n(&e->mc_va, __ATOMIC_RELAXED);
    if (t0 == tag && v0 == actor32) return;
    if (t0 == tag && v0 != actor32) {
        PerfMcSkipEntry *e1 = &s_mode_a_actor_skip_hash[(slot + 1u) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        uint32_t t1 = __atomic_load_n(&e1->tag, __ATOMIC_RELAXED);
        uint32_t v1 = __atomic_load_n(&e1->mc_va, __ATOMIC_RELAXED);
        if (t1 == tag && v1 == actor32) return;
        if (t1 != tag) e = e1;
    }
    __atomic_store_n(&e->tag,   0u,      __ATOMIC_RELEASE);
    __atomic_store_n(&e->mc_va, actor32, __ATOMIC_RELEASE);
    __atomic_store_n(&e->tag,   tag,     __ATOMIC_RELEASE);
}

static __attribute__((noinline)) void perf_clear_mode_a_actor_skipped(uint32_t actor32, uint32_t cur_frame) {
    if (actor32 == 0u) return;
    uint32_t tag  = perf_mc_skip_tag(cur_frame);
    uint32_t slot = ((actor32 >> 6) ^ (actor32 >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    for (uint32_t p = 0u; p < 2u; p++) {
        PerfMcSkipEntry *e = &s_mode_a_actor_skip_hash[(slot + p) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        if (__atomic_load_n(&e->tag, __ATOMIC_RELAXED) == tag &&
            __atomic_load_n(&e->mc_va, __ATOMIC_RELAXED) == actor32) {
            __atomic_store_n(&e->tag, 0u, __ATOMIC_RELEASE);
        }
    }
}

// Wave Q5 Arch A Rank 2: Lock-free query for t35_human_p23.c, t37_xlink_p3.c & lockstep NpcPartsTops.
ACNH_HOT bool acnh_perf_villager_mode_a_skipped(uint64_t actor_va) {
    uint32_t actor32 = (uint32_t)actor_va;
    if (actor32 == 0u || !__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    uint32_t tag  = perf_mc_skip_tag(perf_cur_frame());
    uint32_t slot = ((actor32 >> 6) ^ (actor32 >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    for (uint32_t p = 0u; p < 2u; p++) {
        const PerfMcSkipEntry *e = &s_mode_a_actor_skip_hash[(slot + p) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        uint32_t t1 = __atomic_load_n(&e->tag, __ATOMIC_ACQUIRE);
        if (t1 != tag) continue;
        uint32_t v  = __atomic_load_n(&e->mc_va, __ATOMIC_ACQUIRE);
        uint32_t t2 = __atomic_load_n(&e->tag, __ATOMIC_ACQUIRE);
        if (t1 == t2 && v == actor32) return true;
    }
    return false;
}

// Wave Q2: Publish directional sun light-ray direction (unit world vector from sun -> ground)
// from cascade-0 V_light row 2 ([casc0 + 0x170..0x178], right-handed LookAt Z-axis pointing
// TOWARD sun -> negated = shadow-cast travel direction). Single-writer Core-1 seqlock (zero lwarx!).
static __attribute__((noinline)) void perf_publish_sun_dir_from_casc0(const uint8_t *mem, uint64_t casc0_va) {
    if (!mem || !perf_va_ok(casc0_va, 0x180ull)) {
        return;
    }
    uint32_t c0 = (uint32_t)casc0_va;
    float rx = le_ldf32(mem + c0 + 0x170u);
    float ry = le_ldf32(mem + c0 + 0x174u);
    float rz = le_ldf32(mem + c0 + 0x178u);
    if (!isfinite(rx) || !isfinite(ry) || !isfinite(rz)) {
        return;
    }
    float len2 = (rx * rx + ry * ry) + rz * rz;
    if (!isfinite(len2) || len2 < 0.25f || len2 > 4.0f) {
        return;
    }
    float inv_len = -1.0f / perf_sqrtf(len2);
    float lx = rx * inv_len;
    float ly = ry * inv_len;
    float lz = rz * inv_len;
    if (!isfinite(lx) || !isfinite(ly) || !isfinite(lz)) {
        return;
    }
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    if (__builtin_expect(wiiu_current_core() != 1, 0)) {
        __atomic_store_n(&s_sun_non_c1_writer, 1u, __ATOMIC_RELAXED);
    }
#endif
    uint32_t seq = __atomic_load_n(&s_sun_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s_sun_seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    s_st.sun_ray_x = lx;
    s_st.sun_ray_y = ly;
    s_st.sun_ray_z = lz;
    __atomic_store_n(&s_sun_seq, seq + 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_st.has_sun_dir, true, __ATOMIC_RELAXED);
}

static inline void perf_publish_sun_dir_from_ds(const uint8_t *mem, uint64_t ds_obj) {
    if (!mem || !perf_va_ok(ds_obj, 0x380ull)) {
        return;
    }
    uint64_t casc_ptr = le_ld64(mem + (uint32_t)ds_obj + 0x378u);
    perf_publish_sun_dir_from_casc0(mem, casc_ptr);
}

static __attribute__((noinline)) bool perf_read_sun_dir_seqlock(float *out_lx, float *out_ly, float *out_lz) {
    for (uint32_t tries = 0u; tries < 4u; tries++) {
        uint32_t seq0 = __atomic_load_n(&s_sun_seq, __ATOMIC_ACQUIRE);
        if ((seq0 & 1u) != 0u) {
            continue;
        }
        if (!__atomic_load_n(&s_st.has_sun_dir, __ATOMIC_RELAXED)) {
            return false;
        }
        float lx = s_st.sun_ray_x;
        float ly = s_st.sun_ray_y;
        float lz = s_st.sun_ray_z;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t seq1 = __atomic_load_n(&s_sun_seq, __ATOMIC_RELAXED);
        if (seq0 == seq1) {
            *out_lx = lx;
            *out_ly = ly;
            *out_lz = lz;
            return true;
        }
    }
    return false;
}

static inline bool perf_read_sun_dir(float *out_lx, float *out_ly, float *out_lz) {
    if (__builtin_expect(!__atomic_load_n(&s_st.has_sun_dir, __ATOMIC_RELAXED), 0)) {
        return false;
    }
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    if (__builtin_expect(wiiu_current_core() == 1 &&
                         __atomic_load_n(&s_sun_non_c1_writer, __ATOMIC_RELAXED) == 0u, 1)) {
        *out_lx = s_st.sun_ray_x;
        *out_ly = s_st.sun_ray_y;
        *out_lz = s_st.sun_ray_z;
        return true;
    }
#endif
    return perf_read_sun_dir_seqlock(out_lx, out_ly, out_lz);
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

static inline float f32_from_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static void perf_set_defaults(AcnhPerfConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->enabled                     = true;
    cfg->gate_depth_shadow           = false; // Every-frame 512x512 D16 MEM1 shadows: zero matrix/WorldCurve desync
    cfg->gate_depth_shadow_calc      = false;
    cfg->gate_depth_shadow_cb        = false; // Prefer atomic 0x02aa1200 over delegate-only 0x02b23970
    cfg->gate_envmap                 = true;
    cfg->gate_reflection             = false; // OFF by default: reflection_color is DynTex-aliased!
    cfg->gate_havok_cloth            = false; // W24: OFF — native C HLE runs leaf cloth exact; Phive manager owns conserved-dt cadence
    cfg->gate_worldao                = true;  // Lockstep gate on WorldAoMap::setCenter + drawImpl (0x017a0d00/0x0179fb50)
    cfg->enable_realtime_catchup     = false; // OFF: calc-without-draw causes CPU spiral and DynTex list issues in cCharaMake
    cfg->enable_small_prop_cull      = true;  // 10u/tile calibrated dense-Island small-prop cull (0.01<spr<=3.8/5.5; PlayerBody 5.827, FldUnit 7.071, trees/buildings/villagers >=8.0 excluded)

    // Phase 2 defaults
    cfg->gate_env_palette            = true;
    cfg->gate_sky_atmo               = true;  // Exact-bit / 1e-4 unchanged input cache (max 2 consecutive skips, instant refresh on change or cam cut)
    cfg->gate_spawners               = true;
    cfg->gate_weather_clear          = true;
    cfg->gate_water_wave             = false; // Holding the mesh slot freezes visible wave motion.
    cfg->gate_putitem_priority       = true;
    cfg->gate_proc_grass             = false; // W22: OFF — 0x0166b970 is FieldUnitModelMgr::calc (flips per-instance UBO parity, resets instance cursor, writes tree-wave/wind UBO params); skipping it caused field-wide flicker + black trees
    cfg->gate_field_outside          = true;
    cfg->gate_weather_bb             = true;  // Strictly lockstepped with WeatherMgr::calcWind (wthr): skips ONLY on frames where wthr skipped (100% bit-identical!)

    // Wave 17 defaults
    cfg->gate_model_cull             = true;  // W25/P2: ON — exact stationary already-visible + dual-frustum culled fast-return
    cfg->gate_skydome                = false; // OFF by default: 0x017371c0 (CloudDrawer::calc w1==0) updates ParkVR_m & enqueues it into ModelScene (0x02ab8440+0x02ab8640) every frame; skipping 4/5 frames makes sky clouds vanish 4/5 frames (6 Hz strobe) while ground cloud shadows stay unaffected! Opt-in via gate_skydome=1.
    cfg->gate_sky_env_ctrl           = true;  // 15 Hz (cadence 2) on dense Island (draws>=800 && pres>=0.45) w/ instant clock-minute / WorldAO / cam-cut refresh
    cfg->gate_sound_atten            = false; // Wave T Fix #1: OFF by default — 0x020410c0 (MultiPosSound::addPosition) runs inside SeaEnvSound::calc Reset(FLT_MAX)->Accum->Finalize; skipping slams surf distance to FLT_MAX (vol 0) and parity-locks 50% of accumulators! Opt-in via gate_sound_atten=1.

    // Wave 18 defaults
    cfg->gate_comp_vtable            = true;  // W25: ON — strictly non-visual components ONLY (XLink, Clock, LocalWind; Body/FtrActionRoot/Field/ModelBindLight removed)
    cfg->gate_panorama_env           = true;  // Wave L5: ON — exact srcA/srcB/dst + tight |t - last_t| < 1e-4f tolerance (0 visual diff!)

    // Wave 20/A + Wave Q16 B#10 defaults
    cfg->gate_sound_update           = true;  // Wave Q16 B#10: Built-in 15 Hz SoundUpdate skip flag [SoundMgr+0x1a96d8] STRICTLY on dense outdoor Island gov>=3 !ev !cam_cut (rollback: gate_sound_update=0)
    cfg->gate_model_sync             = true;  // Exact static dirty-check Tier 1 + safe off-cam invisible (>=18u) Tier 2 on 0x01044d00
    cfg->gate_phive_cloth            = true;  // Safe conserved-dt checkerboard: <=16u on-screen 30 Hz; >16u on-screen 15 Hz; off-cam <=55u 10 Hz; >55u off-cam 6 Hz!

    // Wave 21 / Wave Q6 / Wave R2 C1 defaults
    cfg->gate_ssao                   = true;  // Clean SSAO pass cut (0x02b26ad0/ca0 -> fallback slot 15 WHITE, w/ W24 hysteresis)
    cfg->gate_planar_refl            = perf_is_real_wiiu_policy(); // Wave R2 C1 + Wave W5.6: ON by default on Real Wii U (or real_wiiu_policy=1) strictly at latched dense outdoor Island gov>=3 (rollback: gate_planar_refl=0); Cemu/host stays OFF unless configured!

    // Wave B2 defaults (all rollback-controllable via /vol/external01/acnh_mem.cfg)
    cfg->enable_shadow_small_cull    = true;  // L1: 30 Hz zero-twitch projected-texel small-caster culling
    cfg->enable_shadow_zoff_comp     = false; // OFF by default: skipping DepthShadow frames blanks scene shadows (1-ON/2-OFF strobe); opt-in via shadow_zoff_comp=1
    cfg->enable_shadow_static_cache  = false; // OFF by default: skipping static DepthShadow frames blanks scene shadows; opt-in via shadow_static_cache=1
    cfg->enable_phase_stagger        = true;  // L4: Strict 1-face/f EnvMap + frame%3 EnvMap/WorldAoMap/C1 stagger
    cfg->enable_zprepass_skip        = true;  // Skip non-selectable ZPrePass (cfg+0x1100==0) on dense Island at gov>=2 (gate_zprepass=0 rollback)
    cfg->enable_shadow_offscreen_cull = true; // Wave P: Zero-flicker off-screen shadow-only caster cull (far behind/side/horizon; shadow_offscreen_cull=0 rollback)
    cfg->gate_dof                    = true;  // Wave Q5/Q10.5: Skip gameplay DoF (mode==0) on dense outdoor Island/Flyover (gate_dof=0 rollback)
    cfg->gate_bloom                  = true;  // Wave Q10.5: Clean native zero-bloom bypass on dense outdoor Island/Flyover (gate_bloom=0 rollback)
    cfg->gate_bloom_tail             = true;  // Wave Q5 C1: Trim Bloom 64x36 mip-2 tail to 128x72 w/ renormalized weights when Bloom runs (gate_bloom_tail=0 rollback)
    cfg->q16_rigid_cloth             = true;  // Wave Q16 A#2: 30 Hz rigid root-bone reproject (0 Havok solves) for PlayerParts & ALL NPCs on dense outdoor Island gov>=3 !ev !cam_cut (q16_rigid_cloth=0 rollback)
    cfg->q16_actor_trim              = true;  // Wave Q16: Dense outdoor Island gov>=3 actor trim gate (q16_actor_trim=0 rollback)
    cfg->gate_depth_shadow_off       = false; // Wave W5.6: OFF by default so crisp outdoor directional shadows stay 100% permanently ON across plaza free-roam & all EventFlows (opt-in via depth_shadow_off=1 / gate_depth_shadow_off=1)
    cfg->b1_midrange_decim           = true;  // Wave T B1: Guarded mid-range (>12u / offscreen >8u) non-player actor 15 Hz decimation on dense outdoor Island gov>=3 !ev !cam_cut (b1_midrange_decim=0 rollback)
    cfg->fg_npc_30hz                 = true;  // Wave T2: Native 30 Hz foreground NPC animations when close/few on-screen (<=6 visible <=55u or dialogue), keeping invisible cosmetics 15 Hz & off-screen 6-15 Hz (fg_npc_30hz=0 rollback)
    cfg->outdoor_ev_cull             = true;  // Wave W2: Distance-bounded close-up outdoor dialogue shadow/0x400/>35u actor culling (outdoor_ev_cull=0 rollback)
    cfg->mcull_path_c_promote        = true;  // Wave W2: Promote Path-C 0x400 models to Path-B O(1) cache when DepthShadow clean-off && WorldAO skipped (mcull_path_c_promote=0 rollback)
    cfg->mcull_horizon_cull          = true;  // Wave W2: Exact conservative WorldCurve horizon plane (0x0173ca00) test in mcull Path-B/C (mcull_horizon_cull=0 rollback)
    cfg->msync_far_trim              = true;  // Wave W2: Safe msync off-screen (>45u cad 24, near behind-cam cad 4) & >40u visible wind prop 6 Hz trim (msync_far_trim=0 rollback)

    // Phase 3 defaults (P1 Core-1 30 FPS Upgrade: strictly distance- & frustum-gated far/off-camera stagger!)
    cfg->enable_actor_phase_stagger  = true;  // <=35u on-screen, Player, NPC, EventFlow, Camera, unknown pos 100% 30 Hz; off-cam/far 15 Hz; >65u off-cam 7.5 Hz
    cfg->enable_foliage_stagger      = false; // Skips lose fixed-step UV/yaw time and can delay first height snap.
    cfg->enable_skel_stagger         = true;  // 100% 30 Hz on-screen (NEVER stagger visible rigs!); strictly off-camera rigs 15 Hz / 7.5 Hz / 3.75 Hz

    cfg->warmup_frames               = 10u;   // ~0.33s unthrottled settle on scene entry
    cfg->island_draw_threshold       = 400u;
    cfg->scene_3d_draw_threshold     = 55u;   // Loading/2D <= 41; Airport 3D 65..102; Island 500..1200

    cfg->cpu_pressure_lo_ms          = 25.0f; // Target EMA <= 26 ms for 30 FPS (33.3 ms budget)
    cfg->cpu_pressure_hi_ms          = 35.0f;

    cfg->shadow_cadence_normal       = 1u;
    cfg->shadow_cadence_static       = 1u;
    cfg->shadow_cut_threshold        = 2.5f;

    cfg->envmap_frame_interval       = 4u;    // 1 face every 4 frames
    cfg->envmap_heavy_interval       = 180u;  // Wave Q16 A#5: 1 face every 180 frames (6s) on dense Island (instant cam-cut/stage refresh intact)

    cfg->cloth_cadence_normal        = 2u;    // 15 Hz in Airport (pressure >= 0.35) & Island
    cfg->cloth_cadence_heavy         = 3u;    // 10 Hz on dense Island when CPU >= 35 ms

    cfg->worldao_cadence_moving      = 240u;  // Wave Q16 A#5: 1 refresh / 8s while moving + phase-locked away from DepthShadow (instant cam-cut/teleport refresh intact)
    cfg->worldao_cadence_static      = 480u;  // Wave Q16 A#5: 1 refresh / 16s when camera/player static (dist < 0.05)
    cfg->worldao_cut_dist            = 40.0f; // Wave Q16 A#5: Out of 100-unit half-range; force immediate refresh on cut/teleport

    cfg->catchup_min_interval_frames = 3u;
    cfg->catchup_min_dt_ms           = 34.5f;
    cfg->catchup_max_dt_ms           = 55.0f;

    cfg->prop_cull_max_radius        = 5.5f;  // 10u/tile calibrated cap: matches flowers/weeds/pebbles/sticks (3.0..5.5), excludes PlayerBody (5.827), FldUnit (7.071), trees/buildings/villagers (>=8.0)
    cfg->prop_cull_min_dist          = 95.0f; // Base Island guard (dense_island_latched tightens tiny <=3.8 to 54u+38u edge-trim / medium <=5.5 to 74u)
    cfg->prop_cull_max_ang           = 0.048f;
    cfg->prop_cull_far_tighten       = 0.30f; // Up to 30% far tighten strictly for small props (spr <= 5.5)
    cfg->shadow_prop_max_radius      = 5.5f;  // Calibrated small-prop shadow cap (<=5.5f; behind-cam strictly <=3.0f at nz<-28); trees/buildings/villagers (>=8.0) 100% untouched!
    cfg->shadow_prop_min_dist        = 80.0f; // Base Island guard (dense_island_latched tightens to 28u tiny / 44u medium, latched zero flicker)
}

uint32_t acnh_c1_active_snapshot(uint32_t *out_frames);

static inline bool perf_scene_reset_is_pending(void) {
    return __atomic_load_n(&s_st.scene_reset_req, __ATOMIC_ACQUIRE) !=
           __atomic_load_n(&s_st.scene_reset_ack, __ATOMIC_ACQUIRE);
}

static inline bool perf_worldao_in_warmup_inline(void) {
    uint32_t wrem = __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED);
    if (wrem == 0u) return false;
    uint32_t wf = s_cfg.warmup_frames;
    uint32_t thresh = (wf > 2u) ? (wf - 2u) : 0u;
    return wrem > thresh;
}

// Wave W4.8 Opt 1: Pack all 15 ACNH_PF_* runtime predicates into single-word g_acnh_perf_flags
// with ONE __ATOMIC_RELEASE store (serialized by leaf bucket lock 59 so concurrent Core-0 / Core-1
// updates never lose bits and hot readers need only 1 lwz + 0 isync + 0 lwsync + 0 sqrtf!).
static __attribute__((noinline)) void perf_recompute_fast_flags(void) {
    perf_bucket_lock(59u);
    uint32_t f = 0u;
    if (__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) {
        bool en          = s_cfg.enabled;
        bool warm0       = (__atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED) == 0u);
        bool has_cam     = __atomic_load_n(&s_st.has_live_cam, __ATOMIC_RELAXED);
        uint32_t cam_cd  = __atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED);
        bool cam_cut     = has_cam && (cam_cd > 0u);
        bool in_ev       = (__atomic_load_n(&s_st.in_event_cutscene_cached, __ATOMIC_RELAXED) != 0u);
        bool dense_draws = __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
        bool dense_isl   = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
        bool prop_dense  = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
        bool base_isl    = __atomic_load_n(&s_st.base_island_latched, __ATOMIC_RELAXED);
        bool gov_en      = __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED);
        uint32_t gov     = gov_en ? __atomic_load_n(&s_st.cpu_gov_level, __ATOMIC_RELAXED) : 0u;

        bool dense_act   = en && warm0 && (dense_draws || dense_isl);
        bool indoor_pres = en && warm0 && !dense_draws &&
                           __atomic_load_n(&s_st.indoor_pressure_latched, __ATOMIC_RELAXED);
        bool opaque_2d   = en && warm0 &&
                           __atomic_load_n(&s_st.opaque_2d_overlay_latched, __ATOMIC_RELAXED);

        if (cam_cut)              f |= ACNH_PF_CAM_CUT_CD;
        if (in_ev)                f |= ACNH_PF_IN_EV;
        if (dense_act)            f |= ACNH_PF_DENSE_ISLAND;
        if (en && warm0 && prop_dense)  f |= ACNH_PF_PROP_DENSE;
        if (en && warm0 && dense_draws) f |= ACNH_PF_DENSE_DRAWS;
        if (indoor_pres)          f |= ACNH_PF_INDOOR_PRESSURE;
        if (opaque_2d)            f |= ACNH_PF_OPAQUE_2D_OVERLAY;

        // Layer 1/2/3 Close-Up Outdoor Dialogue & Overhead UI EventFlow (0 sqrtf: uses cached cam.cam_dist!)
        bool outdoor_dlg = false;
        if (en && s_cfg.outdoor_ev_cull && warm0 && dense_isl && gov >= 3u && in_ev && !cam_cut) {
            uint32_t c_ev = 0u, c_wide = 1u, c_overhead = 0u;
            if (perf_ev_cache_snapshot(&c_ev, NULL, NULL, &c_wide, &c_overhead) &&
                c_ev != 0u && c_wide == 0u) {
                PerfLiveCamSnap cam;
                if (perf_read_live_camera(&cam) &&
                    cam.cut_cooldown == 0u &&
                    (cam.move_dist < 2.5f)) {
                    float edy    = cam.eye_y - cam.at_y;
                    float cd     = cam.cam_dist;
                    float max_cd = (c_overhead != 0u) ? 165.0f : 155.0f;
                    float max_dy = (c_overhead != 0u) ? 125.0f : 95.0f;
                    if (isfinite(cd) && isfinite(edy) &&
                        cd > 1.0f && cd <= max_cd && edy <= max_dy) {
                        outdoor_dlg = true;
                    }
                }
            }
        }
        if (outdoor_dlg) {
            f |= ACNH_PF_OUTDOOR_DLG_EV;
        }

        // Wave Q17 + R1 B1 + W4.8 Opt 2: Clean DepthShadow OFF (opt-in via depth_shadow_off=1)
        if (en &&
            s_cfg.gate_depth_shadow_off &&
            !s_cfg.gate_depth_shadow &&
            !s_cfg.enable_shadow_zoff_comp &&
            !s_cfg.enable_shadow_static_cache &&
            warm0 &&
            __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED) &&
            dense_act &&
            __atomic_load_n(&s_st.depth_shadow_off_latched, __ATOMIC_RELAXED) &&
            (!in_ev || outdoor_dlg) &&
            !cam_cut) {
            f |= ACNH_PF_CLEAN_SHD_OFF;
        }

        if (en &&
            s_cfg.b1_midrange_decim &&
            s_cfg.q16_actor_trim &&
            warm0 &&
            !cam_cut &&
            (opaque_2d ||
             (dense_isl && gov >= 3u && (!in_ev || outdoor_dlg)))) {
            f |= ACNH_PF_B1_MIDRANGE_DECIM;
        }

        if (en && s_cfg.q16_actor_trim && dense_act && gov >= 3u && !cam_cut) {
            f |= ACNH_PF_Q16_ACTOR_TRIM;
        }

        if (__atomic_load_n(&s_st.shd_preeval_valid, __ATOMIC_RELAXED) &&
            __atomic_load_n(&s_st.shd_preeval_frame, __ATOMIC_RELAXED) == perf_cur_frame() &&
            __atomic_load_n(&s_st.shd_preeval_skip,  __ATOMIC_RELAXED) != 0u) {
            f |= ACNH_PF_SHD_PREEVAL_SKIP;
        }

        if (en &&
            (s_cfg.gate_depth_shadow || s_cfg.enable_shadow_zoff_comp ||
             s_cfg.enable_shadow_static_cache) &&
            __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED) &&
            warm0 &&
            s_st.shadow_skip_active) {
            f |= ACNH_PF_SHADOW_SKIPPED;
        }

        if (en &&
            s_cfg.gate_worldao &&
            s_st.has_worldao_drawn &&
            !perf_worldao_in_warmup_inline() &&
            s_st.worldao_skip_this_frame) {
            f |= ACNH_PF_WORLDAO_SKIPPED;
        }

        if (en &&
            s_cfg.enable_shadow_small_cull &&
            warm0 &&
            (dense_isl || dense_draws || prop_dense || base_isl)) {
            f |= ACNH_PF_SHD_SMALL_CASTER;
        }
    }
    __atomic_store_n(&g_acnh_perf_flags, f, __ATOMIC_RELEASE);
    perf_bucket_unlock(59u);
}

// Core-0-ONLY frame/EMA/streak reset (called strictly from Core 0 inside acnh_perf_on_frame_end()
// when draining scene_reset_req or transitioning to non-3D, eliminating Core-1 vs Core-0 float/streak races!).
static void perf_reset_core0_frame_state(void) {
    s_st.non_3d_streak           = 0u;
    s_st.was_in_3d               = false;
    s_st.cpu_ema_ms              = 0.0f;
    s_st.pressure                = 0.0f;
    s_st.draws_ema               = 0.0f;
    {
        uint32_t cur_f = 0u;
        uint32_t cur_k = acnh_c1_active_snapshot(&cur_f);
        s_st.c1_prev_act_k       = cur_k;
        s_st.c1_prev_act_f       = cur_f;
        s_st.c1_active_ema_ms    = 0.0f;
    }
    s_st.base_island_on_streak   = 0u;
    s_st.dense_draws_on_streak   = 0u;
    s_st.prop_dense_on_streak    = 0u;
    s_st.dense_island_on_streak  = 0u;
    s_st.indoor_pres_on_streak   = 0u;
    s_st.indoor_pres_off_streak  = 0u;
    s_st.opaque_2d_streak        = 0u;
    s_st.low_draws_streak        = 0u;
    s_st.low_p2_draws_streak     = 0u;
    s_st.cpu_gov_up_streak       = 0u;
    s_st.cpu_gov_dn_streak       = 0u;
    s_st.prop_gov_up_streak      = 0u;
    s_st.prop_gov_dn_streak      = 0u;
    __atomic_store_n(&s_st.base_island_latched,      false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dense_draws_latched,      false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.prop_dense_latched,       false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dense_island_latched,     false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.cpu_gov_level,            0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.prop_gov_level,           0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.depth_shadow_off_latched, false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.indoor_pressure_latched,  false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.saw_view0_3d_in_scene,    false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.opaque_2d_overlay_latched,false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.view0_3d_draws_frame,     0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dof_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.blm_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    s_st.last_c1_proc_seq_at_end = __atomic_load_n(&s_st.c1_proc_seq, __ATOMIC_ACQUIRE);
    s_stats.cpu_ema_ms           = 0.0f;
    s_stats.pressure             = 0.0f;
}

static void perf_reset_scene_caches(void) {
    __atomic_store_n(&s_st.base_island_latched,      false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dense_draws_latched,      false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.prop_dense_latched,       false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dense_island_latched,     false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.cpu_gov_level,            0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.prop_gov_level,           0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ssao_cut_active,          0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.refl_cut_active,          0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.villager_as_any_banked,   0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.in_event_cutscene_cached, 0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.ev_last_sync_valid,       0u,    __ATOMIC_RELAXED);
    perf_ev_cache_publish(0u, 0u, 0u, 1u, 0u);
    acnh_perf_set_bind_light_models(NULL, 0u);
    __atomic_store_n(&s_st.depth_shadow_off_latched, false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.indoor_pressure_latched,  false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.saw_view0_3d_in_scene,    false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.opaque_2d_overlay_latched,false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.view0_3d_draws_frame,     0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.dof_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.blm_ran_this_frame,       0u,    __ATOMIC_RELAXED);
    s_st.has_prev_shadow_mtx         = false;
    s_st.shadow_static_streak        = 0u;
    s_st.shadow_run_streak           = 0u;
    __atomic_store_n(&s_st.has_shadow_drawn,         false, __ATOMIC_RELAXED);
    s_st.shadow_skip_this_frame      = false;
    s_st.shadow_skip_active          = false;
    s_st.shd_retain_next_frame       = false;
    s_st.shd_retained_resident       = false;
    __atomic_store_n(&s_st.shd_skipped_this_frame,   0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_preeval_skip,         0u,    __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_preeval_valid,        false, __ATOMIC_RELAXED);
    s_st.shadow_local_frame          = 0ull;
    s_st.last_shadow_draw_frame      = 0ull;
    s_st.last_shadow_eval_frame      = 0ull;
    s_st.last_shadow_draw_cur_frame  = 0ull;
    s_st.last_shadow_eval_cur_frame  = 0ull;
    s_st.shadow_calc_ext_frame       = 0u;
    s_st.shadow_draw_ext_frame       = 0u;
    s_st.shadow_calc_saw_frame       = false;
    s_st.last_c1_run_cur_frame       = UINT64_MAX;
    s_st.last_envmap_run_cur_frame   = UINT64_MAX;
    s_st.last_worldao_run_cur_frame  = UINT64_MAX;
    // NOTE (Audit #4): NEVER clear s_st.ssao_stack_depth / ssao_stack or s_st.refl_skipped_this_frame
    // from Core 0 here! Their lifecycle (and [ssao_saved_obj+0x6c8] restoration) is owned strictly
    // by Core 1 inside hle_perf_ssao_draw()/hle_perf_ssao_release() and planar_refl_draw()/release()!
    // SSAO/Refl latches & streaks also reset cleanly on Core 1 via scene_epoch comparison!
    s_st.last_worldao_eval_frame = 0ull;
    s_st.has_worldao_drawn       = false;
    s_st.worldao_skip_this_frame = false;
    s_st.worldao_cut_this_frame  = false;
    s_st.worldao_deferred_draw   = false;
    s_st.has_worldao_in_pos      = false;
    __atomic_store_n(&s_st.has_live_center,  false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.has_live_cam,     false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.has_sun_dir,      false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.cam_cut_cooldown, 0u,    __ATOMIC_RELAXED);
    s_st.cam_move_dist           = 0.0f;
    s_st.cam_dist                = 0.0f;
    s_st.cam_last_update_frame   = 0u;
    s_st.catchup_debt_ns         = 0ull;
    s_st.has_weather_run         = false;
    s_st.has_weather_skip        = false;
    s_st.has_water_run           = false;
    s_st.last_water_was_dry      = false;
    __atomic_store_n(&s_st.water_vis_packed, 0u, __ATOMIC_RELAXED);
    s_st.has_putitem_run         = false;
    s_st.last_putitem_was_static = false;
    s_st.has_procgrass_run       = false;
    s_st.has_wthr_bb_run         = false;
    s_st.has_sky_env_run         = false;
    s_st.has_sky_env_clock       = false;
    s_st.sky_env_weather_dirty   = false;
    // Audit #4: Atomically bump scene_epoch & cam_cut_epoch instead of cross-core memset()
    // on worker hash tables (msync_cache, phive_cloth, mc_pos_cache, mc_age, actor_age, seen tables)!
    perf_bump_epoch(&s_st.scene_epoch);
    perf_bump_epoch(&s_st.cam_cut_epoch);
    perf_bump_epoch(&s_st.cam_drift_epoch);
    perf_recompute_fast_flags();
}

static __attribute__((noinline)) void perf_init_body(void) {
    perf_set_defaults(&s_cfg);
    s_gate_model_sync_t2       = true;
    s_planar_refl_cfg_explicit = false;
    __atomic_store_n(&s_cpu_governor, true, __ATOMIC_RELAXED);
    memset(&s_st, 0, sizeof s_st);
    memset(&s_stats, 0, sizeof s_stats);
    memset(s_mc_skip_hash, 0, sizeof s_mc_skip_hash);
    memset(s_mode_a_actor_skip_hash, 0, sizeof s_mode_a_actor_skip_hash);
    memset(s_cloth_lod_core, 0, sizeof s_cloth_lod_core);
    memset(s_skel_stagger_inhibit, 0, sizeof s_skel_stagger_inhibit);
    memset(s_last_msync_t1_static_mc, 0, sizeof s_last_msync_t1_static_mc);
    memset(s_last_msync_t1_static_ep, 0, sizeof s_last_msync_t1_static_ep);
    memset(s_phive_cloth_mc_hint, 0, sizeof s_phive_cloth_mc_hint);
    memset(s_phive_cloth_mc_hint_ep, 0, sizeof s_phive_cloth_mc_hint_ep);
    memset(s_t1_static_mc_cache, 0, sizeof s_t1_static_mc_cache);
    memset(s_pcloth_dec_cache, 0, sizeof s_pcloth_dec_cache);
    memset(s_mbl_bufs, 0, sizeof s_mbl_bufs);
    __atomic_store_n(&s_mbl_active_idx, 0u, __ATOMIC_RELEASE);
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    __atomic_store_n(&s_cam_non_c1_writer,    0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_center_non_c1_writer, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_sun_non_c1_writer,    0u, __ATOMIC_RELAXED);
#endif
    s_st.scene_epoch      = 1u;
    s_st.cam_cut_epoch    = 1u;
    s_st.cam_drift_epoch  = 1u;
    s_st.ev_wide_cutscene_cached = 1u;
    s_st.ev_overhead_ui_cached   = 0u;
    {
        uint32_t init_ep = perf_combined_scene_epoch();
        s_st.ssao_epoch   = init_ep;
        s_st.refl_epoch   = init_ep;
        s_st.shd_b2_epoch = init_ep;
    }
    s_st.last_c1_run_cur_frame      = UINT64_MAX;
    s_st.last_envmap_run_cur_frame  = UINT64_MAX;
    s_st.last_worldao_run_cur_frame = UINT64_MAX;
    s_cam_seq             = 0u;
    s_center_seq          = 0u;
    s_sun_seq             = 0u;
    {
        uint32_t cur_f = 0u;
        uint32_t cur_k = acnh_c1_active_snapshot(&cur_f);
        s_st.c1_prev_act_k    = cur_k;
        s_st.c1_prev_act_f    = cur_f;
        s_st.c1_active_ema_ms = 0.0f;
    }
    s_st.warmup_remaining = s_cfg.warmup_frames;
    __atomic_store_n(&s_st.initialized, true, __ATOMIC_RELEASE);
    perf_recompute_fast_flags();
}

static __attribute__((noinline)) void perf_ensure_init_slow(void) {
    if (__atomic_load_n(&s_st.initialized, __ATOMIC_ACQUIRE)) return;
    perf_init_body();
}

static inline void perf_ensure_init(void) {
    if (__builtin_expect(!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED), 0)) {
        perf_ensure_init_slow();
    }
}

void acnh_perf_init(void) {
    perf_init_body();
}

// Parse /vol/external01/acnh_mem.cfg Wave B2 rollback flags (also directly unit-testable):
//   shadow_small_cull=0|1
//   shadow_zoff_comp=0|1
//   shadow_static_cache=0|1
//   shadow_phase_stagger=0|1
void acnh_perf_apply_cfg_buf(const char *buf) {
    perf_ensure_init();
    const char *p = buf;
    while (p && *p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        const char *line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        size_t len = (size_t)(p - line);
        if (len == 0u || line[0] == '#' || line[0] == ';') continue;

        const char *eq = NULL;
        for (size_t i = 0u; i < len; i++) {
            if (line[i] == '=') { eq = line + i; break; }
        }
        if (!eq) continue;

        size_t klen = (size_t)(eq - line);
        while (klen > 0u && (line[klen - 1u] == ' ' || line[klen - 1u] == '\t')) klen--;

        const char *val = eq + 1;
        size_t vlen = (size_t)((line + len) - val);
        while (vlen > 0u && (*val == ' ' || *val == '\t')) { val++; vlen--; }
        while (vlen > 0u && (val[vlen - 1u] == ' ' || val[vlen - 1u] == '\t')) vlen--;
        if (vlen == 0u) continue;

        bool bval = (strtoul(val, NULL, 10) != 0ul);
        if (klen == 17u && strncmp(line, "shadow_small_cull", 17u) == 0) {
            s_cfg.enable_shadow_small_cull = bval;
        } else if (klen == 16u && strncmp(line, "shadow_zoff_comp", 16u) == 0) {
            s_cfg.enable_shadow_zoff_comp = bval;
        } else if (klen == 19u && strncmp(line, "shadow_static_cache", 19u) == 0) {
            s_cfg.enable_shadow_static_cache = bval;
        } else if (klen == 20u && strncmp(line, "shadow_phase_stagger", 20u) == 0) {
            s_cfg.enable_phase_stagger = bval;
        } else if (klen == 13u && strncmp(line, "gate_zprepass", 13u) == 0) {
            s_cfg.enable_zprepass_skip = bval;
        } else if (klen == 9u && strncmp(line, "gate_ssao", 9u) == 0) {
            s_cfg.gate_ssao = bval;
        } else if (klen == 16u && strncmp(line, "gate_planar_refl", 16u) == 0) {
            s_cfg.gate_planar_refl     = bval;
            s_planar_refl_cfg_explicit = true;
        } else if (klen == 17u && strncmp(line, "gate_panorama_env", 17u) == 0) {
            s_cfg.gate_panorama_env = bval;
        } else if (klen == 12u && strncmp(line, "gate_skydome", 12u) == 0) {
            s_cfg.gate_skydome = bval;
        } else if (klen == 21u && strncmp(line, "shadow_offscreen_cull", 21u) == 0) {
            s_cfg.enable_shadow_offscreen_cull = bval;
        } else if (klen == 8u && strncmp(line, "gate_dof", 8u) == 0) {
            s_cfg.gate_dof = bval;
        } else if (klen == 10u && strncmp(line, "gate_bloom", 10u) == 0) {
            s_cfg.gate_bloom = bval;
        } else if (klen == 15u && strncmp(line, "gate_bloom_tail", 15u) == 0) {
            s_cfg.gate_bloom_tail = bval;
        } else if (klen == 15u && strncmp(line, "q16_rigid_cloth", 15u) == 0) {
            s_cfg.q16_rigid_cloth = bval;
        } else if (klen == 14u && strncmp(line, "q16_actor_trim", 14u) == 0) {
            s_cfg.q16_actor_trim = bval;
        } else if (klen == 17u && strncmp(line, "gate_sound_update", 17u) == 0) {
            s_cfg.gate_sound_update = bval;
        } else if (klen == 16u && strncmp(line, "gate_sound_atten", 16u) == 0) {
            s_cfg.gate_sound_atten = bval;
        } else if (klen == 15u && strncmp(line, "gate_water_wave", 15u) == 0) {
            s_cfg.gate_water_wave = bval;
        } else if ((klen == 21u && strncmp(line, "gate_depth_shadow_off", 21u) == 0) ||
                   (klen == 16u && strncmp(line, "depth_shadow_off", 16u) == 0)) {
            s_cfg.gate_depth_shadow_off = bval;
        } else if (klen == 16u && strncmp(line, "real_wiiu_policy", 16u) == 0) {
            __atomic_store_n(&g_hle_real_wiiu_policy, bval, __ATOMIC_RELAXED);
            if (!s_planar_refl_cfg_explicit) {
                s_cfg.gate_planar_refl = perf_is_real_wiiu_policy();
            }
        } else if (klen == 17u && strncmp(line, "b1_midrange_decim", 17u) == 0) {
            s_cfg.b1_midrange_decim = bval;
        } else if (klen == 11u && strncmp(line, "fg_npc_30hz", 11u) == 0) {
            s_cfg.fg_npc_30hz = bval;
        } else if (klen == 15u && strncmp(line, "outdoor_ev_cull", 15u) == 0) {
            s_cfg.outdoor_ev_cull = bval;
        } else if (klen == 20u && strncmp(line, "mcull_path_c_promote", 20u) == 0) {
            s_cfg.mcull_path_c_promote = bval;
        } else if (klen == 18u && strncmp(line, "mcull_horizon_cull", 18u) == 0) {
            s_cfg.mcull_horizon_cull = bval;
        } else if (klen == 14u && strncmp(line, "msync_far_trim", 14u) == 0) {
            s_cfg.msync_far_trim = bval;
        } else if (klen == 12u && strncmp(line, "cpu_governor", 12u) == 0) {
            __atomic_store_n(&s_cpu_governor, bval, __ATOMIC_RELAXED);
            if (!bval) {
                s_st.cpu_gov_up_streak = 0u;
                s_st.cpu_gov_dn_streak = 0u;
                s_st.prop_gov_up_streak = 0u;
                s_st.prop_gov_dn_streak = 0u;
                __atomic_store_n(&s_st.cpu_gov_level,  0u, __ATOMIC_RELAXED);
                __atomic_store_n(&s_st.prop_gov_level, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&s_st.depth_shadow_off_latched, false, __ATOMIC_RELAXED);
            }
        }
    }
    __atomic_store_n(&s_st.ev_last_sync_valid, 0u, __ATOMIC_RELAXED);
    perf_recompute_fast_flags();
}

uint32_t acnh_perf_get_cpu_gov_level(void) {
    perf_ensure_init();
    return perf_cpu_gov_level();
}

bool acnh_perf_get_cpu_governor_enabled(void) {
    perf_ensure_init();
    return __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED);
}

// Wave J + Wave Q4 G2 shared cross-TU hook providers (strong defs; zero TLS, PPC32 single-word atomic safe).
ACNH_HOT uint32_t acnh_perf_cpu_gov_level(void) {
    if (!__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) return 0u;
    return __atomic_load_n(&s_st.cpu_gov_level, __ATOMIC_RELAXED);
}

ACNH_HOT uint32_t acnh_perf_prop_gov_level(void) {
    if (!__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) return 0u;
    return __atomic_load_n(&s_st.prop_gov_level, __ATOMIC_RELAXED);
}

ACNH_HOT bool acnh_perf_dense_island_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_DENSE_ISLAND) != 0u;
}

ACNH_HOT bool acnh_perf_is_cam_cut_cooldown(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_CAM_CUT_CD) != 0u;
}

ACNH_HOT bool acnh_perf_indoor_pressure_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_INDOOR_PRESSURE) != 0u;
}

ACNH_HOT bool acnh_perf_opaque_2d_overlay_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
}

ACNH_HOT void acnh_perf_note_view0_3d_draw(void) {
    perf_ensure_init();
    uint32_t prev = __atomic_load_n(&s_st.view0_3d_draws_frame, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.view0_3d_draws_frame, prev + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.saw_view0_3d_in_scene, true, __ATOMIC_RELAXED);
    if (__builtin_expect(__atomic_load_n(&s_st.opaque_2d_overlay_latched, __ATOMIC_RELAXED), 0)) {
        __atomic_store_n(&s_st.opaque_2d_overlay_latched, false, __ATOMIC_RELAXED);
        s_st.opaque_2d_streak = 0u;
        __atomic_store_n(&s_st.cam_cut_cooldown, 2u, __ATOMIC_RELAXED);
        perf_recompute_fast_flags();
    }
}

// Wave Q16 B#10 + Wave R1 B2 + Wave W4.8 Opt 3 T1-7 + Wave W5.6 + Wave W.6 Rank #8:
// Dense outdoor Island gov >= 3, Indoor Tent Pressure, OR opaque 2D menu overlay (after 3D scene entry)
// SoundUpdate 15 Hz predicate (100% FALSE in Boot, Title, Airport, CharaMake, light interiors, cam cut,
// or when gate_sound_update=0).
bool acnh_perf_q16_sound_15hz_active(void) {
    uint32_t f = acnh_perf_fast_flags();
    if (!s_cfg.gate_sound_update || (f & ACNH_PF_CAM_CUT_CD) != 0u) {
        return false;
    }
    if ((f & (ACNH_PF_INDOOR_PRESSURE | ACNH_PF_OPAQUE_2D_OVERLAY)) != 0u) return true;
    if ((f & ACNH_PF_DENSE_ISLAND) == 0u || acnh_perf_cpu_gov_level() < 3u) return false;
    const float c1_hold_ms = g_gx2_is_real_wiiu ? 32.0f : 18.0f;
    return (s_st.last_frame_draws >= 180u) ||
           (s_st.draws_ema >= 150.0f && s_st.c1_active_ema_ms >= c1_hold_ms);
}

// Wave Q16: Dense outdoor Island gov >= 3 actor trim predicate (rollback: q16_actor_trim=0).
ACNH_HOT bool acnh_perf_q16_actor_trim_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_Q16_ACTOR_TRIM) != 0u;
}

// Wave Q17 + Wave R0 + Wave T A1: Strong cross-TU scene-destroy epoch provider for t12_mdl/t23_gsys/t33/t34.
ACNH_HOT uint32_t acnh_perf_get_scene_epoch(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) {
        uint32_t se = perf_scene_destroy_epoch();
        return (se << 16) | 1u;
    }
    return perf_combined_scene_epoch();
}

// Wave Q17 + Wave R1 B1 + Wave W4.8 Opt 2: Clean DepthShadow OFF predicate (1 lwz, 0 barriers!).
// Active STRICTLY on dense outdoor Island with wide shadow hysteresis (Real Wii U: >=35ms OFF, <=27ms ON),
// (!in_event_cutscene || outdoor_dialogue_ev_active), !cam_cut, post-warmup, after >= 1 full DepthShadow draw.
// NEVER active in Boot, Title, Menus, Airport, CharaMake, Interiors, or wide/k_wide_deny Cutscenes!
ACNH_HOT bool acnh_perf_depth_shadow_clean_off_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_CLEAN_SHD_OFF) != 0u;
}

// Wave W2 + Wave W4.8 Opt 1: 3-layer Close-Up Outdoor Dialogue EventFlow predicate (1 lwz, 0 barriers, 0 sqrtf!).
ACNH_HOT bool acnh_perf_outdoor_dialogue_ev_active(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_OUTDOOR_DLG_EV) != 0u;
}

static inline bool perf_outdoor_dialogue_ev_active_mem(const uint8_t *mem) {
    if (mem != NULL && __atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED) &&
        s_cfg.enabled && s_cfg.outdoor_ev_cull &&
        __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED) == 0u &&
        __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
        acnh_perf_cpu_gov_level() >= 3u) {
        (void)perf_sync_eventflow_from_mem(mem);
    }
    return (acnh_perf_fast_flags() & ACNH_PF_OUTDOOR_DLG_EV) != 0u;
}

// Wave T B1 + Wave W2 + Wave W4.8 Opt 1: Guarded mid-range non-player actor 15 Hz decimation predicate (1 lwz!).
ACNH_HOT bool acnh_perf_b1_midrange_decim_enabled(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_B1_MIDRANGE_DECIM) != 0u;
}

// Wave W2: Live camera target XZ accessor for zero-duplicate-seqlock cross-TU culling helpers.
ACNH_HOT bool acnh_perf_get_cam_at_xz(float *out_x, float *out_z) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam)) return false;
    if (!isfinite(cam.at_x) || !isfinite(cam.at_z)) return false;
    if (out_x) *out_x = cam.at_x;
    if (out_z) *out_z = cam.at_z;
    return true;
}

// Wave Q13 + Wave W4.8 Opt 1: WorldCurve-invariant cached live camera |eye - at| distance (0 sqrtf!).
ACNH_HOT float acnh_perf_get_cam_dist(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return -1.0f;
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam)) return -1.0f;
    return isfinite(cam.cam_dist) ? cam.cam_dist : -1.0f;
}

ACNH_HOT uint32_t acnh_perf_get_frame_count32(void) {
    return perf_cur_frame();
}

#if !defined(ACNH_PERF_HOOKS_STANDALONE) && defined(__WIIU__)
// Static BSS buffers avoid ~8.5 KiB FSClient+FSCmdBlock PPC32 stack frame allocation!
static FSClient   s_perf_cfg_fs_client;
static FSCmdBlock s_perf_cfg_fs_cmd;
static char __attribute__((aligned(64))) s_perf_cfg_buf[1024];

__attribute__((noinline))
static void perf_load_mem_cfg_once(void) {
    static bool s_loaded = false;
    if (s_loaded) return;
    s_loaded = true;

    bool got = false;
    memset(&s_perf_cfg_fs_client, 0, sizeof s_perf_cfg_fs_client);
    memset(&s_perf_cfg_fs_cmd,    0, sizeof s_perf_cfg_fs_cmd);
    if (FSAddClient(&s_perf_cfg_fs_client, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        FSInitCmdBlock(&s_perf_cfg_fs_cmd);
        FSFileHandle fh = 0;
        if (FSOpenFile(&s_perf_cfg_fs_client, &s_perf_cfg_fs_cmd,
                       "/vol/external01/acnh_mem.cfg", "r",
                       &fh, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
            DCInvalidateRange(s_perf_cfg_buf, (uint32_t)sizeof s_perf_cfg_buf);
            FSStatus rd = FSReadFile(&s_perf_cfg_fs_client, &s_perf_cfg_fs_cmd,
                                     (uint8_t *)s_perf_cfg_buf, 1u,
                                     (uint32_t)(sizeof s_perf_cfg_buf - 1u),
                                     fh, 0u, FS_ERROR_FLAG_ALL);
            FSCloseFile(&s_perf_cfg_fs_client, &s_perf_cfg_fs_cmd, fh, FS_ERROR_FLAG_ALL);
            if (rd >= 0) {
                size_t n = (size_t)rd;
                if (n >= sizeof s_perf_cfg_buf) n = sizeof s_perf_cfg_buf - 1u;
                s_perf_cfg_buf[n] = '\0';
                got = true;
            }
        }
        FSDelClient(&s_perf_cfg_fs_client, FS_ERROR_FLAG_ALL);
    }
    if (!got) {
        FILE *fp = fopen("/vol/external01/acnh_mem.cfg", "rb");
        if (fp) {
            size_t n = fread(s_perf_cfg_buf, 1u, sizeof s_perf_cfg_buf - 1u, fp);
            fclose(fp);
            s_perf_cfg_buf[n] = '\0';
            got = true;
        }
    }
    if (got) {
        acnh_perf_apply_cfg_buf(s_perf_cfg_buf);
        LOG("[perf-hooks] acnh_mem.cfg waveB2/C/T/W: small_cull=%u zoff_comp=%u static_cache=%u phase_stagger=%u zpre=%u shd_off=%u b1=%u fg30=%u ev_cull=%u cpu_gov=%u real_pol=%u\n",
            (unsigned)s_cfg.enable_shadow_small_cull,
            (unsigned)s_cfg.enable_shadow_zoff_comp,
            (unsigned)s_cfg.enable_shadow_static_cache,
            (unsigned)s_cfg.enable_phase_stagger,
            (unsigned)s_cfg.enable_zprepass_skip,
            (unsigned)s_cfg.gate_depth_shadow_off,
            (unsigned)s_cfg.b1_midrange_decim,
            (unsigned)s_cfg.fg_npc_30hz,
            (unsigned)s_cfg.outdoor_ev_cull,
            (unsigned)__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED),
            (unsigned)__atomic_load_n(&g_hle_real_wiiu_policy, __ATOMIC_RELAXED));
    }
}
#endif

void acnh_perf_set_model_sync_t2(bool en) {
    perf_ensure_init();
    s_gate_model_sync_t2 = en;
}

void acnh_perf_reset_stats(void) {
    perf_ensure_init();
    memset(&s_stats, 0, sizeof s_stats);
    memset(s_skel_stagger_inhibit, 0, sizeof s_skel_stagger_inhibit);
    __atomic_store_n(&s_st.worldao_skips_u32, 0u, __ATOMIC_RELEASE);
    s_stats.warmup_remaining = s_st.warmup_remaining;
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = s_st.cpu_ema_ms;
    s_stats.pressure         = s_st.pressure;
}

// Wave H: Direct atomic u32 WorldAoMap skip counter getter for Core 0 gx2_replay.c
// (eliminates 500-byte cross-core acnh_perf_get_stats() copy on every GPU submit!).
uint32_t acnh_perf_get_worldao_skips_u32(void) {
    return __atomic_load_n(&s_st.worldao_skips_u32, __ATOMIC_RELAXED);
}

void acnh_perf_notify_scene_change(void) {
    perf_ensure_init();
    __atomic_store_n(&s_st.warmup_remaining, s_cfg.warmup_frames, __ATOMIC_RELAXED);
    s_st.catchup_cooldown = s_cfg.catchup_min_interval_frames;
    perf_bucket_lock(60u);
    uint32_t req = __atomic_load_n(&s_st.scene_reset_req, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&s_st.scene_reset_req, req, __ATOMIC_RELEASE);
    perf_bucket_unlock(60u);
    perf_reset_scene_caches();
}

#ifdef ACNH_PERF_HOOKS_STANDALONE
bool acnh_perf_test_was_in_3d(void) {
    perf_ensure_init();
    if (perf_scene_reset_is_pending()) return false;
    return s_st.was_in_3d;
}

uint32_t acnh_perf_test_non_3d_streak(void) {
    perf_ensure_init();
    if (perf_scene_reset_is_pending()) return 0u;
    return s_st.non_3d_streak;
}
#endif

void acnh_perf_get_config(AcnhPerfConfig *out) {
    perf_ensure_init();
    if (out) *out = s_cfg;
}

void acnh_perf_set_config(const AcnhPerfConfig *cfg) {
    perf_ensure_init();
    if (!cfg) return;
    if (cfg->gate_planar_refl != s_cfg.gate_planar_refl) {
        s_planar_refl_cfg_explicit = true;
    }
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
    __atomic_store_n(&s_st.ev_last_sync_valid, 0u, __ATOMIC_RELAXED);
    perf_recompute_fast_flags();
}

void acnh_perf_get_stats(AcnhPerfStats *out) {
    perf_ensure_init();
    if (!out) return;
    bool pend                = perf_scene_reset_is_pending();
    s_stats.warmup_remaining = __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_ACQUIRE);
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = pend ? 0.0f : s_st.cpu_ema_ms;
    s_stats.pressure         = pend ? 0.0f : s_st.pressure;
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

// Wave W7: Always-on zero-overhead 6-phase Core-1 + Core-0/Core-2 SMP hardware telemetry ([ACNH/C1]).
// Monotonic u32 timebase/count accumulators in separate 32-byte cache lines per core; the 5s logger
// diffs against private static prev snapshots so writers are never raced or reset under their feet.
AcnhC1Tel g_acnh_c1_tel;
AcnhC0Tel g_acnh_c0_tel;
AcnhC2Tel g_acnh_c2_tel;

#if defined(__WIIU__)
ACNH_HOT __attribute__((noinline, noclone)) uint32_t acnh_read_tb32(void) {
    uint32_t t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
}
#endif

// Wave Q + E10: VSync-immune Core 1 active execution & kernel-wait telemetry (zero locks, zero TLS,
// PPC32 single-copy atomic 32-bit counters read once every 5s by Core 0 [ACNH/5S] & [ACNH/C1]).
static uint64_t          s_c1_wait_ns        = 0ull;  // Single-writer/reader on AcnhMain
static volatile uint32_t s_c1_wait_1024ns    = 0u;    // Monotonic (s_c1_wait_ns >> 10) for PPC32-safe Core-0 reads
static volatile uint32_t s_c1_active_1024ns  = 0u;    // Monotonic sum of active procFrame_ time >> 10
static volatile uint32_t s_c1_active_frames  = 0u;    // Monotonic frame count paired with s_c1_active_1024ns

static uint32_t s_c1_tel_prev_tb[ACNH_C1_COUNT];
static uint32_t s_c1_tel_prev_wait_1024ns = 0u;
static struct {
    uint32_t amc_tb, amc_cnt;
    uint32_t rnd_tb, rnd_cnt;
} s_c0_tel_prev;
static struct {
    uint32_t amc_tb, amc_cnt;
    uint32_t rnd_tb, rnd_cnt;
    uint32_t shd_tb, shd_cnt;
} s_c2_tel_prev;

#ifdef ACNH_PERF_HOOKS_STANDALONE
static char s_c1_tel_last_log[512];
static char s_c1w_tel_last_log[256];

void acnh_c1_tel_test_reset(void) {
    memset((void *)&g_acnh_c1_tel, 0, sizeof g_acnh_c1_tel);
    memset((void *)&g_acnh_c0_tel, 0, sizeof g_acnh_c0_tel);
    memset((void *)&g_acnh_c2_tel, 0, sizeof g_acnh_c2_tel);
    memset(s_c1_tel_prev_tb, 0, sizeof s_c1_tel_prev_tb);
    s_c1_wait_ns              = 0ull;
    s_c1_wait_1024ns          = 0u;
    s_c1_tel_prev_wait_1024ns = 0u;
    memset(&s_c0_tel_prev, 0, sizeof s_c0_tel_prev);
    memset(&s_c2_tel_prev, 0, sizeof s_c2_tel_prev);
    s_c1_tel_last_log[0]  = '\0';
    s_c1w_tel_last_log[0] = '\0';
}

const char *acnh_c1_tel_test_last_log(void) {
    return s_c1_tel_last_log;
}

const char *acnh_c1w_tel_test_last_log(void) {
    return s_c1w_tel_last_log;
}
#endif

void acnh_c1_tel_log_5s(uint32_t frame_num, uint32_t frames,
                        float cpu_work_ms, float cpu_wait_ms, float rep_ms) {
    if (frames == 0u) return;

    uint32_t d_c1[ACNH_C1_COUNT];
    for (uint32_t i = 0u; i < (uint32_t)ACNH_C1_COUNT; i++) {
        uint32_t cur        = g_acnh_c1_tel.tb[i];
        d_c1[i]             = (uint32_t)(cur - s_c1_tel_prev_tb[i]);
        s_c1_tel_prev_tb[i] = cur;
    }

    uint32_t cur_wait_1024ns  = __atomic_load_n(&s_c1_wait_1024ns, __ATOMIC_RELAXED);
    uint32_t d_wait_1024ns    = (uint32_t)(cur_wait_1024ns - s_c1_tel_prev_wait_1024ns);
    s_c1_tel_prev_wait_1024ns = cur_wait_1024ns;

    uint32_t cur_c0_amc_tb  = g_acnh_c0_tel.amc_tb;
    uint32_t cur_c0_amc_cnt = g_acnh_c0_tel.amc_cnt;
    uint32_t cur_c0_rnd_tb  = g_acnh_c0_tel.rnd_tb;
    uint32_t cur_c0_rnd_cnt = g_acnh_c0_tel.rnd_cnt;
    uint32_t d_c0_amc_tb    = (uint32_t)(cur_c0_amc_tb  - s_c0_tel_prev.amc_tb);
    uint32_t d_c0_amc_cnt   = (uint32_t)(cur_c0_amc_cnt - s_c0_tel_prev.amc_cnt);
    uint32_t d_c0_rnd_tb    = (uint32_t)(cur_c0_rnd_tb  - s_c0_tel_prev.rnd_tb);
    uint32_t d_c0_rnd_cnt   = (uint32_t)(cur_c0_rnd_cnt - s_c0_tel_prev.rnd_cnt);
    s_c0_tel_prev.amc_tb    = cur_c0_amc_tb;
    s_c0_tel_prev.amc_cnt   = cur_c0_amc_cnt;
    s_c0_tel_prev.rnd_tb    = cur_c0_rnd_tb;
    s_c0_tel_prev.rnd_cnt   = cur_c0_rnd_cnt;

    uint32_t cur_c2_amc_tb  = g_acnh_c2_tel.amc_tb;
    uint32_t cur_c2_amc_cnt = g_acnh_c2_tel.amc_cnt;
    uint32_t cur_c2_rnd_tb  = g_acnh_c2_tel.rnd_tb;
    uint32_t cur_c2_rnd_cnt = g_acnh_c2_tel.rnd_cnt;
    uint32_t cur_c2_shd_tb  = g_acnh_c2_tel.shd_tb;
    uint32_t cur_c2_shd_cnt = g_acnh_c2_tel.shd_cnt;
    uint32_t d_c2_amc_tb    = (uint32_t)(cur_c2_amc_tb  - s_c2_tel_prev.amc_tb);
    uint32_t d_c2_amc_cnt   = (uint32_t)(cur_c2_amc_cnt - s_c2_tel_prev.amc_cnt);
    uint32_t d_c2_rnd_tb    = (uint32_t)(cur_c2_rnd_tb  - s_c2_tel_prev.rnd_tb);
    uint32_t d_c2_rnd_cnt   = (uint32_t)(cur_c2_rnd_cnt - s_c2_tel_prev.rnd_cnt);
    uint32_t d_c2_shd_tb    = (uint32_t)(cur_c2_shd_tb  - s_c2_tel_prev.shd_tb);
    uint32_t d_c2_shd_cnt   = (uint32_t)(cur_c2_shd_cnt - s_c2_tel_prev.shd_cnt);
    s_c2_tel_prev.amc_tb    = cur_c2_amc_tb;
    s_c2_tel_prev.amc_cnt   = cur_c2_amc_cnt;
    s_c2_tel_prev.rnd_tb    = cur_c2_rnd_tb;
    s_c2_tel_prev.rnd_cnt   = cur_c2_rnd_cnt;
    s_c2_tel_prev.shd_tb    = cur_c2_shd_tb;
    s_c2_tel_prev.shd_cnt   = cur_c2_shd_cnt;

    // Subtract nested DepthShadow (ACNH_C1_SHD) from enclosing RenderDisplay (ACNH_C1_RDR) at print time.
    uint32_t d_shd      = d_c1[ACNH_C1_SHD];
    uint32_t d_rdr_excl = (d_c1[ACNH_C1_RDR] > d_shd) ? (d_c1[ACNH_C1_RDR] - d_shd) : 0u;

#if defined(__WIIU__)
    const float tb_to_ms = (1.0f / 62156.25f) / (float)frames;
#else
    const float tb_to_ms = (1.0f / 62500.0f) / (float)frames;
#endif

    const float amc_ms        = (float)d_c1[ACNH_C1_AMC] * tb_to_ms;
    const float mdl_ms        = (float)d_c1[ACNH_C1_MDL] * tb_to_ms;
    const float rdr_ms        = (float)d_rdr_excl        * tb_to_ms;
    const float shd_ms        = (float)d_shd             * tb_to_ms;
    const float ui_ms         = (float)d_c1[ACNH_C1_UI]  * tb_to_ms;
    const float sub_ms        = (float)d_c1[ACNH_C1_SUB] * tb_to_ms;
    const float phases_sum_ms = amc_ms + mdl_ms + rdr_ms + shd_ms + ui_ms + sub_ms;
    // Reconstruct Core-1 wall-clock time (c1_wall_ms = c1_active_ms + kwait_ms) because mftb phase
    // timers measure wall-clock time (including kernel waits inside mdl/rdr); subtracting phases_sum_ms
    // from cpu_work_ms (c1_active_ms) previously double-subtracted kwait_ms and corrupted oth_ms!
    const float kwait_ms      = (float)d_wait_1024ns * (1024.0f * 1e-6f) / (float)frames;
    const float c1_wall_ms    = cpu_work_ms + kwait_ms;
    float       oth_ms        = c1_wall_ms - phases_sum_ms;
    if (oth_ms < 0.0f) oth_ms = 0.0f;

    const float amc_c0_ms = (float)d_c0_amc_tb * tb_to_ms;
    const float amc_c2_ms = (float)d_c2_amc_tb * tb_to_ms;
    const float rnd_c0_ms = (float)d_c0_rnd_tb * tb_to_ms;
    const float rnd_c2_ms = (float)d_c2_rnd_tb * tb_to_ms;
    const float shd_c2_ms = (float)d_c2_shd_tb * tb_to_ms;

#define ACNH_C1_TEL_FMT \
    "[ACNH/C1] f=%u amc=%.1f mdl=%.1f rdr=%.1f shd=%.1f ui=%.1f sub=%.1f oth=%.1f | " \
    "smp amc_c0=%.1f/%u amc_c2=%.1f/%u rnd_c0=%.1f/%u rnd_c2=%.1f/%u shd_c2=%.1f/%u\n"
#define ACNH_C1W_TEL_FMT \
    "[ACNH/C1W] f=%u kwait=%.1f c1_wall=%.1f (act=%.1f) | sum=%.1f oth=%.1f wait=%.1f rep=%.1f\n"
#ifdef ACNH_PERF_HOOKS_STANDALONE
    snprintf(s_c1_tel_last_log, sizeof s_c1_tel_last_log, ACNH_C1_TEL_FMT,
             (unsigned)frame_num,
             amc_ms, mdl_ms, rdr_ms, shd_ms, ui_ms, sub_ms, oth_ms,
             amc_c0_ms, (unsigned)d_c0_amc_cnt,
             amc_c2_ms, (unsigned)d_c2_amc_cnt,
             rnd_c0_ms, (unsigned)d_c0_rnd_cnt,
             rnd_c2_ms, (unsigned)d_c2_rnd_cnt,
             shd_c2_ms, (unsigned)d_c2_shd_cnt);
    snprintf(s_c1w_tel_last_log, sizeof s_c1w_tel_last_log, ACNH_C1W_TEL_FMT,
             (unsigned)frame_num,
             kwait_ms, c1_wall_ms, cpu_work_ms,
             phases_sum_ms, oth_ms, cpu_wait_ms, rep_ms);
#else
    LOG(ACNH_C1_TEL_FMT,
        (unsigned)frame_num,
        amc_ms, mdl_ms, rdr_ms, shd_ms, ui_ms, sub_ms, oth_ms,
        amc_c0_ms, (unsigned)d_c0_amc_cnt,
        amc_c2_ms, (unsigned)d_c2_amc_cnt,
        rnd_c0_ms, (unsigned)d_c0_rnd_cnt,
        rnd_c2_ms, (unsigned)d_c2_rnd_cnt,
        shd_c2_ms, (unsigned)d_c2_shd_cnt);
    LOG(ACNH_C1W_TEL_FMT,
        (unsigned)frame_num,
        kwait_ms, c1_wall_ms, cpu_work_ms,
        phases_sum_ms, oth_ms, cpu_wait_ms, rep_ms);
#endif
#undef ACNH_C1W_TEL_FMT
#undef ACNH_C1_TEL_FMT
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
        "w21: ssao=%llu/%llu refl=%llu/%llu dof=%llu/%llu blm=%llu/%llu waoc=%llu | "
        "b2: l1=%llu c1=%llu/%llu(inv=%llu) c0=%llu ret=%llu st=%llu stag=%llu zp=%llu offshd=%llu | gov=%u\n",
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
        (unsigned long long)s_stats.refl_skips,
        (unsigned long long)s_stats.dof_runs,
        (unsigned long long)s_stats.dof_skips,
        (unsigned long long)s_stats.bloom_runs,
        (unsigned long long)s_stats.bloom_skips,
        (unsigned long long)s_stats.worldao_clutter_culled,
        (unsigned long long)s_stats.shadow_l1_texel_culled,
        (unsigned long long)s_stats.shadow_c1_runs,
        (unsigned long long)s_stats.shadow_c1_skips,
        (unsigned long long)s_stats.shadow_c1_invalidations,
        (unsigned long long)s_stats.shadow_c0_skips,
        (unsigned long long)s_stats.shadow_retains,
        (unsigned long long)s_stats.shadow_static_skips,
        (unsigned long long)s_stats.phase_stagger_defers,
        (unsigned long long)s_stats.zprepass_skips,
        (unsigned long long)s_stats.shadow_offscreen_culled,
        (unsigned)perf_cpu_gov_level());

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
        LOG("[other-prof] jq_sync=%.2f eui_draw=%.2f ev=%.2f main=%.2f rdr=%.2f ms/f\n",
            (float)ps.us[ACNH_PH_JQ_SYNC] * inv_f,
            (float)ps.us[ACNH_PH_EUI_DRAW] * inv_f,
            (float)ps.us[ACNH_PH_EV_FLOW] * inv_f,
            (float)ps.us[ACNH_PH_MAIN_CALC] * inv_f,
            (float)ps.us[ACNH_PH_RDR_DRAW] * inv_f);
    }
#endif
}

// ============================================================================
// Per-frame telemetry update (with smooth EMA + hysteresis + scene-load warmup)
// ============================================================================

// Wave O.5 + Wave Q8 Cut B2: Map Core-0 GX2 replay load (g_gx2_last_rep_ms) onto the adaptive governor's
// effective frame-time budget so dense outdoor scenes (Island / Flyover) never collapse to gov=0
// and dump 4 extra passes + 3x shadow draws onto Core 0 when Core 1 is fast!
//   - Real Wii U: rep >= 19.5 / 22.5 / 25.0 ms -> gov 1 / 2 / 3 (release < 18.0 / 21.0 / 23.5 ms)
//   - Cemu (13.0x, matching wiiu_perf_model.py raw_le_cache): rep >= 1.50 / 1.69 / 1.88 ms -> gov 1 / 2 / 3
static inline float perf_core0_equiv_gov_ms(void) {
    float rep = g_gx2_last_rep_ms;
    if (!(rep > 0.0f) || !isfinite(rep)) return 0.0f;
    if (g_gx2_is_real_wiiu) {
        return (rep >= 15.0f) ? (rep + 5.5f) : 0.0f;
    }
    float wiiu_c0 = rep * 13.0f;
    return (wiiu_c0 >= 15.0f) ? (wiiu_c0 - 2.5f) : 0.0f;
}

static inline float perf_core0_equiv_pres_ms(void) {
    float rep = g_gx2_last_rep_ms;
    if (!(rep > 0.0f) || !isfinite(rep)) return 0.0f;
    float wiiu_c0 = g_gx2_is_real_wiiu ? rep : (rep * 13.0f);
    return (wiiu_c0 >= 15.0f) ? (wiiu_c0 + 6.0f) : 0.0f;
}

static void perf_update_pressure(float cpu_ms) {
    if (cpu_ms > 0.0f) {
        if (s_st.cpu_ema_ms <= 0.0f) {
            s_st.cpu_ema_ms = cpu_ms;
        } else {
            // Fast attack (0.25), gentle release (0.12) to eliminate oscillation
            float alpha = (cpu_ms > s_st.cpu_ema_ms) ? 0.25f : 0.12f;
            s_st.cpu_ema_ms = s_st.cpu_ema_ms + alpha * (cpu_ms - s_st.cpu_ema_ms);
        }
    }

    // Keep s_st.cpu_ema_ms 100% pure telemetry; factor Core-0 replay pressure on outdoor scenes
    // (draws_ema >= 480 || prop_dense_latched) so interiors/menus/Airport stay 100% unthrottled.
    float load_ms = s_st.cpu_ema_ms;
    if (s_st.draws_ema >= 480.0f || __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED)) {
        float c0_pres = perf_core0_equiv_pres_ms();
        if (c0_pres > load_ms) load_ms = c0_pres;
    }

    float lo   = s_cfg.cpu_pressure_lo_ms;
    float hi   = s_cfg.cpu_pressure_hi_ms;
    float span = (hi > lo) ? (hi - lo) : 1.0f;
    float target = clamp_f32((load_ms - lo) / span, 0.0f, 1.0f);

    // Wave Q9-3A: Fix Core-1 blindness! Factor Core-1 active procFrame_ EMA (from atomic
    // acnh_c1_active_snapshot) strictly when in a 3D scene (s_st.was_in_3d) so TentWalk
    // (draws=326, c1=26.6ms) & Flyover (c1=17.4ms) maintain accurate pressure without ever
    // firing on 2D menus/loading screens! Threshold >= 12.0 ms -> ramps linearly to 1.0 by >= 18.0 ms.
    if (s_st.was_in_3d && s_st.c1_active_ema_ms >= 12.0f) {
        float c1_target = clamp_f32((s_st.c1_active_ema_ms - 12.0f) / 6.0f, 0.0f, 1.0f);
        if (c1_target > target) {
            target = c1_target;
        }
    }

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
    // Wave W.2: Drain any pending scene-change request from Core 1 strictly on Core 0 so Core 1
    // never races Core 0's non-atomic cpu_ema_ms / pressure / draws_ema / was_in_3d / streaks!
    uint32_t reset_req = __atomic_load_n(&s_st.scene_reset_req, __ATOMIC_ACQUIRE);
    if (reset_req != __atomic_load_n(&s_st.scene_reset_ack, __ATOMIC_RELAXED)) {
        __atomic_store_n(&s_st.scene_reset_ack, reset_req, __ATOMIC_RELEASE);
        perf_reset_core0_frame_state();
        __atomic_store_n(&s_st.warmup_remaining, s_cfg.warmup_frames, __ATOMIC_RELAXED);
        s_stats.warmup_remaining = s_cfg.warmup_frames;
    }
    s_st.external_frame_seq++;
    s_st.last_external_frame_ms = (uint32_t)(wiiu_time_ns() / 1000000ull);
    s_st.has_external_frame     = true;
    __atomic_store_n(&s_st.cur_frame, (uint32_t)frame_count, __ATOMIC_RELAXED);
    s_st.last_frame_draws       = frame_draws;
    s_stats.frames_observed++;

    // Wave W1.3 + Wave W4.8 Opt 4 + Wave W5.6 + Wave W7:
    //   - Compute enter_thr / exit_thr up front; allow up to 1024 draws (max_oq2d_draws = 1024u, both
    //     enter/latched and !c1_has_new_frame hold) so high-draw opaque 2D menus like Nook Miles
    //     (513..533 2D stamp/quest card draws) enter & stay latched while authoritative 3D-absence guards
    //     (v3d_draws == 0 && shd_ran == 0 && dof_ran == 0 && blm_ran == 0) strictly block active 3D tents
    //     (96..160 draws, v3d>0 & shd>0), outdoor MainField (v3d>0 & shd>0), and Passport (cMenuProfile,
    //     shd>0) from ever false-triggering!
    //   - Guard Core-1 per-frame flags with monotonic c1_proc_seq (incremented on Core 1 after procFrame_)
    //     so back-to-back Core-0 frame-end calls before Core 1 completes a frame NEVER consume/zero Core-1
    //     flags or increment opaque_2d_streak! (c1_proc_seq == 0u preserves compatibility with unit tests
    //     that drive acnh_perf_on_frame_end() directly without calling procFrame_.)
    const uint32_t enter_thr      = s_cfg.scene_3d_draw_threshold;
    const uint32_t exit_thr       = (enter_thr > 50u)
                                        ? ((enter_thr > 55u) ? (enter_thr - 5u) : 50u)
                                        : enter_thr;
    const uint32_t max_oq2d_draws = 1024u;
    bool     already_oq2d         = __atomic_load_n(&s_st.opaque_2d_overlay_latched, __ATOMIC_RELAXED);
    uint32_t w_rem_pre            = __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED);
    uint32_t c1_seq           = __atomic_load_n(&s_st.c1_proc_seq, __ATOMIC_ACQUIRE);
    bool     c1_has_new_frame = (c1_seq == 0u) || (c1_seq != s_st.last_c1_proc_seq_at_end);
    bool     want_opaque_2d   = false;
    if (c1_has_new_frame) {
        s_st.last_c1_proc_seq_at_end = c1_seq;
        uint32_t v3d_draws = __atomic_exchange_n(&s_st.view0_3d_draws_frame, 0u, __ATOMIC_RELAXED);
        uint32_t shd_ran   = __atomic_exchange_n(&s_st.shd_ran_this_frame,   0u, __ATOMIC_RELAXED);
        uint32_t dof_ran   = __atomic_exchange_n(&s_st.dof_ran_this_frame,   0u, __ATOMIC_RELAXED);
        uint32_t blm_ran   = __atomic_exchange_n(&s_st.blm_ran_this_frame,   0u, __ATOMIC_RELAXED);
        if (v3d_draws > 0u) {
            __atomic_store_n(&s_st.saw_view0_3d_in_scene, true, __ATOMIC_RELAXED);
        }
        bool saw_v3d = __atomic_load_n(&s_st.saw_view0_3d_in_scene, __ATOMIC_RELAXED);
        want_opaque_2d = (s_cfg.enabled &&
                          s_st.was_in_3d &&
                          saw_v3d &&
                          w_rem_pre == 0u &&
                          frame_draws >= 16u &&
                          frame_draws < max_oq2d_draws &&
                          v3d_draws == 0u &&
                          shd_ran == 0u &&
                          dof_ran == 0u &&
                          blm_ran == 0u);
        if (want_opaque_2d) {
            if (s_st.opaque_2d_streak < 1000u) s_st.opaque_2d_streak++;
            if (s_st.opaque_2d_streak >= 2u) {
                __atomic_store_n(&s_st.opaque_2d_overlay_latched, true, __ATOMIC_RELAXED);
            }
        } else {
            s_st.opaque_2d_streak = 0u;
            __atomic_store_n(&s_st.opaque_2d_overlay_latched, false, __ATOMIC_RELAXED);
        }
    } else if (already_oq2d) {
        if (s_cfg.enabled && s_st.was_in_3d && w_rem_pre == 0u &&
            frame_draws >= 16u && frame_draws < max_oq2d_draws) {
            want_opaque_2d = true;
        } else {
            s_st.opaque_2d_streak = 0u;
            __atomic_store_n(&s_st.opaque_2d_overlay_latched, false, __ATOMIC_RELAXED);
        }
    }

    // Wave W1.3: Hysteresis + 30-frame (~1.0s) non-3D exit debounce so transient low-draw frames
    // during cDeparture / Airport (draws = 19, 22, 52, 54, 57) NEVER falsely reset warmup=10,
    // EMAs, latches, or scene_epoch!
    //   - Enter 3D (!was_in_3d): requires frame_draws >= enter_thr (default 55u).
    //   - Stay  3D ( was_in_3d):
    //       * frame_draws == 0u (blank/black loading frame): immediate reset.
    //       * want_opaque_2d (live 3D scene covered by opaque 2D menu 16..max_oq2d_draws-1): hold 3D latches & pause!
    //       * frame_draws >= exit_thr (default 50u; respects custom enter_thr): clear non_3d_streak & continue.
    //       * 1u <= frame_draws < exit_thr: hold was_in_3d=true for < 30 consecutive frames without
    //         polluting cpu_ema_ms / draws_ema / latches; reset cleanly at >= 30 frames (real loading screen).
    bool reset_to_non_3d = false;
    if (!s_st.was_in_3d) {
        if (frame_draws < enter_thr) {
            reset_to_non_3d = true;
        }
    } else if (frame_draws == 0u && enter_thr > 0u) {
        reset_to_non_3d = true;
    } else if (want_opaque_2d) {
        // Opaque full-screen 2D menu over live 3D scene (e.g. Nook Miles 513-533 draws, 16..1023 with
        // v3d=shd=dof=blm=0): preserve 3D latches/EMAs without resetting scene or polluting pressure!
        s_st.non_3d_streak = 0u;
        uint32_t cur_f = 0u;
        uint32_t cur_k = acnh_c1_active_snapshot(&cur_f);
        s_st.c1_prev_act_k       = cur_k;
        s_st.c1_prev_act_f       = cur_f;
        s_stats.last_frame_draws = s_st.last_frame_draws;
        perf_recompute_fast_flags();
        return;
    } else if (frame_draws < exit_thr) {
        s_st.non_3d_streak++;
        if (s_st.non_3d_streak < ACNH_NON_3D_EXIT_DEBOUNCE_FRAMES) {
            uint32_t cur_f = 0u;
            uint32_t cur_k = acnh_c1_active_snapshot(&cur_f);
            s_st.c1_prev_act_k       = cur_k;
            s_st.c1_prev_act_f       = cur_f;
            s_stats.last_frame_draws = s_st.last_frame_draws;
            perf_recompute_fast_flags();
            return;
        }
        reset_to_non_3d = true;
    } else {
        s_st.non_3d_streak = 0u;
    }

    if (reset_to_non_3d) {
        // Loading screen / transition / 2D menu -> hold full warmup and return BEFORE
        // perf_update_pressure() so pressure stays cleanly at 0.00 and next 3D scene
        // renders warmup_frames completely unthrottled.
        perf_reset_core0_frame_state();
        __atomic_store_n(&s_st.warmup_remaining, s_cfg.warmup_frames, __ATOMIC_RELAXED);
        perf_reset_scene_caches();
        s_stats.warmup_remaining     = s_cfg.warmup_frames;
        s_stats.last_frame_draws     = s_st.last_frame_draws;
        return;
    }

    if (!s_st.was_in_3d) {
        s_st.non_3d_streak = 0u;
        __atomic_store_n(&s_st.warmup_remaining, s_cfg.warmup_frames, __ATOMIC_RELAXED);
        s_st.was_in_3d     = true;
    } else {
        uint32_t w_rem = __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED);
        if (w_rem > 0u) {
            __atomic_store_n(&s_st.warmup_remaining, w_rem - 1u, __ATOMIC_RELAXED);
        }
    }

    uint32_t cd = __atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED);
    if (cd > 0u) {
        __atomic_store_n(&s_st.cam_cut_cooldown, cd - 1u, __ATOMIC_RELAXED);
    }

    // Wave Q9-3A: Sample Core-1 active procFrame_ time (atomic snapshot) strictly in 3D scenes!
    {
        uint32_t cur_f = 0u;
        uint32_t cur_k = acnh_c1_active_snapshot(&cur_f);
        uint32_t df    = cur_f - s_st.c1_prev_act_f;
        if (df > 0u && df < 1000u) {
            uint32_t dk = cur_k - s_st.c1_prev_act_k;
            s_st.c1_prev_act_k = cur_k;
            s_st.c1_prev_act_f = cur_f;
            float c1_ms = (float)dk * (1024.0f * 1e-6f) / (float)df;
            if (isfinite(c1_ms) && c1_ms > 0.0f) {
                if (c1_ms > 120.0f) c1_ms = 120.0f;
                if (s_st.c1_active_ema_ms <= 0.0f) {
                    s_st.c1_active_ema_ms = c1_ms;
                } else {
                    float alpha = (c1_ms > s_st.c1_active_ema_ms) ? 0.25f : 0.12f;
                    s_st.c1_active_ema_ms += alpha * (c1_ms - s_st.c1_active_ema_ms);
                }
            }
        } else if (df >= 1000u) {
            s_st.c1_prev_act_k = cur_k;
            s_st.c1_prev_act_f = cur_f;
        }
    }

    float cpu_ms = (float)cpu_frame_ns * 1e-6f;
    if (cpu_ms > 120.0f) cpu_ms = 120.0f;
    if (cpu_ms > 0.0f || s_st.c1_active_ema_ms > 0.0f) {
        perf_update_pressure(cpu_ms);
    }

    // Wave 71 + Wave R1 B2: Smoothed draw-count EMA (alpha=0.15) & hysteresis-latched Island tier state.
    // Single-frame WorldAoMap draw spikes (e.g. 600 -> 1400 -> 600) NEVER flip cull distances ON/OFF!
    // Resets cleanly on stage transition (< 160 draws for 15 consecutive frames) while preventing
    // zoomed outdoor dialogues (180..239 draws, or >= 150 draws while c1_active_ema >= 32ms/18ms)
    // from hitting a gov=3->0 unlatch cliff!
    {
        if (frame_draws < 160u) {
            if (s_st.low_draws_streak < 1000u) s_st.low_draws_streak++;
        } else {
            s_st.low_draws_streak = 0u;
        }
        if (frame_draws < ACNH_PHASE2_MIN_DRAWS) {
            if (s_st.low_p2_draws_streak < 1000u) s_st.low_p2_draws_streak++;
        } else {
            s_st.low_p2_draws_streak = 0u;
        }

        float d = (float)frame_draws;
        if (s_st.draws_ema <= 0.0f) {
            s_st.draws_ema = d;
        } else {
            s_st.draws_ema += 0.15f * (d - s_st.draws_ema);
        }

        const float c1_hold_ms = g_gx2_is_real_wiiu ? 32.0f : 18.0f;
        const bool  c1_hold    = (s_st.c1_active_ema_ms >= c1_hold_ms && s_st.draws_ema >= 150.0f);
        const bool  low_draws_reset = (s_st.low_draws_streak >= 15u && !c1_hold);
        const bool  warm0_now = (__atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED) == 0u);
        // Wave W7F-5: Cached wide-cutscene state (single-word atomics) blocks Airport wide cutscenes
        // (e.g. Tutorials_Prologue1_Areacheck) from entering Island latches on < 650 draws_ema spikes
        // (leaving MainField Flyover/Island >= 700 100% untouched!) or Indoor Tent Pressure.
        const bool  in_ev_now   = (__atomic_load_n(&s_st.in_event_cutscene_cached, __ATOMIC_RELAXED) != 0u);
        const bool  wide_ev_now = in_ev_now &&
                                  (__atomic_load_n(&s_st.ev_wide_cutscene_cached, __ATOMIC_RELAXED) != 0u);
        const bool  wide_ev_block_island = wide_ev_now && (s_st.draws_ema < 650.0f);

        if (low_draws_reset) {
            s_st.base_island_on_streak  = 0u;
            s_st.dense_draws_on_streak  = 0u;
            s_st.prop_dense_on_streak   = 0u;
            s_st.dense_island_on_streak = 0u;
            __atomic_store_n(&s_st.base_island_latched,      false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.dense_draws_latched,      false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.prop_dense_latched,       false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.dense_island_latched,     false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.depth_shadow_off_latched, false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.refl_cut_active,          0u,    __ATOMIC_RELAXED);
        } else if (warm0_now) {
            // Wave Q9 Cut R1-D1 + Wave R1 B2 + Wave W7F-5: Enter at draws_ema >= 480 (well above Airport ~80,
            // CharaMake ~250, interiors < 160; wide cutscenes < 650 blocked) and stay latched down to < 180 (or while c1_hold)!
            bool base_l = s_st.base_island_latched;
            if (!base_l) {
                if (!wide_ev_block_island && s_st.draws_ema >= 480.0f && s_st.pressure >= 0.50f) {
                    if (++s_st.base_island_on_streak >= 4u) {
                        base_l = true;
                        s_st.base_island_on_streak = 0u;
                    }
                } else {
                    s_st.base_island_on_streak = 0u;
                }
            } else {
                s_st.base_island_on_streak = 0u;
                if ((s_st.draws_ema < 180.0f && !c1_hold) || s_st.pressure < 0.35f) {
                    base_l = false;
                }
            }
            __atomic_store_n(&s_st.base_island_latched, base_l, __ATOMIC_RELAXED);

            // Wave H/I/O + Wave Q9 Cut R1-D1/Q9-3A + Wave R1 B2 + Wave W7F-5: Outdoor Island / Flyover / TentWalk governor latch.
            // Enter when !wide_ev_block_island && (draws_ema >= 480 OR zoomed-in heavy outdoor: draws_ema >= 380 && cpu_ema >= 28ms,
            // or draws_ema >= 300 && c1_active_ema >= 18ms), exit ONLY below 180 draws (and !c1_hold) or < 160 x 15f!
            bool ddraws_l = s_st.dense_draws_latched;
            if (!ddraws_l) {
                if (!wide_ev_block_island &&
                    (s_st.draws_ema >= 480.0f ||
                     (s_st.draws_ema >= 380.0f && s_st.cpu_ema_ms >= 28.0f) ||
                     (s_st.draws_ema >= 300.0f && s_st.c1_active_ema_ms >= 18.0f))) {
                    if (++s_st.dense_draws_on_streak >= 4u) {
                        ddraws_l = true;
                        s_st.dense_draws_on_streak = 0u;
                    }
                } else {
                    s_st.dense_draws_on_streak = 0u;
                }
            } else {
                s_st.dense_draws_on_streak = 0u;
                if (s_st.draws_ema < 180.0f && !c1_hold) {
                    ddraws_l = false;
                }
            }
            __atomic_store_n(&s_st.dense_draws_latched, ddraws_l, __ATOMIC_RELAXED);

            // Wave O + Wave Q9 Cut R1-D1 + Wave R1 B2 + Wave W7F-5: Dedicated geometry-density latch (draws_ema >= 480 enter /
            // < 180 exit while !c1_hold; wide cutscenes < 650 blocked) so Flyover, post-cull Island, and zoomed outdoor dialogue
            // NEVER self-disarm while Airport (~80, entry spike 502..577), CharaMake (~120-250), and interiors (<160) remain untouched!
            bool pdense_l = s_st.prop_dense_latched;
            if (!pdense_l) {
                if (!wide_ev_block_island && s_st.draws_ema >= 480.0f) {
                    if (++s_st.prop_dense_on_streak >= 4u) {
                        pdense_l = true;
                        s_st.prop_dense_on_streak = 0u;
                    }
                } else {
                    s_st.prop_dense_on_streak = 0u;
                }
            } else {
                s_st.prop_dense_on_streak = 0u;
                if (s_st.draws_ema < 180.0f && !c1_hold) {
                    pdense_l = false;
                }
            }
            __atomic_store_n(&s_st.prop_dense_latched, pdense_l, __ATOMIC_RELAXED);
        }

        // Wave W4.8 Opt 3 + Wave W7F-5: Indoor Tent Pressure Mode hysteresis latch (runs even when low_draws_reset
        // is true because tents/interiors have 96..160 draws < 160!).
        //   - Enter (4f streak):  !dense_draws_latched && !wide_ev_now && draws_ema >= 90 && c1_active_ema_ms >= 28ms (post-warmup)
        //   - Exit  (15f streak): draws_ema < 50 || c1_active_ema_ms < 22ms (or immediate on dense_draws_latched / scene change)
        //   - Stays 100% FALSE on Airport cDeparture (66..86 draws) / wide cutscenes, Title return (~14ms), Boot (4-10ms), warmup, and light interiors!
        {
            const bool  cemu_wiiu_pol = (!g_gx2_is_real_wiiu &&
                                         __atomic_load_n(&g_hle_real_wiiu_policy, __ATOMIC_RELAXED));
            const float ip_enter_ms   = cemu_wiiu_pol ? 19.5f : 28.0f;
            const float ip_exit_ms    = cemu_wiiu_pol ? 15.5f : 22.0f;
            bool ddraws_cur = __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
            bool ip_l       = __atomic_load_n(&s_st.indoor_pressure_latched, __ATOMIC_RELAXED);
            if (!s_cfg.enabled || !warm0_now || ddraws_cur) {
                ip_l = false;
                s_st.indoor_pres_on_streak  = 0u;
                s_st.indoor_pres_off_streak = 0u;
            } else if (!ip_l) {
                s_st.indoor_pres_off_streak = 0u;
                if (!wide_ev_now && s_st.draws_ema >= 90.0f && s_st.c1_active_ema_ms >= ip_enter_ms) {
                    if (++s_st.indoor_pres_on_streak >= 4u) {
                        ip_l = true;
                        s_st.indoor_pres_on_streak = 0u;
                    }
                } else {
                    s_st.indoor_pres_on_streak = 0u;
                }
            } else {
                s_st.indoor_pres_on_streak = 0u;
                if (s_st.draws_ema < 50.0f || s_st.c1_active_ema_ms < ip_exit_ms) {
                    if (++s_st.indoor_pres_off_streak >= 15u) {
                        ip_l = false;
                        s_st.indoor_pres_off_streak = 0u;
                    }
                } else {
                    s_st.indoor_pres_off_streak = 0u;
                }
            }
            __atomic_store_n(&s_st.indoor_pressure_latched, ip_l, __ATOMIC_RELAXED);
        }

        // Wave C + Wave H + Wave I: Smooth 4-level Adaptive CPU Governor with platform-split thresholds:
        //   - Real Wii U (g_gx2_is_real_wiiu != 0): up={25.0, 28.0, 30.5}, dn={23.5, 26.5, 29.0} ms
        //   - Cemu       (g_gx2_is_real_wiiu == 0): up={17.0, 19.5, 22.0}, dn={15.5, 18.0, 20.5} ms
        //   - Wave I: 2-step attack when cpu_ema >= k_gov_up[2] + 5.0f!
        // 12-frame debounce, active ONLY on latched dense outdoor Island (dense_draws_latched)
        // when cpu_governor == true and warmup_remaining == 0 (100% OFF in interiors/warmup!).
        uint32_t gov_lvl = 0u;
        {
            bool gov_eligible = s_cfg.enabled &&
                                __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED) &&
                                warm0_now &&
                                __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
            if (!gov_eligible) {
                s_st.cpu_gov_up_streak = 0u;
                s_st.cpu_gov_dn_streak = 0u;
                __atomic_store_n(&s_st.cpu_gov_level, 0u, __ATOMIC_RELAXED);
                gov_lvl = 0u;
            } else {
                static const float k_gov_up_wiiu[3] = { 25.0f, 28.0f, 30.5f };
                static const float k_gov_dn_wiiu[3] = { 23.5f, 26.5f, 29.0f };
                static const float k_gov_up_cemu[3] = { 17.0f, 19.5f, 22.0f };
                static const float k_gov_dn_cemu[3] = { 15.5f, 18.0f, 20.5f };
                const float *k_gov_up = g_gx2_is_real_wiiu ? k_gov_up_wiiu : k_gov_up_cemu;
                const float *k_gov_dn = g_gx2_is_real_wiiu ? k_gov_dn_wiiu : k_gov_dn_cemu;
                uint32_t lvl = s_st.cpu_gov_level;
                float    ema = s_st.cpu_ema_ms;
                if (s_st.c1_active_ema_ms > ema) ema = s_st.c1_active_ema_ms;
                float    c0e = perf_core0_equiv_gov_ms();
                if (c0e > ema) ema = c0e;
                if (lvl < 3u && ema >= k_gov_up[lvl]) {
                    s_st.cpu_gov_dn_streak = 0u;
                    if (++s_st.cpu_gov_up_streak >= 12u) {
                        uint32_t step = (ema >= k_gov_up[2] + 5.0f && lvl <= 1u) ? 2u : 1u;
                        lvl += step;
                        if (lvl > 3u) lvl = 3u;
                        s_st.cpu_gov_up_streak = 0u;
                        __atomic_store_n(&s_st.cpu_gov_level, lvl, __ATOMIC_RELAXED);
                    }
                } else if (lvl > 0u && ema < k_gov_dn[lvl - 1u]) {
                    s_st.cpu_gov_up_streak = 0u;
                    if (++s_st.cpu_gov_dn_streak >= 12u) {
                        lvl--;
                        s_st.cpu_gov_dn_streak = 0u;
                        __atomic_store_n(&s_st.cpu_gov_level, lvl, __ATOMIC_RELAXED);
                    }
                } else {
                    s_st.cpu_gov_up_streak = 0u;
                    s_st.cpu_gov_dn_streak = 0u;
                }
                gov_lvl = lvl;
            }
            // Wave O + Wave Q4 G2: Track geometry-density prop/shadow cull governor tier strictly
            // while prop_dense_latched (draws >= 750 enter / < 420 exit) is active. Enforce a
            // draw-density floor of 2u while prop_dense_latched so Flyover & post-Q4 fast-Core0
            // Island geometry culling stay decoupled from cpu_gov >= 2!
            bool pgov_eligible = s_cfg.enabled &&
                                 __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED) &&
                                 warm0_now &&
                                 __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
            if (!pgov_eligible) {
                s_st.prop_gov_up_streak = 0u;
                s_st.prop_gov_dn_streak = 0u;
                __atomic_store_n(&s_st.prop_gov_level, 0u, __ATOMIC_RELAXED);
            } else {
                static const float k_pgov_up_wiiu[3] = { 25.0f, 28.0f, 30.5f };
                static const float k_pgov_dn_wiiu[3] = { 23.5f, 26.5f, 29.0f };
                static const float k_pgov_up_cemu[3] = { 17.0f, 19.5f, 22.0f };
                static const float k_pgov_dn_cemu[3] = { 15.5f, 18.0f, 20.5f };
                const float *k_pgov_up = g_gx2_is_real_wiiu ? k_pgov_up_wiiu : k_pgov_up_cemu;
                const float *k_pgov_dn = g_gx2_is_real_wiiu ? k_pgov_dn_wiiu : k_pgov_dn_cemu;
                uint32_t plvl = s_st.prop_gov_level;
                if (plvl < 2u) {
                    plvl = 2u;
                    s_st.prop_gov_up_streak = 0u;
                    s_st.prop_gov_dn_streak = 0u;
                    __atomic_store_n(&s_st.prop_gov_level, plvl, __ATOMIC_RELAXED);
                }
                float    pema = s_st.cpu_ema_ms;
                if (s_st.c1_active_ema_ms > pema) pema = s_st.c1_active_ema_ms;
                float    pc0e = perf_core0_equiv_gov_ms();
                if (pc0e > pema) pema = pc0e;
                if (plvl < 3u && pema >= k_pgov_up[plvl]) {
                    s_st.prop_gov_dn_streak = 0u;
                    if (++s_st.prop_gov_up_streak >= 12u) {
                        plvl++;
                        if (plvl > 3u) plvl = 3u;
                        s_st.prop_gov_up_streak = 0u;
                        __atomic_store_n(&s_st.prop_gov_level, plvl, __ATOMIC_RELAXED);
                    }
                } else if (plvl > 2u && pema < k_pgov_dn[plvl - 1u]) {
                    s_st.prop_gov_up_streak = 0u;
                    if (++s_st.prop_gov_dn_streak >= 12u) {
                        plvl--;
                        s_st.prop_gov_dn_streak = 0u;
                        __atomic_store_n(&s_st.prop_gov_level, plvl, __ATOMIC_RELAXED);
                    }
                } else {
                    s_st.prop_gov_up_streak = 0u;
                    s_st.prop_gov_dn_streak = 0u;
                }
            }
        }

        if (!low_draws_reset && warm0_now) {
            bool dense_l = s_st.dense_island_latched;
            if (!dense_l) {
                if (!wide_ev_block_island &&
                    (s_st.draws_ema >= 480.0f ||
                     (s_st.draws_ema >= 380.0f && s_st.cpu_ema_ms >= 28.0f) ||
                     (s_st.draws_ema >= 300.0f && s_st.c1_active_ema_ms >= 18.0f)) &&
                    (s_st.pressure >= 0.45f || gov_lvl >= 1u)) {
                    if (gov_lvl >= 1u || ++s_st.dense_island_on_streak >= 4u) {
                        dense_l = true;
                        s_st.dense_island_on_streak = 0u;
                    }
                } else {
                    s_st.dense_island_on_streak = 0u;
                }
            } else {
                s_st.dense_island_on_streak = 0u;
                if ((s_st.draws_ema < 180.0f && !c1_hold) || (s_st.pressure < 0.30f && gov_lvl == 0u)) {
                    dense_l = false;
                }
            }
            __atomic_store_n(&s_st.dense_island_latched, dense_l, __ATOMIC_RELAXED);

            // Wave R1 B1: Wide hysteresis latch for Clean DepthShadow OFF on Real Wii U
            // (c1_active_ema_ms >= 35.0ms to turn OFF in free-roam, <= 27.0ms to turn back ON)
            // so shadows NEVER strobe ON/OFF when Core 1 sits in 28-34ms!
            bool ddraws_now = __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
            bool shd_off_l  = __atomic_load_n(&s_st.depth_shadow_off_latched, __ATOMIC_RELAXED);
            if (!s_cfg.enabled || !__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED) ||
                (!dense_l && !ddraws_now)) {
                shd_off_l = false;
            } else if (g_gx2_is_real_wiiu) {
                float shd_ms = (s_st.c1_active_ema_ms > 0.0f) ? s_st.c1_active_ema_ms : s_st.cpu_ema_ms;
                if (!shd_off_l) {
                    if (gov_lvl >= 3u && shd_ms >= 35.0f) {
                        shd_off_l = true;
                    }
                } else {
                    if (shd_ms <= 27.0f || gov_lvl == 0u) {
                        shd_off_l = false;
                    }
                }
            } else {
                shd_off_l = (gov_lvl >= 3u);
            }
            __atomic_store_n(&s_st.depth_shadow_off_latched, shd_off_l, __ATOMIC_RELAXED);
        }
    }

    s_stats.warmup_remaining = __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED);
    s_stats.last_frame_draws = s_st.last_frame_draws;
    s_stats.cpu_ema_ms       = s_st.cpu_ema_ms;
    s_stats.pressure         = s_st.pressure;
    perf_recompute_fast_flags();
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

    uint32_t fc = perf_cur_frame();
    float move_dist = 0.0f;
    if (!__atomic_load_n(&s_st.has_live_cam, __ATOMIC_RELAXED)) {
        s_st.cam_prev_eye_x        = ex;
        s_st.cam_prev_eye_y        = ey;
        s_st.cam_prev_eye_z        = ez;
        s_st.cam_prev_at_x         = ax;
        s_st.cam_prev_at_y         = ay;
        s_st.cam_prev_at_z         = az;
        s_st.cam_anchor_eye_x      = ex;
        s_st.cam_anchor_eye_y      = ey;
        s_st.cam_anchor_eye_z      = ez;
        s_st.cam_anchor_at_x       = ax;
        s_st.cam_anchor_at_y       = ay;
        s_st.cam_anchor_at_z       = az;
        s_st.cam_last_update_frame = fc;
        perf_bump_epoch(&s_st.cam_drift_epoch);
        __atomic_store_n(&s_st.cam_cut_cooldown, 0u, __ATOMIC_RELAXED);
    } else {
        move_dist = s_st.cam_move_dist;
        if (fc != s_st.cam_last_update_frame) {
            s_st.cam_prev_eye_x        = s_st.cam_eye_x;
            s_st.cam_prev_eye_y        = s_st.cam_eye_y;
            s_st.cam_prev_eye_z        = s_st.cam_eye_z;
            s_st.cam_prev_at_x         = s_st.cam_at_x;
            s_st.cam_prev_at_y         = s_st.cam_at_y;
            s_st.cam_prev_at_z         = s_st.cam_at_z;
            s_st.cam_last_update_frame = fc;
            move_dist                  = 0.0f;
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
        if (d > move_dist) {
            move_dist = d;
        }
        if (move_dist > 5.0f) {
            if (__atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED) == 0u) {
                // Audit #4: Atomic epoch bump replaces cross-core memset(msync_cache/mc_pos_cache)!
                perf_bump_epoch(&s_st.cam_cut_epoch);
            }
            s_st.cam_anchor_eye_x = ex;
            s_st.cam_anchor_eye_y = ey;
            s_st.cam_anchor_eye_z = ez;
            s_st.cam_anchor_at_x  = ax;
            s_st.cam_anchor_at_y  = ay;
            s_st.cam_anchor_at_z  = az;
            perf_bump_epoch(&s_st.cam_drift_epoch);
            __atomic_store_n(&s_st.cam_cut_cooldown, 2u, __ATOMIC_RELAXED);
        } else {
            float aex = ex - s_st.cam_anchor_eye_x;
            float aey = ey - s_st.cam_anchor_eye_y;
            float aez = ez - s_st.cam_anchor_eye_z;
            float aax = ax - s_st.cam_anchor_at_x;
            float aay = ay - s_st.cam_anchor_at_y;
            float aaz = az - s_st.cam_anchor_at_z;
            if ((aex * aex + aey * aey + aez * aez) >= 9.0f ||
                (aax * aax + aay * aay + aaz * aaz) >= 9.0f) {
                s_st.cam_anchor_eye_x = ex;
                s_st.cam_anchor_eye_y = ey;
                s_st.cam_anchor_eye_z = ez;
                s_st.cam_anchor_at_x  = ax;
                s_st.cam_anchor_at_y  = ay;
                s_st.cam_anchor_at_z  = az;
                perf_bump_epoch(&s_st.cam_drift_epoch);
            }
        }
    }

    float cdx = ex - ax;
    float cdy = ey - ay;
    float cdz = ez - az;
    float cam_dist = perf_sqrtf(((cdx * cdx) + (cdy * cdy)) + (cdz * cdz));
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    if (__builtin_expect(wiiu_current_core() != 1, 0)) {
        __atomic_store_n(&s_cam_non_c1_writer, 1u, __ATOMIC_RELAXED);
    }
#endif
    // Audit #4: Seqlock write with release/acquire barriers for weak-ordered PowerPC!
    __atomic_fetch_add(&s_cam_seq, 1u, __ATOMIC_ACQ_REL);
    s_st.cam_eye_x      = ex;
    s_st.cam_eye_y      = ey;
    s_st.cam_eye_z      = ez;
    s_st.cam_at_x       = ax;
    s_st.cam_at_y       = ay;
    s_st.cam_at_z       = az;
    s_st.cam_dist       = cam_dist;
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
    s_st.cam_move_dist  = move_dist;
    s_st.cam_last_update_frame = fc;
    __atomic_fetch_add(&s_cam_seq, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_st.has_live_cam, true, __ATOMIC_RELAXED);
    perf_recompute_fast_flags();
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

// Helper: per-core epoch-validated power-of-2 first-seen table (guarantees frame 0 runs unthrottled)
static bool perf_mark_seen_u32(SeenU32Entry *tbl, uint32_t mask, uint32_t key, uint32_t epoch) {
    if (key == 0u) return false;
    uint32_t slot = ((key >> 6) ^ (key >> 12)) & mask;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        uint32_t idx = (slot + probe) & mask;
        if (tbl[idx].epoch == epoch && tbl[idx].key == key) return true;
        if (tbl[idx].epoch != epoch || tbl[idx].key == 0u) {
            tbl[idx].key   = key;
            tbl[idx].epoch = epoch;
            return false;
        }
    }
    tbl[slot].key   = key;
    tbl[slot].epoch = epoch;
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

    // Choose adaptive cadence (opt-in only; default gate_depth_shadow = false runs every frame):
    //   - 1 (30 Hz) on camera cut OR ANY moving camera (cam.move_dist >= 0.05u/f: walking/panning/flyover
    //     NEVER skip shadows because outdoor WorldCurve->z_off shifts shadow Z every moving frame!),
    //     light interiors (< 0.65 pres), or Island under budget (< 0.55 pres)
    //   - shadow_cadence_static when static dense Island camera is steady (>= 6f) AND CPU >= pressure_lo + 4ms
    //   - shadow_cadence_normal on stationary dense outdoor Island (draws >= 600 && pres >= 0.55)
    //   - 15 Hz (cadence 2) on stationary-camera high-pressure interiors (draws >= 55 && pres >= 0.65 &&
    //     cam.move_dist < 0.05f), resuming 30 Hz immediately on any camera motion or cut!
    PerfLiveCamSnap cam;
    bool has_cam  = perf_read_live_camera(&cam);
    bool fast_cam = has_cam &&
                    (cam.cut_cooldown > 0u || cam.move_dist >= 0.05f);
    bool dense_island_shadow = (s_st.last_frame_draws >= 600u && s_st.pressure >= 0.55f);
    bool interior_static_shadow = (perf_interior_pressure(0.65f) &&
                                   has_cam && cam.cut_cooldown == 0u && cam.move_dist < 0.05f);
    uint32_t cadence = 1u;
    if (!camera_cut && !fast_cam) {
        if (dense_island_shadow) {
            if (s_st.shadow_static_streak >= 6u && s_st.cpu_ema_ms >= (s_cfg.cpu_pressure_lo_ms + 4.0f)) {
                cadence = s_cfg.shadow_cadence_static;
            } else {
                cadence = s_cfg.shadow_cadence_normal;
            }
        } else if (interior_static_shadow) {
            cadence = (s_cfg.shadow_cadence_normal >= 2u) ? 2u : s_cfg.shadow_cadence_normal;
        }
    }

    uint64_t elapsed = (fc >= s_st.last_shadow_draw_frame) ? (fc - s_st.last_shadow_draw_frame) : cadence;
    uint64_t cur_fc  = (uint64_t)perf_cur_frame();
    s_st.last_shadow_eval_frame     = fc;
    s_st.last_shadow_eval_cur_frame = cur_fc;
    if (cadence > 1u && elapsed < (uint64_t)cadence) {
        s_st.shadow_skip_this_frame = true;
        s_st.shadow_run_streak      = 0u;
        return true;
    }

    if (has_mtx) {
        memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
        s_st.has_prev_shadow_mtx = true;
    }
    if (s_st.has_shadow_drawn && fc == s_st.last_shadow_draw_frame + 1ull) {
        if (s_st.shadow_run_streak < 1000u) s_st.shadow_run_streak++;
    } else {
        s_st.shadow_run_streak = 1u;
    }
    s_st.last_shadow_draw_frame     = fc;
    s_st.last_shadow_draw_cur_frame = cur_fc;
    s_st.shadow_skip_this_frame     = false;
    return false;
}

// Strict Phase-Lock: when opt-in DepthShadow gating is active (cadence > 1), draws >= 400u,
// and DepthShadow ran (or is due to run) on frame `fc` with no camera cut active, defer WorldAoMap
// and EnvMap by 1 frame so they fire cleanly on the next Shadow-OFF frame. Allow execution once
// DepthShadow has run for >= 4 consecutive frames (e.g. fast camera) so they never starve!
static inline bool perf_shadow_phase_lock_defer(uint64_t fc) {
    if (!s_cfg.gate_depth_shadow || s_cfg.shadow_cadence_normal <= 1u) {
        return false;
    }
    if (s_st.last_frame_draws < 400u || perf_cam_cut_active()) {
        return false;
    }
    if (!s_st.has_shadow_drawn || s_st.shadow_run_streak >= 4u) {
        return false;
    }
    if (s_st.last_shadow_draw_cur_frame == fc) {
        return true;
    }
    if (s_st.last_shadow_eval_cur_frame == fc) {
        return !s_st.shadow_skip_this_frame;
    }
    if (s_cfg.gate_depth_shadow &&
        s_cfg.shadow_cadence_normal >= 2u &&
        s_st.last_frame_draws >= 600u && s_st.pressure >= 0.55f &&
        fc >= s_st.last_shadow_draw_cur_frame + (uint64_t)s_cfg.shadow_cadence_normal &&
        fc <= s_st.last_shadow_draw_cur_frame + (uint64_t)s_cfg.shadow_cadence_static) {
        return true;
    }
    return false;
}

static __attribute__((noinline)) bool perf_read_live_center_seqlock(float *ox, float *oy, float *oz) {
    for (uint32_t tries = 0u; tries < 8u; tries++) {
        uint32_t seq0 = __atomic_load_n(&s_center_seq, __ATOMIC_ACQUIRE);
        if ((seq0 & 1u) != 0u) continue;
        if (!__atomic_load_n(&s_st.has_live_center, __ATOMIC_RELAXED)) return false;
        *ox = s_st.live_center_x;
        *oy = s_st.live_center_y;
        *oz = s_st.live_center_z;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (seq0 == __atomic_load_n(&s_center_seq, __ATOMIC_RELAXED)) {
            return true;
        }
    }
    return false;
}

static inline bool perf_read_live_center(float *ox, float *oy, float *oz) {
    if (__builtin_expect(!__atomic_load_n(&s_st.has_live_center, __ATOMIC_RELAXED), 0)) {
        return false;
    }
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
    if (__builtin_expect(wiiu_current_core() == 1 &&
                         __atomic_load_n(&s_center_non_c1_writer, __ATOMIC_RELAXED) == 0u, 1)) {
        *ox = s_st.live_center_x;
        *oy = s_st.live_center_y;
        *oz = s_st.live_center_z;
        return true;
    }
#endif
    return perf_read_live_center_seqlock(ox, oy, oz);
}

// Read live WorldCurve->z_off ([h78 + 0x38]) and WorldCurve->blend ([h78 + 0x3c]) via GOT 0x042d0780.
// Returns true iff the WorldCurve pointer chain is readable (h78==0 => flat world: exact z_off=0, blend=0).
static bool perf_read_world_curve(const uint8_t *m, float *out_zoff, float *out_blend) {
    *out_zoff  = 0.0f;
    *out_blend = 0.0f;
    if (!m || !perf_va_ok(ACNH_PERF_FRUSTUM_GOT_VA, 8ull)) return false;
    uint64_t slot = le_ld64(m + (uint32_t)ACNH_PERF_FRUSTUM_GOT_VA);
    if (!perf_va_ok(slot, 8ull)) return false;
    uint64_t mgr = le_ld64(m + (uint32_t)slot);
    if (!perf_va_ok(mgr, 0x80ull)) return false;
    uint64_t h78 = le_ld64(m + (uint32_t)mgr + 0x78u);
    if (h78 == 0ull) {
        return true;
    }
    if (!perf_va_ok(h78, 0x40ull)) return false;
    float zoff  = le_ldf32(m + (uint32_t)h78 + 0x38u);
    float blend = le_ldf32(m + (uint32_t)h78 + 0x3cu);
    if (!isfinite(zoff) || !isfinite(blend)) return false;
    *out_zoff  = zoff;
    *out_blend = blend;
    return true;
}

// Sync Core-1 Wave B2 shadow caches against combined scene + heap-destroy epoch (zero cross-core memset races).
static void perf_shadow_b2_sync_epoch(void) {
    uint32_t ep = perf_combined_scene_epoch();
    if (s_st.shd_b2_epoch != ep) {
        s_st.shd_b2_epoch             = ep;
        s_st.shd_casc_arr             = 0ull;
        s_st.shd_n_casc               = 0u;
        s_st.shd_frame_mode           = ACNH_SHD_MODE_FULL;
        s_st.shd_mode_eval_valid      = false;
        s_st.shd_retain_next_frame    = false;
        s_st.shd_retained_resident    = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,    __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_preeval_skip,       0u,    __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_preeval_valid,      false, __ATOMIC_RELAXED);
        s_st.has_c1_anchor            = false;
        s_st.shd_strict_static_streak = 0u;
        s_st.shd_has_prev_strict_cam  = false;
        s_st.shd_has_prev_wc          = false;
        s_st.shd_has_prev_center      = false;
        s_st.last_c1_run_cur_frame    = UINT64_MAX;
        for (uint32_t i = 0u; i < ACNH_SHD_MAX_CASC; i++) {
            s_st.shd_casc_cache[i].valid      = false;
            s_st.shd_casc_cache[i].has_margin = false;
        }
        perf_recompute_fast_flags();
    }
}

// Verify that `ds_obj` has a resident, already-published multi/single-slice depth buffer in MEM1:
//   - [ds + 0x3c8] != 1 (not immediate-free mode)
//   - [ds + 0xf61] == 0 (no pending RT reallocation inside 0x02a6de00 @ 0x02a6de54)
//   - [ds + 0x558] != 0 (depth buffer allocated)
//   - [ds + 0x550] == ds_obj + 0x560 (depth texture already published by 0x02a6e100 @ 0x02a6e144)
//   - 1 <= n_casc <= ACNH_SHD_MAX_CASC and valid casc_arr
static bool perf_shadow_ds_resident(const uint8_t *m, uint64_t ds_obj,
                                    uint64_t *out_casc_arr, uint32_t *out_n_casc) {
    if (!m || !perf_va_ok(ds_obj, 0xfe8ull)) return false;
    uint32_t ds32 = (uint32_t)ds_obj;
    if (le_ld8(m + ds32 + 0x3c8u) == 1u) return false;
    if (le_ld8(m + ds32 + 0xf61u) != 0u) return false;
    if (le_ld64(m + ds32 + 0x558u) == 0ull) return false;
    if (le_ld64(m + ds32 + 0x550u) != (ds_obj + 0x560ull)) return false;
    int32_t c_num = (int32_t)le_ld32(m + ds32 + 0x238u);
    int32_t c_cap = (int32_t)le_ld32(m + ds32 + 0x370u);
    if (c_num < 1) c_num = 1;
    int32_t n_casc = (c_num < c_cap) ? c_num : c_cap;
    if (n_casc < 1 || n_casc > (int32_t)ACNH_SHD_MAX_CASC) return false;
    uint64_t casc_arr = le_ld64(m + ds32 + 0x378u);
    if (!perf_va_ok(casc_arr, (uint64_t)n_casc * 0x5d0ull)) return false;
    if (out_casc_arr) *out_casc_arr = casc_arr;
    if (out_n_casc)   *out_n_casc   = (uint32_t)n_casc;
    return true;
}

// Wave B2 L4: Disjoint frame % 3 phase-stagger predicate (EnvMap=0, WorldAoMap=1, Cascade1=2)
// with anti-starvation ceiling so heavy secondary passes NEVER stack on the same frame and NEVER starve.
static inline bool perf_phase_stagger_active(void) {
    return s_cfg.enabled &&
           s_cfg.enable_phase_stagger &&
           s_st.warmup_remaining == 0u &&
           s_st.last_frame_draws >= s_cfg.island_draw_threshold &&
           !perf_cam_cut_active();
}

static inline bool perf_phase_stagger_defer(uint64_t fc, uint32_t my_slot,
                                            uint64_t elapsed, uint32_t base_interval,
                                            bool peer_ran_this_frame) {
    if (!perf_phase_stagger_active()) {
        return false;
    }
    uint64_t starve_limit = (uint64_t)base_interval + 4ull;
    if (elapsed >= starve_limit) {
        if (peer_ran_this_frame && elapsed < starve_limit + 2ull) {
            return true;
        }
        return false;
    }
    if ((uint32_t)(fc % 3ull) != my_slot || peer_ran_this_frame) {
        return true;
    }
    return false;
}

static inline bool perf_shadow_l2_island_eligible(void) {
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool dense_draws  = __atomic_load_n(&s_st.dense_draws_latched,  __ATOMIC_RELAXED);
    return dense_island ||
           (dense_draws && s_st.draws_ema >= 1350.0f) ||
           (perf_effective_draws() >= s_cfg.island_draw_threshold && s_st.pressure >= 0.45f);
}

// Wave N + Wave W4.8 Opt 3 T1-4B: Single-cascade L3 stationary cadence
// (5 Hz @ gov>=3, 7.5 Hz @ gov==2, 15 Hz otherwise — including indoor_pressure_latched!)
static inline uint64_t perf_shadow_l3_cadence(uint32_t n_casc) {
    if (n_casc == 1u) {
        uint32_t gov = perf_cpu_gov_level();
        if (gov >= 3u) return 6ull;
        if (gov == 2u) return 4ull;
    }
    return 2ull;
}

// Wave N: Single-cascade L2-1C moving cadence (10 Hz @ dense_island && gov>=2, 15 Hz otherwise)
static inline uint64_t perf_shadow_c0_cadence(void) {
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    return (dense_island && perf_cpu_gov_level() >= 2u) ? 3ull : 2ull;
}

static inline float perf_vec3_dist(float ax, float ay, float az, float bx, float by, float bz) {
    float dx = ax - bx, dy = ay - by, dz = az - bz;
    return perf_sqrtf((dx * dx) + (dy * dy) + (dz * dz));
}

static inline float perf_vec3_dot(const float a[3], const float b[3]) {
    return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]);
}

// Core-1 Wave B2 shadow mode evaluator (used when legacy gate_depth_shadow == false).
// Decides ACNH_SHD_MODE_FULL, ACNH_SHD_MODE_C0_ONLY (L2), or ACNH_SHD_MODE_STATIC_SKIP (L3)
// atomically once per Core-1 frame, with strict zero-twitch invalidation.
static uint32_t perf_shadow_eval_wave_b2(const uint8_t *m, uint64_t ds_obj, uint64_t fc,
                                         const uint8_t cur_mtx[64], bool has_mtx) {
    perf_shadow_b2_sync_epoch();
    if (s_st.shd_mode_eval_valid && s_st.shd_mode_eval_frame == fc) {
        return s_st.shd_frame_mode;
    }

    s_st.shd_mode_eval_valid = true;
    s_st.shd_mode_eval_frame = fc;
    s_st.shd_frame_mode      = ACNH_SHD_MODE_FULL;

    uint64_t casc_arr = 0ull;
    uint32_t n_casc   = 0u;
    bool resident = perf_shadow_ds_resident(m, ds_obj, &casc_arr, &n_casc);
    if (resident) {
        s_st.shd_casc_arr = casc_arr;
        s_st.shd_n_casc   = n_casc;
    } else if (m && perf_va_ok(ds_obj, 0x380ull)) {
        // Still read casc_arr & n_casc when [ds+0x558]==0 (freed at end of a skipped frame)
        // so strict-static streak tracking stays continuous across 15Hz/10Hz render-skip cycles.
        uint32_t ds32  = (uint32_t)ds_obj;
        int32_t  c_num = (int32_t)le_ld32(m + ds32 + 0x238u);
        int32_t  c_cap = (int32_t)le_ld32(m + ds32 + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t  nc    = (c_num < c_cap) ? c_num : c_cap;
        uint64_t ca    = le_ld64(m + ds32 + 0x378u);
        if (nc >= 1 && nc <= (int32_t)ACNH_SHD_MAX_CASC &&
            perf_va_ok(ca, (uint64_t)nc * 0x5d0ull)) {
            casc_arr          = ca;
            n_casc            = (uint32_t)nc;
            s_st.shd_casc_arr = casc_arr;
            s_st.shd_n_casc   = n_casc;
        }
    }

    float cur_zoff = 0.0f, cur_blend = 0.0f;
    bool has_wc = perf_read_world_curve(m, &cur_zoff, &cur_blend);

    PerfLiveCamSnap cam;
    memset(&cam, 0, sizeof cam);
    bool has_cam = perf_read_live_camera(&cam);

    float ctr_x = 0.0f, ctr_y = 0.0f, ctr_z = 0.0f;
    bool has_ctr = perf_read_live_center(&ctr_x, &ctr_y, &ctr_z);

    // Detect camera cut & strict frame-to-frame stationarity (< 1e-4 across cam, mtx, WorldCurve, sun, player)
    float mtx_diff = 0.0f;
    bool camera_cut = false;
    if (has_mtx && s_st.has_prev_shadow_mtx) {
        mtx_diff = perf_mtx16_max_diff(cur_mtx, s_st.prev_shadow_mtx);
        if (mtx_diff > s_cfg.shadow_cut_threshold) {
            camera_cut = true;
            s_stats.shadow_camera_cuts++;
        }
    }
    if (has_cam && (cam.cut_cooldown > 0u || cam.move_dist > 2.5f)) {
        camera_cut = true;
    }

    bool strict_static = false;
    if (!camera_cut && casc_arr != 0ull && has_wc && has_cam && has_mtx &&
        s_st.has_prev_shadow_mtx && s_st.shd_has_prev_strict_cam && s_st.shd_has_prev_wc &&
        cam.move_dist < 5e-4f && mtx_diff < 5e-4f &&
        fabsf(cur_zoff - s_st.shd_prev_zoff) < 1e-4f &&
        fabsf(cur_blend - s_st.shd_prev_blend) < 1e-4f) {
        bool cam_eq =
            fabsf(cam.eye_x - s_st.shd_prev_eye[0]) < 5e-4f &&
            fabsf(cam.eye_y - s_st.shd_prev_eye[1]) < 5e-4f &&
            fabsf(cam.eye_z - s_st.shd_prev_eye[2]) < 5e-4f &&
            fabsf(cam.at_x  - s_st.shd_prev_at[0])  < 5e-4f &&
            fabsf(cam.at_y  - s_st.shd_prev_at[1])  < 5e-4f &&
            fabsf(cam.at_z  - s_st.shd_prev_at[2])  < 5e-4f;
        for (uint32_t k = 0u; cam_eq && k < 4u; k++) {
            if (fabsf(cam.r0[k] - s_st.shd_prev_r0[k]) >= 5e-4f ||
                fabsf(cam.r1[k] - s_st.shd_prev_r1[k]) >= 5e-4f ||
                fabsf(cam.r2[k] - s_st.shd_prev_r2[k]) >= 5e-4f) {
                cam_eq = false;
            }
        }
        bool ctr_eq = true;
        if (has_ctr) {
            if (!s_st.shd_has_prev_center ||
                fabsf(ctr_x - s_st.shd_prev_center[0]) >= 1e-4f ||
                fabsf(ctr_y - s_st.shd_prev_center[1]) >= 1e-4f ||
                fabsf(ctr_z - s_st.shd_prev_center[2]) >= 1e-4f) {
                ctr_eq = false;
            }
        }
        // ACNH's real-time sun rotates continuously each frame (~1e-5 rad/f), shifting V_light's
        // translation column (~500..1000 * dtheta) by ~1e-3..1e-2 even while camera/player/WorldCurve
        // are 100% frozen. Allow <2e-3 on rotation entries and <0.15u (<0.35 texel over 5f) on
        // translation; L3 locks M_shd identically to the cached shadow map so visual twitch is 0.000 px.
        bool sun_eq = s_st.shd_casc_cache[0].valid;
        if (sun_eq) {
            uint32_t c0 = (uint32_t)casc_arr;
            for (uint32_t k = 0u; k < 12u; k++) {
                float v = le_ldf32(m + c0 + 0x150u + (k << 2));
                float tol = ((k & 3u) == 3u) ? 0.15f : 2e-3f;
                if (!isfinite(v) || fabsf(v - s_st.shd_casc_cache[0].v_light[k]) >= tol) {
                    sun_eq = false;
                    break;
                }
            }
        }
        strict_static = cam_eq && ctr_eq && sun_eq;
    }

    if (strict_static) {
        if (s_st.shd_strict_static_streak < 1000u) s_st.shd_strict_static_streak++;
    } else {
        s_st.shd_strict_static_streak = 0u;
    }

    // Update strict-static previous-frame snapshots
    if (has_cam) {
        s_st.shd_prev_eye[0] = cam.eye_x; s_st.shd_prev_eye[1] = cam.eye_y; s_st.shd_prev_eye[2] = cam.eye_z;
        s_st.shd_prev_at[0]  = cam.at_x;  s_st.shd_prev_at[1]  = cam.at_y;  s_st.shd_prev_at[2]  = cam.at_z;
        for (uint32_t k = 0u; k < 4u; k++) {
            s_st.shd_prev_r0[k] = cam.r0[k];
            s_st.shd_prev_r1[k] = cam.r1[k];
            s_st.shd_prev_r2[k] = cam.r2[k];
        }
        s_st.shd_has_prev_strict_cam = true;
    }
    if (has_wc) {
        s_st.shd_prev_zoff   = cur_zoff;
        s_st.shd_prev_blend  = cur_blend;
        s_st.shd_has_prev_wc = true;
    }
    if (has_ctr) {
        s_st.shd_prev_center[0] = ctr_x;
        s_st.shd_prev_center[1] = ctr_y;
        s_st.shd_prev_center[2] = ctr_z;
        s_st.shd_has_prev_center = true;
    }

    if (camera_cut || !resident || !has_wc || !has_cam) {
        if (camera_cut) {
            s_st.has_c1_anchor         = false;
            s_st.shd_retain_next_frame = false;
            s_st.shd_retained_resident = false;
            for (uint32_t i = 0u; i < ACNH_SHD_MAX_CASC; i++) {
                s_st.shd_casc_cache[i].valid      = false;
                s_st.shd_casc_cache[i].has_margin = false;
            }
        }
        if (has_mtx) {
            memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
            s_st.has_prev_shadow_mtx = true;
        }
        return ACNH_SHD_MODE_FULL;
    }

    // ---- L3: Strict Stationary Shadow Cache (opt-in via shadow_static_cache=1; NEVER indoors!) ----
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool l3_eligible  = s_cfg.enable_shadow_static_cache &&
                        dense_island && perf_effective_draws() >= 600u &&
                        (s_st.pressure >= 0.55f || perf_cpu_gov_level() >= 2u);
    if (l3_eligible && s_st.shd_strict_static_streak >= 6u) {
        bool all_cached = true;
        for (uint32_t ci = 0u; ci < n_casc; ci++) {
            if (!s_st.shd_casc_cache[ci].valid ||
                fabsf(cur_blend - s_st.shd_casc_cache[ci].blend) >= 1e-4f ||
                fabsf(cur_zoff  - s_st.shd_casc_cache[ci].zoff)  > 4.0f) {
                all_cached = false;
                break;
            }
        }
        if (all_cached && fabsf(cur_zoff - s_st.shd_casc_cache[0].zoff) < 1e-4f) {
            uint64_t l3_cadence  = perf_shadow_l3_cadence(n_casc);
            uint64_t shd_elapsed = (fc >= s_st.last_shadow_draw_frame)
                                   ? (fc - s_st.last_shadow_draw_frame) : l3_cadence;
            if (shd_elapsed < l3_cadence) {
                s_st.shd_frame_mode = ACNH_SHD_MODE_STATIC_SKIP;
                return ACNH_SHD_MODE_STATIC_SKIP;
            }
        }
    }

    // ---- L2-1C: Zero-Twitch Single-Cascade (n_casc == 1) 15 Hz Moving Cache w/ 0-ULP z_off comp ----
    if (s_cfg.enable_shadow_zoff_comp && n_casc == 1u && perf_shadow_l2_island_eligible()) {
        const PerfShadowCascCache *cc = &s_st.shd_casc_cache[0];
        bool c0_valid    = s_st.has_c1_anchor && cc->valid && cc->has_margin;
        bool invalidated = false;
        if (c0_valid) {
            if (fabsf(cur_blend - cc->blend) > 1e-4f ||
                fabsf(cur_zoff  - cc->zoff)  > 4.0f) {
                c0_valid    = false;
                invalidated = true;
            }
        }
        if (c0_valid) {
            float d0 = perf_vec3_dot(cam.r0, s_st.c1_anchor_r0);
            float d1 = perf_vec3_dot(cam.r1, s_st.c1_anchor_r1);
            float d2 = perf_vec3_dot(cam.r2, s_st.c1_anchor_r2);
            float max_drift = 0.04f * cc->diag;
            if (max_drift > 3.0f) max_drift = 3.0f;
            float eye_drift = perf_vec3_dist(cam.eye_x, cam.eye_y, cam.eye_z,
                                             s_st.c1_anchor_eye[0], s_st.c1_anchor_eye[1], s_st.c1_anchor_eye[2]);
            float at_drift  = perf_vec3_dist(cam.at_x, cam.at_y, cam.at_z,
                                             s_st.c1_anchor_at[0], s_st.c1_anchor_at[1], s_st.c1_anchor_at[2]);
            if (d0 < 0.9999f || d1 < 0.9999f || d2 < 0.9999f ||
                eye_drift > max_drift || at_drift > max_drift) {
                c0_valid    = false;
                invalidated = true;
            }
        }
        if (c0_valid && has_mtx && s_st.has_prev_shadow_mtx) {
            // Wave H: Verify incoming projection row 0 unchanged (< 1e-4) before L2-1C calc skip!
            for (uint32_t k = 12u; k < 16u; k++) {
                float a = le_ldf32(cur_mtx + (k << 2));
                float b = le_ldf32(s_st.prev_shadow_mtx + (k << 2));
                if (!isfinite(a) || !isfinite(b) || fabsf(a - b) > 1e-4f) {
                    c0_valid    = false;
                    invalidated = true;
                    break;
                }
            }
        }
        if (invalidated) {
            s_stats.shadow_c1_invalidations++;
        }
        if (c0_valid) {
            uint64_t c0_cadence  = perf_shadow_c0_cadence();
            uint64_t shd_elapsed = (fc >= s_st.last_shadow_draw_frame)
                                   ? (fc - s_st.last_shadow_draw_frame) : c0_cadence;
            if (shd_elapsed < c0_cadence) {
                if (has_mtx) {
                    memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
                    s_st.has_prev_shadow_mtx = true;
                }
                s_st.shd_frame_mode = ACNH_SHD_MODE_C0_CACHED;
                return ACNH_SHD_MODE_C0_CACHED;
            }
        }
    }

    // ---- L2: Zero-Twitch Split-Cascade (C0 ALWAYS 30 Hz, C1+ cached w/ 0-ULP WorldCurve->z_off comp) ----
    if (s_cfg.enable_shadow_zoff_comp && n_casc >= 2u && perf_shadow_l2_island_eligible()) {
        bool c1_valid = s_st.has_c1_anchor;
        bool invalidated = false;
        for (uint32_t ci = 1u; c1_valid && ci < n_casc; ci++) {
            const PerfShadowCascCache *cc = &s_st.shd_casc_cache[ci];
            if (!cc->valid || !cc->has_margin) {
                c1_valid = false;
                break;
            }
            if (fabsf(cur_blend - cc->blend) > 1e-4f ||
                fabsf(cur_zoff  - cc->zoff)  > 4.0f) {
                c1_valid    = false;
                invalidated = true;
                break;
            }
        }
        if (c1_valid) {
            // Instant invalidation on camera rotation (dot < 0.9999) or translation beyond guard margin
            float d0 = perf_vec3_dot(cam.r0, s_st.c1_anchor_r0);
            float d1 = perf_vec3_dot(cam.r1, s_st.c1_anchor_r1);
            float d2 = perf_vec3_dot(cam.r2, s_st.c1_anchor_r2);
            float max_drift = 0.04f * s_st.shd_casc_cache[1].diag;
            if (max_drift > 2.0f) max_drift = 2.0f;
            float eye_drift = perf_vec3_dist(cam.eye_x, cam.eye_y, cam.eye_z,
                                             s_st.c1_anchor_eye[0], s_st.c1_anchor_eye[1], s_st.c1_anchor_eye[2]);
            float at_drift  = perf_vec3_dist(cam.at_x, cam.at_y, cam.at_z,
                                             s_st.c1_anchor_at[0], s_st.c1_anchor_at[1], s_st.c1_anchor_at[2]);
            if (d0 < 0.9999f || d1 < 0.9999f || d2 < 0.9999f ||
                eye_drift > max_drift || at_drift > max_drift) {
                c1_valid    = false;
                invalidated = true;
            }
        }
        if (invalidated) {
            s_stats.shadow_c1_invalidations++;
        }
        if (c1_valid) {
            uint64_t ext_fc     = (uint64_t)perf_cur_frame();
            uint64_t c1_elapsed = (fc >= s_st.last_c1_draw_frame) ? (fc - s_st.last_c1_draw_frame) : 3ull;
            bool peer_ran       = (s_st.last_envmap_run_cur_frame == ext_fc) ||
                                  (s_st.last_worldao_run_cur_frame == ext_fc);
            bool need_c1_refresh = (c1_elapsed >= 3ull);
            if (need_c1_refresh &&
                perf_phase_stagger_defer(ext_fc, ACNH_PHASE_SLOT_CASC1, c1_elapsed, 3u, peer_ran)) {
                need_c1_refresh = false;
                s_stats.phase_stagger_defers++;
            }
            if (!need_c1_refresh) {
                if (has_mtx) {
                    memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
                    s_st.has_prev_shadow_mtx = true;
                }
                s_st.shd_frame_mode = ACNH_SHD_MODE_C0_ONLY;
                return ACNH_SHD_MODE_C0_ONLY;
            }
        }
    }

    if (has_mtx) {
        memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
        s_st.has_prev_shadow_mtx = true;
    }
    s_st.shd_frame_mode = ACNH_SHD_MODE_FULL;
    return ACNH_SHD_MODE_FULL;
}

// Execute ONLY Cascade 0 of 0x02aa1200 (agl::DepthShadow::draw) directly via guest_call without
// mutating [ds_obj + 0x238] (100% thread-safe with Core 0/2 workers reading [ds_obj + 0x238]!).
// Exact disassembly match to 0x02aa1228..0x02aa12bc:
//   [frame+0x08] = ci (0u), [frame+0x10] = ds_obj, [frame+0x18] = cmd_buf
//   0x02a6de00(ds+0x380, cmd, 0, casc0+0x5c0, casc0+0x5c8, 1)
//   if ([ds+0xfe0]) [[ds+0xfe0]->vtbl+0]([ds+0xfe0], frame+0x08)
//   0x02a6e100(ds+0x380, cmd, 0)
static bool perf_shadow_draw_c0_only(Cpu *c, uint64_t ds_obj) {
    uint64_t casc_arr = 0ull;
    uint32_t n_casc   = 0u;
    if (!perf_shadow_ds_resident(c->mem, ds_obj, &casc_arr, &n_casc)) {
        return false;
    }
    uint64_t saved_sp = c->sp;
    uint64_t saved_x0 = c->x[0];
    uint64_t saved_x1 = c->x[1];
    if (saved_sp < 0x40ull) {
        return false;
    }
    uint64_t frame64 = saved_sp - 0x40ull;
    if (!perf_va_ok(frame64, 0x40ull)) {
        return false;
    }

    uint8_t *m       = c->mem;
    uint32_t ds32    = (uint32_t)ds_obj;
    uint32_t frame   = (uint32_t)frame64;
    uint64_t cmd_buf = saved_x1;
    uint64_t rt_obj  = ds_obj + 0x380ull;
    uint64_t casc0   = casc_arr;

    le_st32(m + frame + 0x08u, 0u);
    le_st32(m + frame + 0x0cu, 0u);
    le_st64(m + frame + 0x10u, ds_obj);
    le_st64(m + frame + 0x18u, cmd_buf);
    c->sp = frame64;

    // 1. Bind & clear slice 0 only (leaves slice 1 intact in persistent MEM1!)
    c->x[0] = rt_obj;
    c->x[1] = cmd_buf;
    c->x[2] = 0ull;
    c->x[3] = casc0 + 0x5c0ull;
    c->x[4] = casc0 + 0x5c8ull;
    c->x[5] = 1ull;
    guest_call(c, ACNH_PERF_VA_DEPTH_SHADOW_BIND);

    // 2. Invoke DepthShadow draw delegate for ci = 0
    uint64_t deleg = le_ld64(m + ds32 + 0xfe0u);
    if (deleg != 0ull && perf_va_ok(deleg, 8ull)) {
        uint64_t vtbl = le_ld64(m + (uint32_t)deleg);
        if (perf_va_ok(vtbl, 8ull)) {
            uint64_t vfn0 = le_ld64(m + (uint32_t)vtbl);
            if (vfn0 != 0ull) {
                c->x[0] = deleg;
                c->x[1] = frame64 + 0x08ull;
                guest_call(c, vfn0);
            }
        }
    }

    // 3. Flush/unbind slice 0 (does not clobber already-published [ds+0x550] = ds+0x560)
    c->x[0] = rt_obj;
    c->x[1] = cmd_buf;
    c->x[2] = 0ull;
    guest_call(c, ACNH_PERF_VA_DEPTH_SHADOW_UNBIND);

    c->sp   = saved_sp;
    c->x[0] = saved_x0;
    c->x[1] = saved_x1;
    return true;
}

static inline void perf_call_orig_shadow_crop(Cpu *c) {
#ifndef ACNH_PERF_HOOKS_STANDALONE
    hle_game_02aa3570(c);
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_CROP);
    if (orig) orig(c);
#endif
}

// Wave B2 L2/L3: 0x02aa3570 (agl::DepthShadow::calcCropMatrix) wrapper.
// Only intercepts the final receiver-matrix build callsite inside 0x02aa44d0 (LR == 0x02aa4928),
// right before 0x02aa4928..0x02aa49f4 multiplies Bias * [casc+0x2a0] * [casc+0x150] -> [casc+0x2e0].
//   - On C1 render frames (when L2 eligible): temporarily scales [casc+0x124] by 1.15f for a
//     texel-snapped +15% margin, sets full scissor {0,0,1,1}, and snapshots (V_0, P_0, zoff_0, blend_0).
//   - On L2 C1 cached frames: writes exact 0-ULP V_comp = V_0 * Translate(0, 0, b_0*z_off_0 - b_t*z_off_t)
//     and cached P_0, so ALL receivers (forward/ShadowMask/volumetric) get exact 0-ULP M_shd!
//   - On L3 / legacy skipped frames: restores locked (V_0, P_0) for all cascades so empty AABBs in
//     0x02aa44d0 NEVER corrupt M_shd!
void acnh_perf_gate_shadow_crop(Cpu *c) {
    perf_ensure_init();
    if (!s_cfg.enabled || c->x[30] != ACNH_PERF_VA_DEPTH_SHADOW_CROP_LR ||
        s_st.last_shadow_obj == 0ull) {
        perf_call_orig_shadow_crop(c);
        return;
    }

    perf_shadow_b2_sync_epoch();
    uint64_t casc_va  = c->x[0];
    uint64_t casc_arr = s_st.shd_casc_arr;
    uint32_t n_casc   = s_st.shd_n_casc;
    if (casc_arr == 0ull || n_casc == 0u || n_casc > ACNH_SHD_MAX_CASC ||
        casc_va < casc_arr) {
        perf_call_orig_shadow_crop(c);
        return;
    }
    uint64_t off = casc_va - casc_arr;
    if (off >= (uint64_t)n_casc * 0x5d0ull || (off % 0x5d0ull) != 0ull ||
        !perf_va_ok(casc_va, 0x5d0ull)) {
        perf_call_orig_shadow_crop(c);
        return;
    }

    uint32_t ci     = (uint32_t)(off / 0x5d0ull);
    uint8_t *m      = c->mem;
    uint32_t casc32 = (uint32_t)casc_va;
    uint32_t w2     = (uint32_t)c->x[2];

    float cur_zoff = 0.0f, cur_blend = 0.0f;
    bool has_wc = perf_read_world_curve(m, &cur_zoff, &cur_blend);

    // Case 1: Legacy opt-in shadow skip OR Wave B2 L3 strict stationary skip -> lock M_shd for all cascades
    bool is_static_skip = (!s_cfg.gate_depth_shadow && s_st.shd_mode_eval_valid &&
                           s_st.shd_frame_mode == ACNH_SHD_MODE_STATIC_SKIP);
    bool is_legacy_skip = (s_cfg.gate_depth_shadow && s_st.shadow_skip_active);
    if (is_static_skip || is_legacy_skip) {
        PerfShadowCascCache *cc = &s_st.shd_casc_cache[ci];
        bool ok = cc->valid && has_wc &&
                  fabsf(cur_blend - cc->blend) <= 1e-4f &&
                  fabsf(cur_zoff  - cc->zoff)  <= 4.0f;
        if (ok) {
            float dz = (cc->blend * cc->zoff) - (cur_blend * cur_zoff);
            for (uint32_t r = 0u; r < 3u; r++) {
                float v0 = cc->v_light[r * 4u + 0u];
                float v1 = cc->v_light[r * 4u + 1u];
                float v2 = cc->v_light[r * 4u + 2u];
                float v3 = cc->v_light[r * 4u + 3u] + (v2 * dz);
                uint32_t ro = r << 4;
                le_stf32(m + casc32 + 0x150u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x150u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x150u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x150u + ro + 12u, v3);
                le_stf32(m + casc32 + 0x270u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x270u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x270u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x270u + ro + 12u, v3);
            }
            for (uint32_t k = 0u; k < 16u; k++) {
                le_stf32(m + casc32 + 0x2a0u + (k << 2), cc->p_light[k]);
            }
            le_stf32(m + casc32 + 0x5c0u, 0.0f);
            le_stf32(m + casc32 + 0x5c4u, 0.0f);
            le_stf32(m + casc32 + 0x5c8u, 1.0f);
            le_stf32(m + casc32 + 0x5ccu, 1.0f);
            return;
        }
        if (is_static_skip) {
            s_st.shd_frame_mode     = ACNH_SHD_MODE_FULL;
            s_st.shadow_skip_active = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 0u, __ATOMIC_RELAXED);
            cc->valid               = false;
            perf_recompute_fast_flags();
        }
    }

    // Case 2: Wave B2 L2 split-cascade cached C1+ -> exact 0-ULP WorldCurve->z_off compensation
    if (!s_cfg.gate_depth_shadow && ci >= 1u && s_st.shd_mode_eval_valid &&
        s_st.shd_frame_mode == ACNH_SHD_MODE_C0_ONLY) {
        PerfShadowCascCache *cc = &s_st.shd_casc_cache[ci];
        float cur_diag = le_ldf32(m + casc32 + 0x124u);
        bool ok = cc->valid && cc->has_margin && has_wc &&
                  fabsf(cur_blend - cc->blend) <= 1e-4f &&
                  fabsf(cur_zoff  - cc->zoff)  <= 4.0f &&
                  isfinite(cur_diag) && cc->diag > 1.0f &&
                  fabsf(cur_diag - cc->diag) <= (0.01f * cc->diag);
        if (ok) {
            // Re-verify live sun orientation (rotation 3x3 of [casc + 0x150]) unchanged < 1e-4
            for (uint32_t r = 0u; ok && r < 3u; r++) {
                for (uint32_t col = 0u; col < 3u; col++) {
                    float lv = le_ldf32(m + casc32 + 0x150u + (r << 4) + (col << 2));
                    if (!isfinite(lv) || fabsf(lv - cc->v_light[r * 4u + col]) > 1e-4f) {
                        ok = false;
                        break;
                    }
                }
            }
        }
        if (ok) {
            float dz = (cc->blend * cc->zoff) - (cur_blend * cur_zoff);
            for (uint32_t r = 0u; r < 3u; r++) {
                float v0 = cc->v_light[r * 4u + 0u];
                float v1 = cc->v_light[r * 4u + 1u];
                float v2 = cc->v_light[r * 4u + 2u];
                float v3 = cc->v_light[r * 4u + 3u] + (v2 * dz);
                uint32_t ro = r << 4;
                le_stf32(m + casc32 + 0x150u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x150u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x150u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x150u + ro + 12u, v3);
                le_stf32(m + casc32 + 0x270u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x270u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x270u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x270u + ro + 12u, v3);
            }
            for (uint32_t k = 0u; k < 16u; k++) {
                le_stf32(m + casc32 + 0x2a0u + (k << 2), cc->p_light[k]);
            }
            le_stf32(m + casc32 + 0x5c0u, 0.0f);
            le_stf32(m + casc32 + 0x5c4u, 0.0f);
            le_stf32(m + casc32 + 0x5c8u, 1.0f);
            le_stf32(m + casc32 + 0x5ccu, 1.0f);
            return;
        }
        // Any re-verification mismatch -> atomically demote to FULL BEFORE DepthShadow::draw!
        s_stats.shadow_c1_invalidations++;
        s_st.shd_frame_mode = ACNH_SHD_MODE_FULL;
        cc->valid           = false;
        cc->has_margin      = false;
    }

    // Case 2b: Wave B2 L2-1C single-cascade cached C0 -> exact 0-ULP WorldCurve->z_off compensation
    if (!s_cfg.gate_depth_shadow && ci == 0u && s_st.shd_mode_eval_valid &&
        s_st.shd_frame_mode == ACNH_SHD_MODE_C0_CACHED) {
        PerfShadowCascCache *cc = &s_st.shd_casc_cache[0];
        float cur_diag = le_ldf32(m + casc32 + 0x124u);
        bool ok = cc->valid && cc->has_margin && has_wc &&
                  fabsf(cur_blend - cc->blend) <= 1e-4f &&
                  fabsf(cur_zoff  - cc->zoff)  <= 4.0f &&
                  isfinite(cur_diag) && cc->diag > 1.0f &&
                  fabsf(cur_diag - cc->diag) <= (0.02f * cc->diag);
        if (ok) {
            for (uint32_t r = 0u; ok && r < 3u; r++) {
                for (uint32_t col = 0u; col < 3u; col++) {
                    float lv = le_ldf32(m + casc32 + 0x150u + (r << 4) + (col << 2));
                    if (!isfinite(lv) || fabsf(lv - cc->v_light[r * 4u + col]) > 2e-3f) {
                        ok = false;
                        break;
                    }
                }
            }
        }
        if (ok) {
            float dz = (cc->blend * cc->zoff) - (cur_blend * cur_zoff);
            for (uint32_t r = 0u; r < 3u; r++) {
                float v0 = cc->v_light[r * 4u + 0u];
                float v1 = cc->v_light[r * 4u + 1u];
                float v2 = cc->v_light[r * 4u + 2u];
                float v3 = cc->v_light[r * 4u + 3u] + (v2 * dz);
                uint32_t ro = r << 4;
                le_stf32(m + casc32 + 0x150u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x150u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x150u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x150u + ro + 12u, v3);
                le_stf32(m + casc32 + 0x270u + ro + 0u,  v0);
                le_stf32(m + casc32 + 0x270u + ro + 4u,  v1);
                le_stf32(m + casc32 + 0x270u + ro + 8u,  v2);
                le_stf32(m + casc32 + 0x270u + ro + 12u, v3);
            }
            for (uint32_t k = 0u; k < 16u; k++) {
                le_stf32(m + casc32 + 0x2a0u + (k << 2), cc->p_light[k]);
            }
            le_stf32(m + casc32 + 0x5c0u, 0.0f);
            le_stf32(m + casc32 + 0x5c4u, 0.0f);
            le_stf32(m + casc32 + 0x5c8u, 1.0f);
            le_stf32(m + casc32 + 0x5ccu, 1.0f);
            return;
        }
        // Any re-verification mismatch -> atomically demote to FULL BEFORE DepthShadow::draw!
        s_stats.shadow_c1_invalidations++;
        s_st.shd_frame_mode     = ACNH_SHD_MODE_FULL;
        s_st.shadow_skip_active = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u, __ATOMIC_RELEASE);
        cc->valid               = false;
        cc->has_margin          = false;
    }

    // Case 3: Render frame (FULL or C0 on C0_ONLY).
    //   - Multi-cascade C1+: expand by +15% margin when L2 is active.
    //   - Single-cascade C0 (n_casc==1): expand by +15% margin when moving (0% when strictly stationary!).
    //   - Wave E Fix: ACNH Island directional DepthShadow uses w2==0 (LiSPSM) or w2==1 (UniformMtx),
    //     NEVER w2==2 (spot/extra only, proven via 0x02b018dc + 0x02b2382c..0x02b23904).
    //     * w2 == 2 (requires [casc+0x5bc]!=0): pre-scale [casc+0x124] by 1.15 (texel-snapped).
    //     * w2 == 0 or 1: post-scale P_light rows 0 & 1 ([casc+0x2a0..0x2bc]) by 1/1.15
    //       (preserving z_clip & w_clip = row3*p for both ortho UniformMtx and projective LiSPSM!),
    //       guarded by a negative [casc+0x5c8] sentinel against empty-AABB early returns in 0x02aa3570.
    float orig_diag = le_ldf32(m + casc32 + 0x124u);
    bool w2_ok      = (w2 < 2u) || (w2 == 2u && le_ld8(m + casc32 + 0x5bcu) != 0u);
    bool base_l2_ok = (!s_cfg.gate_depth_shadow && s_cfg.enable_shadow_zoff_comp &&
                       s_st.warmup_remaining == 0u &&
                       perf_shadow_l2_island_eligible() &&
                       w2_ok &&
                       isfinite(orig_diag) && orig_diag > 1.0f);
    bool expand_c1 = base_l2_ok && (ci >= 1u);
    bool l3_eligible = (s_cfg.enable_shadow_static_cache &&
                        __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_ACQUIRE) &&
                        perf_effective_draws() >= 600u &&
                        (s_st.pressure >= 0.55f || perf_cpu_gov_level() >= 2u) &&
                        s_st.shd_strict_static_streak >= 6u);
    bool expand_c0 = base_l2_ok && (n_casc == 1u) && (ci == 0u) && !l3_eligible;
    bool expanded  = expand_c1 || expand_c0;
    uint32_t saved_5c8 = 0u;
    if (expanded) {
        if (w2 == 2u) {
            le_stf32(m + casc32 + 0x124u, orig_diag * 1.15f);
        } else {
            saved_5c8 = le_ld32(m + casc32 + 0x5c8u);
            le_stf32(m + casc32 + 0x5c8u, -1.0f);
        }
    }

    perf_call_orig_shadow_crop(c);

    if (expanded) {
        if (w2 == 2u) {
            le_stf32(m + casc32 + 0x124u, orig_diag);
            // Full viewport scissor so the GPU renders the entire guard margin into slice ci!
            le_stf32(m + casc32 + 0x5c0u, 0.0f);
            le_stf32(m + casc32 + 0x5c4u, 0.0f);
            le_stf32(m + casc32 + 0x5c8u, 1.0f);
            le_stf32(m + casc32 + 0x5ccu, 1.0f);
        } else {
            float post_5c8 = le_ldf32(m + casc32 + 0x5c8u);
            if (isfinite(post_5c8) && post_5c8 > 0.0f) {
                float inv_m = (1.0f / 1.15f);
                bool  p_ok  = true;
                float p_xy[8];
                for (uint32_t k = 0u; k < 8u; k++) {
                    float v = le_ldf32(m + casc32 + 0x2a0u + (k << 2));
                    if (!isfinite(v)) { p_ok = false; break; }
                    p_xy[k] = v * inv_m;
                    if (!isfinite(p_xy[k])) { p_ok = false; break; }
                }
                if (p_ok) {
                    for (uint32_t k = 0u; k < 8u; k++) {
                        le_stf32(m + casc32 + 0x2a0u + (k << 2), p_xy[k]);
                    }
                    le_stf32(m + casc32 + 0x5c0u, 0.0f);
                    le_stf32(m + casc32 + 0x5c4u, 0.0f);
                    le_stf32(m + casc32 + 0x5c8u, 1.0f);
                    le_stf32(m + casc32 + 0x5ccu, 1.0f);
                } else {
                    expanded = false;
                }
            } else {
                // Empty-AABB early return inside 0x02aa3570: restore prior scissor width & do NOT mark margin.
                le_st32(m + casc32 + 0x5c8u, saved_5c8);
                expanded = false;
            }
        }
    }

    // Snapshot rendered (V_0, P_0, diag, zoff, blend) for L2/L2-1C/L3 reuse
    PerfShadowCascCache *cc = &s_st.shd_casc_cache[ci];
    if (has_wc) {
        bool finite_ok = true;
        for (uint32_t k = 0u; k < 12u; k++) {
            float v = le_ldf32(m + casc32 + 0x150u + (k << 2));
            if (!isfinite(v)) { finite_ok = false; break; }
            cc->v_light[k] = v;
        }
        for (uint32_t k = 0u; finite_ok && k < 16u; k++) {
            float p = le_ldf32(m + casc32 + 0x2a0u + (k << 2));
            if (!isfinite(p)) { finite_ok = false; break; }
            cc->p_light[k] = p;
        }
        cc->diag       = isfinite(orig_diag) ? orig_diag : 0.0f;
        cc->zoff       = cur_zoff;
        cc->blend      = cur_blend;
        cc->has_margin = finite_ok && expanded;
        cc->valid      = finite_ok;
    } else {
        cc->valid      = false;
        cc->has_margin = false;
    }
}

void acnh_perf_gate_depth_shadow_calc(Cpu *c) {
    perf_ensure_init();
#ifdef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_CALC);
    if (!orig) return;
#else
    GuestFn orig = hle_game_02aa1380;
#endif

    uint64_t ds_obj = c->x[0];
    if (c->mem != NULL) {
        (void)perf_in_event_cutscene(c->mem);
    }
    uint32_t cur_hep = perf_scene_destroy_epoch();
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u || s_stats.shadow_runs == 0ull ||
        !__atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED) || ds_obj == 0ull ||
        ds_obj != s_st.last_shadow_obj || s_st.last_shadow_heap_epoch != cur_hep ||
        (perf_va_ok(ds_obj, 0x3d0ull) && le_ld8(c->mem + (uint32_t)ds_obj + 0x3c8u) == 1u)) {
        if (ds_obj != 0ull && ds_obj == s_st.last_shadow_obj) {
            uint32_t cf = perf_cur_frame();
            bool need_recomp = s_st.shadow_skip_active ||
                               (__atomic_load_n(&s_st.shd_preeval_skip, __ATOMIC_RELAXED) != 0u);
            s_st.shadow_skip_active    = false;
            s_st.shadow_calc_saw_frame = false;
            s_st.shd_frame_mode        = ACNH_SHD_MODE_FULL;
            s_st.shd_mode_eval_valid   = false;
            s_st.shd_retain_next_frame = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 0u, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      cf, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_preeval_skip,       0u, __ATOMIC_RELAXED);
            if (need_recomp) perf_recompute_fast_flags();
        }
        s_stats.shadow_calc_runs++;
        orig(c);
        if (ds_obj != 0ull && ds_obj == s_st.last_shadow_obj) {
            perf_publish_sun_dir_from_ds(c->mem, ds_obj);
        }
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

    // Legacy opt-in full-shadow lockstep gate (preserved 100% for opt-in configs & regression tests)
    if (s_cfg.gate_depth_shadow) {
        if (!s_cfg.gate_depth_shadow_calc) {
            uint32_t cf = perf_cur_frame();
            bool prev_sk = s_st.shadow_skip_active;
            s_st.shadow_skip_active    = false;
            s_st.shadow_calc_saw_frame = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 0u, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      cf, __ATOMIC_RELAXED);
            if (prev_sk) perf_recompute_fast_flags();
            s_stats.shadow_calc_runs++;
            orig(c);
            perf_publish_sun_dir_from_ds(c->mem, ds_obj);
            return;
        }
        uint32_t ext_fc = perf_cur_frame();
        if (!s_st.shadow_calc_saw_frame || ext_fc != s_st.shadow_calc_ext_frame) {
            s_st.shadow_local_frame++;
            s_st.shadow_calc_saw_frame = true;
            s_st.shadow_calc_ext_frame = ext_fc;
        }
        uint64_t fc = s_st.shadow_local_frame;
        if (perf_shadow_eval_frame(fc, cur_mtx, has_mtx)) {
            bool prev_sk = s_st.shadow_skip_active;
            s_st.shadow_skip_active = true;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
            if (!prev_sk) perf_recompute_fast_flags();
            s_stats.shadow_calc_skips++;
            return;
        }
        bool prev_sk = s_st.shadow_skip_active;
        s_st.shadow_skip_active = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        if (prev_sk) perf_recompute_fast_flags();
        s_stats.shadow_calc_runs++;
        orig(c);
        perf_publish_sun_dir_from_ds(c->mem, ds_obj);
        return;
    }

    // Wave B2 L2/L3 zero-twitch path (opt-in only; NEVER indoors!)
    bool b2_en = s_cfg.enable_shadow_zoff_comp || s_cfg.enable_shadow_static_cache;
    if (!b2_en) {
        uint32_t cf = perf_cur_frame();
        bool need_recomp = s_st.shadow_skip_active ||
                           (__atomic_load_n(&s_st.shd_preeval_skip, __ATOMIC_RELAXED) != 0u);
        s_st.shadow_skip_active    = false;
        s_st.shadow_calc_saw_frame = false;
        s_st.shd_frame_mode        = ACNH_SHD_MODE_FULL;
        s_st.shd_mode_eval_valid   = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      cf, __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_preeval_skip,       0u, __ATOMIC_RELAXED);
        if (need_recomp) perf_recompute_fast_flags();
        // Wave Q17: Clean DepthShadow OFF on dense outdoor Island gov>=3 (!ev || outdoor_dlg_ev) !cam_cut:
        // Skip LiSPSM DepthShadow::calc (0x02aa1380 touches ONLY ds_obj; zero effect on WorldAoMap/CloudShadow),
        // while DepthShadow::draw (0x02aa1200) still runs its ~15us clear=1 -> 1.0f white + unbind!
        if (acnh_perf_depth_shadow_clean_off_active()) {
            s_stats.shadow_calc_skips++;
            return;
        }
        s_stats.shadow_calc_runs++;
        orig(c);
        perf_publish_sun_dir_from_ds(c->mem, ds_obj);
        return;
    }

    uint32_t ext_fc = perf_cur_frame();
    if (!s_st.shadow_calc_saw_frame || ext_fc != s_st.shadow_calc_ext_frame) {
        s_st.shadow_local_frame++;
        s_st.shadow_calc_saw_frame = true;
        s_st.shadow_calc_ext_frame = ext_fc;
    }
    uint64_t fc   = s_st.shadow_local_frame;
    uint32_t mode = perf_shadow_eval_wave_b2(c->mem, ds_obj, fc, cur_mtx, has_mtx);
    if (mode == ACNH_SHD_MODE_STATIC_SKIP) {
        bool prev_sk = s_st.shadow_skip_active;
        s_st.shadow_skip_active = true;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        if (!prev_sk) perf_recompute_fast_flags();
        s_stats.shadow_calc_skips++;
        return;
    }

    if (mode == ACNH_SHD_MODE_C0_CACHED) {
        // Wave H L2-1C shadow calc parity: verify cached cascade-0 diag (<= 2%) and 3x3 sun
        // rotation (<= 2e-3f) BEFORE calling 0x02aa1380! On match, skip 0x02aa1380 in lockstep
        // with DepthShadow::draw (zero visual change: acnh_perf_gate_shadow_crop Case 2b still
        // writes exact 0-ULP WorldCurve->z_off-compensated V_comp + cached P_0 -> [casc0+0x2e0]!).
        // On mismatch, atomically demote to FULL and run 0x02aa1380 BEFORE any worker runs!
        const PerfShadowCascCache *cc = &s_st.shd_casc_cache[0];
        bool sun_ok = (s_st.shd_casc_arr != 0ull && perf_va_ok(s_st.shd_casc_arr, 0x2e0ull) &&
                       cc->valid && cc->has_margin && cc->diag > 1.0f);
        if (sun_ok) {
            uint32_t c0 = (uint32_t)s_st.shd_casc_arr;
            float cur_diag = le_ldf32(c->mem + c0 + 0x124u);
            if (!isfinite(cur_diag) || fabsf(cur_diag - cc->diag) > (0.02f * cc->diag)) {
                sun_ok = false;
            }
            for (uint32_t r = 0u; sun_ok && r < 3u; r++) {
                for (uint32_t col = 0u; col < 3u; col++) {
                    float lv = le_ldf32(c->mem + c0 + 0x150u + (r << 4) + (col << 2));
                    if (!isfinite(lv) || fabsf(lv - cc->v_light[r * 4u + col]) > 2e-3f) {
                        sun_ok = false;
                        break;
                    }
                }
            }
        }
        if (sun_ok) {
            bool prev_sk = s_st.shadow_skip_active;
            s_st.shadow_skip_active = true;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
            if (!prev_sk) perf_recompute_fast_flags();
            s_stats.shadow_calc_skips++;
        } else {
            bool need_recomp = s_st.shadow_skip_active ||
                               (__atomic_load_n(&s_st.shd_preeval_skip, __ATOMIC_RELAXED) != 0u);
            s_st.shd_frame_mode               = ACNH_SHD_MODE_FULL;
            s_st.shadow_skip_active           = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_preeval_skip,       0u,     __ATOMIC_RELAXED);
            if (need_recomp) perf_recompute_fast_flags();
            s_st.shd_casc_cache[0].valid      = false;
            s_st.shd_casc_cache[0].has_margin = false;
            s_stats.shadow_c1_invalidations++;
            s_stats.shadow_calc_runs++;
            orig(c);
            perf_publish_sun_dir_from_ds(c->mem, ds_obj);
        }
        return;
    }

    bool need_recomp = s_st.shadow_skip_active ||
                       (__atomic_load_n(&s_st.shd_preeval_skip, __ATOMIC_RELAXED) != 0u);
    s_st.shadow_skip_active = false;
    __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_preeval_skip,       0u,     __ATOMIC_RELAXED);
    if (need_recomp) perf_recompute_fast_flags();
    s_stats.shadow_calc_runs++;
    orig(c);
    perf_publish_sun_dir_from_ds(c->mem, ds_obj);
}

void acnh_perf_gate_depth_shadow(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    // Wave T A2: Call native C hle_game_02aa1200 (t53_wave_q4.c) directly so Wave Q17 clean_shadow_off
    // actually runs its ~15us clear=1 (1.0f white D16) + unbind instead of lifted f_2aa1200!
    GuestFn orig = hle_game_02aa1200;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_DRAW);
#endif
    if (!orig) return;

    uint64_t ds_obj = c->x[0];
    if (c->mem != NULL) {
        (void)perf_in_event_cutscene(c->mem);
    }
    if (!s_cfg.enabled || !is_pinned_directional_shadow_call(c, ds_obj)) {
        __atomic_store_n(&s_st.shd_ran_this_frame, 1u, __ATOMIC_RELAXED);
        s_stats.shadow_runs++;
        orig(c);
        return;
    }

    // New DepthShadow instance -> scene reload -> force full unthrottled warmup
    uint32_t shd_hep = perf_scene_destroy_epoch();
    if (s_st.last_shadow_obj != 0ull && s_st.last_shadow_heap_epoch == shd_hep &&
        s_st.last_shadow_obj != ds_obj) {
        acnh_perf_notify_scene_change();
    }
    s_st.last_shadow_obj        = ds_obj;
    s_st.last_shadow_heap_epoch = shd_hep;

    // Sample 64 bytes from cascade-0 real 3x4 view + proj row 0 ([casc_ptr + 0x320..0x35f])
    uint8_t cur_mtx[64];
    bool has_mtx = false;
    if (perf_va_ok(ds_obj, 0x380ull)) {
        uint64_t casc_ptr = le_ld64(c->mem + (uint32_t)ds_obj + 0x378u);
        int32_t  c_num    = (int32_t)le_ld32(c->mem + (uint32_t)ds_obj + 0x238u);
        int32_t  c_cap    = (int32_t)le_ld32(c->mem + (uint32_t)ds_obj + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t  n_casc   = (c_num < c_cap) ? c_num : c_cap;
        if (n_casc >= 1 && n_casc <= (int32_t)ACNH_SHD_MAX_CASC &&
            perf_va_ok(casc_ptr, (uint64_t)n_casc * 0x5d0ull)) {
            perf_shadow_b2_sync_epoch();
            s_st.shd_casc_arr = casc_ptr;
            s_st.shd_n_casc   = (uint32_t)n_casc;
        }
        if (perf_va_ok(casc_ptr, 0x360ull)) {
            memcpy(cur_mtx, c->mem + (uint32_t)casc_ptr + 0x320u, 64u);
            has_mtx = true;
            perf_publish_sun_dir_from_casc0(c->mem, casc_ptr);
        }
    }

    uint32_t ext_fc = perf_cur_frame();

    // Always run unthrottled during warmup or very first frame
    if (s_st.warmup_remaining > 0u || s_stats.shadow_runs == 0ull || !s_st.has_shadow_drawn) {
        if (!s_st.has_shadow_drawn || ext_fc != s_st.shadow_draw_ext_frame) {
            s_st.shadow_local_frame++;
            s_st.shadow_draw_ext_frame = ext_fc;
        }
        s_st.shadow_calc_saw_frame      = false;
        uint64_t fc                     = s_st.shadow_local_frame;
        if (has_mtx) {
            memcpy(s_st.prev_shadow_mtx, cur_mtx, 64u);
            s_st.has_prev_shadow_mtx = true;
        }
        s_st.last_shadow_draw_frame     = fc;
        s_st.last_shadow_eval_frame     = fc;
        s_st.last_shadow_draw_cur_frame = (uint64_t)ext_fc;
        s_st.last_shadow_eval_cur_frame = (uint64_t)ext_fc;
        s_st.last_c1_draw_frame         = fc;
        s_st.last_c1_run_cur_frame      = (uint64_t)ext_fc;
        s_st.shd_frame_mode             = ACNH_SHD_MODE_FULL;
        s_st.shd_mode_eval_valid        = false;
        s_st.shd_retain_next_frame      = false;
        s_st.shd_retained_resident      = false;
        bool prev_sk = s_st.shadow_skip_active;
        bool prev_hd = __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED);
        s_st.shadow_skip_this_frame     = false;
        s_st.shadow_skip_active         = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        s_st.shadow_run_streak          = (s_st.warmup_remaining == 0u) ? 1u : 0u;
        __atomic_store_n(&s_st.shd_ran_this_frame,     1u,     __ATOMIC_RELAXED);
        s_stats.shadow_runs++;
        orig(c);
        __atomic_store_n(&s_st.has_shadow_drawn, true, __ATOMIC_RELAXED);
        if (prev_sk || !prev_hd) perf_recompute_fast_flags();
        return;
    }

    // Legacy opt-in full-shadow gate (unchanged)
    if (s_cfg.gate_depth_shadow) {
        if (s_st.shadow_calc_saw_frame) {
            s_st.shadow_calc_saw_frame = false;
            s_st.shadow_draw_ext_frame = ext_fc;
        } else if (ext_fc != s_st.shadow_draw_ext_frame) {
            s_st.shadow_local_frame++;
            s_st.shadow_draw_ext_frame = ext_fc;
        }
        uint64_t fc = s_st.shadow_local_frame;
        if (perf_shadow_eval_frame(fc, cur_mtx, has_mtx)) {
            bool prev_sk = s_st.shadow_skip_active;
            s_st.shadow_skip_active = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
            if (prev_sk) perf_recompute_fast_flags();
            s_stats.shadow_skips++;
            return;
        }
        bool prev_sk = s_st.shadow_skip_active;
        bool prev_hd = __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED);
        s_st.shadow_skip_active = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_ran_this_frame,     1u,     __ATOMIC_RELAXED);
        s_stats.shadow_runs++;
        orig(c);
        __atomic_store_n(&s_st.has_shadow_drawn, true, __ATOMIC_RELAXED);
        if (prev_sk || !prev_hd) perf_recompute_fast_flags();
        return;
    }

    // Wave B2 L2/L2-1C/L3 zero-twitch shadow path (and Wave Q17 opt-in clean DepthShadow OFF; NEVER indoor L3):
    // CRITICAL (Wave Q17): NEVER skip orig(c) when acnh_perf_depth_shadow_clean_off_active() is true!
    // Always let hle_game_02aa1200 run its ~15us clear=1 (1.0f white D16) + unbind/publish every frame
    // while keeping shd_skipped_this_frame = 0u -> zero black/grey artifacts, zero flicker!
    bool b2_en = s_cfg.enable_shadow_zoff_comp || s_cfg.enable_shadow_static_cache;
    if (!b2_en) {
        bool prev_sk = s_st.shadow_skip_active;
        bool prev_hd = __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED);
        s_st.shadow_skip_active    = false;
        s_st.shd_frame_mode        = ACNH_SHD_MODE_FULL;
        s_st.shd_retain_next_frame = false;
        __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_ran_this_frame,     1u,     __ATOMIC_RELAXED);
        s_stats.shadow_runs++;
        orig(c);
        __atomic_store_n(&s_st.has_shadow_drawn, true, __ATOMIC_RELAXED);
        if (prev_sk || !prev_hd) perf_recompute_fast_flags();
        return;
    }

    if (s_st.shadow_calc_saw_frame) {
        s_st.shadow_calc_saw_frame = false;
        s_st.shadow_draw_ext_frame = ext_fc;
    } else if (ext_fc != s_st.shadow_draw_ext_frame) {
        s_st.shadow_local_frame++;
        s_st.shadow_draw_ext_frame = ext_fc;
    }
    uint64_t fc   = s_st.shadow_local_frame;
    uint32_t mode = perf_shadow_eval_wave_b2(c->mem, ds_obj, fc, cur_mtx, has_mtx);

    if (mode == ACNH_SHD_MODE_STATIC_SKIP) {
        uint64_t l3_cadence  = perf_shadow_l3_cadence(s_st.shd_n_casc);
        uint64_t shd_elapsed = (fc >= s_st.last_shadow_draw_frame)
                               ? (fc - s_st.last_shadow_draw_frame) : l3_cadence;
        bool prev_sk = s_st.shadow_skip_active;
        s_st.shadow_skip_active = false;
        // Wave N: Retain [ds+0x558] ONLY while shd_elapsed < (l3_cadence - 1);
        // ALWAYS clear on the final skip frame so 0x02aa0d90 frees cleanly with ZERO VRAM leak!
        s_st.shd_retain_next_frame = (s_st.shd_n_casc == 1u &&
                                      l3_cadence > 2ull &&
                                      shd_elapsed < (l3_cadence - 1ull) &&
                                      !perf_cam_cut_active());
        __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        if (prev_sk) perf_recompute_fast_flags();
        s_stats.shadow_skips++;
        s_stats.shadow_static_skips++;
        return;
    }

    if (mode == ACNH_SHD_MODE_C0_CACHED) {
        uint64_t c0_cadence  = perf_shadow_c0_cadence();
        uint64_t shd_elapsed = (fc >= s_st.last_shadow_draw_frame)
                               ? (fc - s_st.last_shadow_draw_frame) : c0_cadence;
        bool prev_sk = s_st.shadow_skip_active;
        s_st.shadow_skip_active = false;
        // Wave N: On single-cascade L2-1C 10 Hz (cadence 3), retain ONLY on skip #1
        // (shd_elapsed < c0_cadence - 1 == 2); ALWAYS clear on skip #2 so 0x02aa0d90 frees cleanly!
        s_st.shd_retain_next_frame = (s_st.shd_n_casc == 1u &&
                                      c0_cadence > 2ull &&
                                      shd_elapsed < (c0_cadence - 1ull) &&
                                      !perf_cam_cut_active());
        __atomic_store_n(&s_st.shd_skipped_this_frame, 1u,     __ATOMIC_RELAXED);
        __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
        if (prev_sk) perf_recompute_fast_flags();
        s_stats.shadow_skips++;
        s_stats.shadow_c0_skips++;
        return;
    }

    if (mode == ACNH_SHD_MODE_C0_ONLY) {
        if (perf_shadow_draw_c0_only(c, ds_obj)) {
            bool prev_sk = s_st.shadow_skip_active;
            bool prev_hd = __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED);
            s_st.shadow_skip_active         = false;
            s_st.shd_retain_next_frame      = false;
            __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
            __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
            s_st.last_shadow_draw_frame     = fc;
            s_st.last_shadow_draw_cur_frame = (uint64_t)ext_fc;
            __atomic_store_n(&s_st.shd_ran_this_frame,     1u,     __ATOMIC_RELAXED);
            s_stats.shadow_runs++;
            s_stats.shadow_c1_skips++;
            __atomic_store_n(&s_st.has_shadow_drawn, true, __ATOMIC_RELAXED);
            if (prev_sk || !prev_hd) perf_recompute_fast_flags();
            return;
        }
    }

    // Full render of all cascades (also captures live camera anchor for L2 & L2-1C)
    bool prev_sk = s_st.shadow_skip_active;
    bool prev_hd = __atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED);
    s_st.shadow_skip_active         = false;
    __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
    s_st.last_shadow_draw_frame     = fc;
    s_st.last_shadow_draw_cur_frame = (uint64_t)ext_fc;
    if (s_st.shd_n_casc >= 1u) {
        if (s_st.shd_n_casc >= 2u) {
            s_stats.shadow_c1_runs++;
        }
        s_st.last_c1_draw_frame    = fc;
        s_st.last_c1_run_cur_frame = (uint64_t)ext_fc;
        PerfLiveCamSnap cam;
        memset(&cam, 0, sizeof cam);
        if (perf_read_live_camera(&cam)) {
            s_st.c1_anchor_eye[0] = cam.eye_x; s_st.c1_anchor_eye[1] = cam.eye_y; s_st.c1_anchor_eye[2] = cam.eye_z;
            s_st.c1_anchor_at[0]  = cam.at_x;  s_st.c1_anchor_at[1]  = cam.at_y;  s_st.c1_anchor_at[2]  = cam.at_z;
            for (uint32_t k = 0u; k < 3u; k++) {
                s_st.c1_anchor_r0[k] = cam.r0[k];
                s_st.c1_anchor_r1[k] = cam.r1[k];
                s_st.c1_anchor_r2[k] = cam.r2[k];
            }
            s_st.has_c1_anchor = true;
        }
    }
    __atomic_store_n(&s_st.shd_ran_this_frame, 1u, __ATOMIC_RELAXED);
    s_stats.shadow_runs++;
    orig(c);
    __atomic_store_n(&s_st.has_shadow_drawn, true, __ATOMIC_RELAXED);
    if (prev_sk || !prev_hd) perf_recompute_fast_flags();
    // Retain 1 frame strictly for opt-in L2/L2-1C (single-cascade outdoor); NEVER indoors!
    s_st.shd_retain_next_frame = (s_st.warmup_remaining == 0u &&
                                  !perf_cam_cut_active() &&
                                  perf_shadow_l2_island_eligible() &&
                                  s_st.shd_n_casc == 1u);
}

// Wave W.2: Core-1 DepthShadow async dispatch gate & bookkeeping.
// Runs strictly on Core 1 inside t22_try_dispatch_depth_shadow_c2() BEFORE closing dl_all or waking
// helper Core 2/0, so the helper calls native C hle_game_02aa1200() directly and NEVER executes
// non-thread-safe acnh_perf_gate_depth_shadow().
// Returns true iff this call is a steady-state 30 Hz shadow run (and updates Core-1 bookkeeping);
// returns false to force lossless synchronous Core-1 execution through acnh_perf_gate_depth_shadow().
bool acnh_perf_shadow_async_prepare(Cpu *c, uint64_t ds_obj) {
    perf_ensure_init();
    if (c == NULL || c->mem == NULL || ds_obj == 0ull) {
        return false;
    }
    (void)perf_in_event_cutscene(c->mem);
    if (!s_cfg.enabled) {
        __atomic_store_n(&s_st.shd_ran_this_frame, 1u, __ATOMIC_RELAXED);
        s_stats.shadow_runs++;
        return true;
    }
    if (!perf_va_ok(ds_obj, 0x3d0ull) ||
        le_ld8(c->mem + (uint32_t)ds_obj + 0x3c8u) == 1u ||
        le_ld32(c->mem + (uint32_t)ds_obj + 0x3c8u) == 1u) {
        return false;
    }
    if (perf_scene_reset_is_pending() ||
        __atomic_load_n(&s_st.warmup_remaining, __ATOMIC_RELAXED) > 0u ||
        s_stats.shadow_runs == 0ull ||
        !__atomic_load_n(&s_st.has_shadow_drawn, __ATOMIC_RELAXED)) {
        return false;
    }
    uint32_t shd_hep = perf_scene_destroy_epoch();
    if (s_st.last_shadow_obj != ds_obj || s_st.last_shadow_heap_epoch != shd_hep) {
        return false;
    }
    if (s_cfg.gate_depth_shadow ||
        s_cfg.enable_shadow_zoff_comp ||
        s_cfg.enable_shadow_static_cache ||
        acnh_perf_depth_shadow_clean_off_active()) {
        return false;
    }
    if (perf_va_ok(ds_obj, 0x380ull)) {
        uint64_t casc_ptr = le_ld64(c->mem + (uint32_t)ds_obj + 0x378u);
        int32_t  c_num    = (int32_t)le_ld32(c->mem + (uint32_t)ds_obj + 0x238u);
        int32_t  c_cap    = (int32_t)le_ld32(c->mem + (uint32_t)ds_obj + 0x370u);
        if (c_num < 1) c_num = 1;
        int32_t  n_casc   = (c_num < c_cap) ? c_num : c_cap;
        if (n_casc >= 1 && n_casc <= (int32_t)ACNH_SHD_MAX_CASC &&
            perf_va_ok(casc_ptr, (uint64_t)n_casc * 0x5d0ull)) {
            perf_shadow_b2_sync_epoch();
            s_st.shd_casc_arr = casc_ptr;
            s_st.shd_n_casc   = (uint32_t)n_casc;
        }
        if (perf_va_ok(casc_ptr, 0x360ull)) {
            perf_publish_sun_dir_from_casc0(c->mem, casc_ptr);
        }
    }
    uint32_t ext_fc            = perf_cur_frame();
    bool prev_sk               = s_st.shadow_skip_active;
    s_st.shadow_calc_saw_frame = false;
    s_st.shadow_skip_active    = false;
    s_st.shd_frame_mode        = ACNH_SHD_MODE_FULL;
    s_st.shd_retain_next_frame = false;
    __atomic_store_n(&s_st.shd_skipped_this_frame, 0u,     __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_skipped_frame,      ext_fc, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_ran_this_frame,     1u,     __ATOMIC_RELAXED);
    if (prev_sk) perf_recompute_fast_flags();
    s_stats.shadow_runs++;
    return true;
}

// Leak-proof 1-frame shadow depth-buffer retention on 0x02aa0d90 (agl::DepthShadow::release).
// Disassembly proof:
//   - 0x02aa0d90 has ONLY 2 callers in the entire NSO: 0x02b26de8 (LR=0x02b26dec, directional shadow)
//     and 0x02b26e60 (LR=0x02b26e64, spot-light shadows). Destructor 0x02aa0c60 calls 0x02a6d830 directly!
//   - Normal end-of-frame 0x02af2670 calls 0x02b26d20(..., x3=1) -> 0x02aa0d90(ds_obj, w1=1) @ LR=0x02b26dec
//     (and cold 0x02af3150 passes w1=0), zeroing [ds_obj+0x558].
//   - Consuming shd_retain_next_frame = false on skip guarantees AT MOST 1 retained frame per set,
//     so the next skipped frame (or any scene change / camera cut) ALWAYS calls orig(c) with ZERO leak!
void acnh_perf_gate_depth_shadow_release(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DEPTH_SHADOW_RELEASE);
    if (!orig) return;

    perf_shadow_b2_sync_epoch();
    if (s_cfg.enabled &&
        !s_cfg.gate_depth_shadow &&
        (s_cfg.enable_shadow_zoff_comp || s_cfg.enable_shadow_static_cache) &&
        c->x[30] == ACNH_PERF_VA_DEPTH_SHADOW_RELEASE_LR &&
        c->x[0] == s_st.last_shadow_obj &&
        s_st.last_shadow_obj != 0ull &&
        s_st.last_shadow_heap_epoch == perf_scene_destroy_epoch() &&
        s_st.shd_retain_next_frame &&
        !perf_cam_cut_active() &&
        perf_shadow_ds_resident(c->mem, c->x[0], NULL, NULL)) {
        s_st.shd_retain_next_frame = false;
        s_st.shd_retained_resident = true;
        s_stats.shadow_retains++;
        return;
    }
    if (c->x[0] == s_st.last_shadow_obj && s_st.last_shadow_obj != 0ull &&
        c->x[30] == ACNH_PERF_VA_DEPTH_SHADOW_RELEASE_LR) {
        s_st.shd_retain_next_frame = false;
        s_st.shd_retained_resident = false;
    }
    orig(c);
}

// Wave 21 + Wave B2 + Wave W4.8 Opt 1 Core-1 upstream shadow-skip, WorldAO-skip, & ZPrePass-skip predicates
bool acnh_perf_is_shadow_skipped(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_SHADOW_SKIPPED) != 0u;
}

// Wave N: Full-frame DepthShadow skip predicate (persists AFTER 0x02aa1200 DepthShadow::draw
// for downstream Layer3D consumers like 0x02affd10 and Stage 7 Shadow::calcViewParam).
bool acnh_perf_shadow_frame_skipped_this_frame(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u || !s_st.has_shadow_drawn) return false;
    if (__atomic_load_n(&s_st.shd_skipped_frame, __ATOMIC_RELAXED) != perf_cur_frame()) {
        return false;
    }
    return __atomic_load_n(&s_st.shd_skipped_this_frame, __ATOMIC_RELAXED) != 0u;
}

// Wave N + Wave O: Conservative Step-#9 / Stage-1 pre-eval (100% IDEMPOTENT per frame!).
// Safe to call BEFORE Step #9 in MainScene::calc AND again at Stage 1 entry in the same frame:
// the first call evaluates & caches the skip decision for `cur_frame` with zero cadence counter
// mutation; any repeat call for the same `cur_frame` returns immediately!
void acnh_perf_shadow_stage1_preeval(const uint8_t *mem) {
    perf_ensure_init();
    uint32_t cur_frame = perf_cur_frame();
    if (mem != NULL) {
        // Authoritative once-per-frame EventFlow name sync (catches FixedSafeString<64> in-place overwrites!)
        (void)perf_sync_eventflow_slow(mem, perf_active_eventflow_raw(mem), cur_frame);
    }
    perf_shadow_b2_sync_epoch();
    if (__atomic_load_n(&s_st.shd_preeval_valid, __ATOMIC_RELAXED) &&
        __atomic_load_n(&s_st.shd_preeval_frame, __ATOMIC_RELAXED) == cur_frame) {
        return;
    }
    bool will_skip    = false;
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool b2_pre_en    = s_cfg.enable_shadow_zoff_comp || s_cfg.enable_shadow_static_cache;
    if (mem != NULL &&
        s_cfg.enabled &&
        !s_cfg.gate_depth_shadow &&
        b2_pre_en &&
        s_st.warmup_remaining == 0u &&
        s_st.has_shadow_drawn &&
        s_stats.shadow_runs > 0ull &&
        s_st.last_shadow_obj != 0ull &&
        s_st.last_shadow_heap_epoch == perf_scene_destroy_epoch() &&
        s_st.shd_n_casc == 1u &&
        dense_island && perf_cpu_gov_level() >= 2u &&
        (s_st.shd_retain_next_frame || s_st.shd_retained_resident) &&
        !perf_cam_cut_active()) {
        uint64_t casc_arr = 0ull;
        uint32_t n_casc   = 0u;
        float    cur_zoff = 0.0f, cur_blend = 0.0f;
        PerfLiveCamSnap cam;
        memset(&cam, 0, sizeof cam);
        const PerfShadowCascCache *cc = &s_st.shd_casc_cache[0];
        if (perf_shadow_ds_resident(mem, s_st.last_shadow_obj, &casc_arr, &n_casc) &&
            n_casc == 1u &&
            cc->valid &&
            perf_read_world_curve(mem, &cur_zoff, &cur_blend) &&
            fabsf(cur_blend - cc->blend) <= 5e-5f &&
            fabsf(cur_zoff  - cc->zoff)  <= 2.0f &&
            perf_read_live_camera(&cam) &&
            cam.cut_cooldown == 0u &&
            cam.move_dist < 1.25f) {
            uint64_t next_fc = (!s_st.shadow_calc_saw_frame || cur_frame != s_st.shadow_calc_ext_frame)
                               ? (s_st.shadow_local_frame + 1ull)
                               : s_st.shadow_local_frame;
            uint64_t next_elapsed = (next_fc >= s_st.last_shadow_draw_frame)
                                    ? (next_fc - s_st.last_shadow_draw_frame) : 99ull;
            uint32_t c0 = (uint32_t)casc_arr;

            // 1. Conservative L3 (STATIC_SKIP) prediction (<50% of Stage 3 tolerances; opt-in only, NEVER indoors!)
            bool l3_pre_ok = s_cfg.enable_shadow_static_cache && perf_effective_draws() >= 600u;
            if (l3_pre_ok &&
                s_st.shd_strict_static_streak >= 6u &&
                next_elapsed < perf_shadow_l3_cadence(1u) &&
                s_st.shd_has_prev_strict_cam && s_st.shd_has_prev_wc &&
                cam.move_dist < 2.5e-4f &&
                fabsf(cur_zoff - cc->zoff) < 5e-5f &&
                fabsf(cur_zoff - s_st.shd_prev_zoff) < 5e-5f &&
                fabsf(cur_blend - s_st.shd_prev_blend) < 5e-5f) {
                bool cam_ok =
                    fabsf(cam.eye_x - s_st.shd_prev_eye[0]) < 2.5e-4f &&
                    fabsf(cam.eye_y - s_st.shd_prev_eye[1]) < 2.5e-4f &&
                    fabsf(cam.eye_z - s_st.shd_prev_eye[2]) < 2.5e-4f &&
                    fabsf(cam.at_x  - s_st.shd_prev_at[0])  < 2.5e-4f &&
                    fabsf(cam.at_y  - s_st.shd_prev_at[1])  < 2.5e-4f &&
                    fabsf(cam.at_z  - s_st.shd_prev_at[2])  < 2.5e-4f;
                for (uint32_t k = 0u; cam_ok && k < 4u; k++) {
                    if (fabsf(cam.r0[k] - s_st.shd_prev_r0[k]) >= 2.5e-4f ||
                        fabsf(cam.r1[k] - s_st.shd_prev_r1[k]) >= 2.5e-4f ||
                        fabsf(cam.r2[k] - s_st.shd_prev_r2[k]) >= 2.5e-4f) {
                        cam_ok = false;
                    }
                }
                float ctr_x = 0.0f, ctr_y = 0.0f, ctr_z = 0.0f;
                if (cam_ok && perf_read_live_center(&ctr_x, &ctr_y, &ctr_z)) {
                    if (!s_st.shd_has_prev_center ||
                        fabsf(ctr_x - s_st.shd_prev_center[0]) >= 5e-5f ||
                        fabsf(ctr_y - s_st.shd_prev_center[1]) >= 5e-5f ||
                        fabsf(ctr_z - s_st.shd_prev_center[2]) >= 5e-5f) {
                        cam_ok = false;
                    }
                }
                for (uint32_t k = 0u; cam_ok && k < 12u; k++) {
                    float v = le_ldf32(mem + c0 + 0x150u + (k << 2));
                    float tol = ((k & 3u) == 3u) ? 0.075f : 1e-3f;
                    if (!isfinite(v) || fabsf(v - cc->v_light[k]) >= tol) {
                        cam_ok = false;
                    }
                }
                if (cam_ok) {
                    will_skip = true;
                }
            }

            // 2. Conservative L2-1C (C0_CACHED) prediction (<50% of Stage 3 rot/drift/diag/sun budgets)
            if (!will_skip &&
                s_cfg.enable_shadow_zoff_comp &&
                perf_shadow_l2_island_eligible() &&
                s_st.has_c1_anchor &&
                cc->has_margin &&
                cc->diag > 1.0f &&
                next_elapsed < perf_shadow_c0_cadence()) {
                float d0 = perf_vec3_dot(cam.r0, s_st.c1_anchor_r0);
                float d1 = perf_vec3_dot(cam.r1, s_st.c1_anchor_r1);
                float d2 = perf_vec3_dot(cam.r2, s_st.c1_anchor_r2);
                float safe_drift = 0.02f * cc->diag;
                if (safe_drift > 1.5f) safe_drift = 1.5f;
                float eye_drift = perf_vec3_dist(cam.eye_x, cam.eye_y, cam.eye_z,
                                                 s_st.c1_anchor_eye[0], s_st.c1_anchor_eye[1], s_st.c1_anchor_eye[2]);
                float at_drift  = perf_vec3_dist(cam.at_x, cam.at_y, cam.at_z,
                                                 s_st.c1_anchor_at[0], s_st.c1_anchor_at[1], s_st.c1_anchor_at[2]);
                float cur_diag  = le_ldf32(mem + c0 + 0x124u);
                bool  ok = (d0 > 0.99995f && d1 > 0.99995f && d2 > 0.99995f &&
                            eye_drift < safe_drift && at_drift < safe_drift &&
                            isfinite(cur_diag) && fabsf(cur_diag - cc->diag) <= (0.01f * cc->diag));
                for (uint32_t r = 0u; ok && r < 3u; r++) {
                    for (uint32_t col = 0u; col < 3u; col++) {
                        float lv = le_ldf32(mem + c0 + 0x150u + (r << 4) + (col << 2));
                        if (!isfinite(lv) || fabsf(lv - cc->v_light[r * 4u + col]) > 1e-3f) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok) {
                    will_skip = true;
                }
            }
        }
    }

    __atomic_store_n(&s_st.shd_preeval_skip,  will_skip ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_preeval_frame, cur_frame,           __ATOMIC_RELAXED);
    __atomic_store_n(&s_st.shd_preeval_valid, true,                __ATOMIC_RELAXED);
    perf_recompute_fast_flags();
}

bool acnh_perf_shadow_preeval_will_skip(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_SHD_PREEVAL_SKIP) != 0u;
}

// Wave Q8 Cut B1: WorldAoMap warmup bypass lowered 10 -> 2 frames (frames 0-1 populate full AO,
// frame 2+ engages WorldAoMap cadence gating & 0x02ae3d90 clutter filter).
static inline bool perf_worldao_in_warmup(void) {
    return perf_worldao_in_warmup_inline();
}

ACNH_HOT bool acnh_perf_is_worldao_skipped(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_WORLDAO_SKIPPED) != 0u;
}

bool acnh_perf_should_skip_zprepass(void) {
    if (!s_cfg.enable_zprepass_skip) {
        return false;
    }
    // Wave Q4 G2 + Wave W5.6 + Wave W5.10: Skip Z-Prepass ONLY on dense outdoor Island/Title/Flyover
    // (NEVER indoors under indoor_pressure_latched — indoor tents require ZPrePass for ShadowMask /
    // LightPrePass / pre-opaque RT bind!).
    uint32_t pf = acnh_perf_fast_flags();
    if ((pf & ACNH_PF_INDOOR_PRESSURE) != 0u) {
        return false;
    }
    return (pf & (ACNH_PF_DENSE_DRAWS | ACNH_PF_PROP_DENSE | ACNH_PF_DENSE_ISLAND)) != 0u;
}

void acnh_perf_note_zprepass_skipped(void) {
    perf_ensure_init();
    s_stats.zprepass_skips++;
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

// Helper: Wave B2 L4 strict 1-face/frame total cap across ALL active cubemap probes
// (prevents multi-probe / 6-face 1,230-draw spikes while keeping mid-capture DynTex probes safe!).
static void perf_envmap_clamp_one_face(uint8_t *m, uint32_t mgr32) {
    if ((le_ld8(m + mgr32 + 8u) & 4u) == 0u) return;
    uint32_t nprobes = le_ld32(m + mgr32 + 0xd80u);
    uint64_t probes  = le_ld64(m + mgr32 + 0xd88u);
    if (nprobes > 32u) nprobes = 32u;
    if (nprobes == 0u || !perf_va_ok(probes, (uint64_t)nprobes * 0x1b8ull)) return;

    // Pass 1: if any probe is mid-capture (DynTex pinned at +0x170), prioritize it for this frame's 1 face
    bool face_budget_used = false;
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        for (uint32_t i = 0u; i < nprobes; i++) {
            uint32_t p = (uint32_t)probes + i * 0x1b8u;
            if (le_ld64(m + p + 0x160u) == 0ull) continue;
            bool pinned = (le_ld64(m + p + 0x170u) != 0ull);
            if ((pass == 0u && !pinned) || (pass == 1u && pinned)) continue;

            int8_t start_f = (int8_t)le_ld8(m + p + 0x1b0u);
            int8_t end_f   = (int8_t)le_ld8(m + p + 0x1b1u);
            if (start_f >= 0 && start_f < 6 && end_f > start_f) {
                if (!face_budget_used) {
                    if (end_f > (int8_t)(start_f + 1)) {
                        le_st8(m + p + 0x1b1u, (uint8_t)(start_f + 1));
                        s_stats.envmap_faces_clamped++;
                    }
                    face_budget_used = true;
                } else if (!pinned) {
                    // Strict 1-face/frame TOTAL cap across all probes: defer 2nd probe cleanly!
                    le_st8(m + p + 0x1b1u, (uint8_t)start_f);
                    s_stats.envmap_faces_clamped++;
                } else if (end_f > (int8_t)(start_f + 1)) {
                    // Pinned mid-capture probe still clamped to at most 1 face
                    le_st8(m + p + 0x1b1u, (uint8_t)(start_f + 1));
                    s_stats.envmap_faces_clamped++;
                }
            }
        }
    }
}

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

    uint32_t env_hep = perf_scene_destroy_epoch();
    if (s_st.last_envmap_obj != 0ull && s_st.last_envmap_heap_epoch == env_hep &&
        s_st.last_envmap_obj != mgr) {
        acnh_perf_notify_scene_change();
    }
    s_st.last_envmap_obj        = mgr;
    s_st.last_envmap_heap_epoch = env_hep;

    uint64_t fc = (uint64_t)perf_cur_frame();

    // Run unthrottled during warmup, non-3D/loading frames, or initial 6 faces
    if (s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < s_cfg.scene_3d_draw_threshold ||
        s_stats.envmap_runs < 6ull) {
        s_st.last_envmap_draw_frame    = fc;
        s_st.last_envmap_run_cur_frame = fc;
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    // Camera cuts refresh immediately, but still enforce strict 1-face/frame cap in heavy outdoor scenes!
    if (perf_cam_cut_active()) {
        if (s_st.last_frame_draws >= s_cfg.island_draw_threshold) {
            perf_envmap_clamp_one_face(c->mem, (uint32_t)mgr);
        }
        s_st.last_envmap_draw_frame    = fc;
        s_st.last_envmap_run_cur_frame = fc;
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    // Unlock pressure-driven EnvMap time-slicing in <400-draw 3D interiors (Nook Desk, Char Creator)
    // whenever draws >= scene_3d_draw_threshold && pressure >= 0.50 (while staying 100% full-rate in light 30 FPS scenes!)
    bool dense_draws = __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
    bool should_throttle = dense_draws ||
                           (s_st.last_frame_draws >= s_cfg.island_draw_threshold) ||
                           perf_interior_pressure(0.50f);
    if (!should_throttle) {
        s_st.last_envmap_draw_frame    = fc;
        s_st.last_envmap_run_cur_frame = fc;
        s_stats.envmap_runs++;
        orig(c);
        return;
    }

    // D2: Use envmap_heavy_interval whenever dense_draws_latched is true!
    uint32_t interval = (dense_draws ||
                         s_st.cpu_ema_ms >= (s_cfg.cpu_pressure_lo_ms + 7.0f) ||
                         s_st.pressure >= 0.70f)
                        ? s_cfg.envmap_heavy_interval
                        : ((s_st.last_frame_draws < s_cfg.island_draw_threshold)
                           ? 8u
                           : s_cfg.envmap_frame_interval);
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

    bool interval_skip = (interval > 1u && elapsed < (uint64_t)interval);
    bool shadow_defer  = perf_shadow_phase_lock_defer(fc);
    bool peer_ran      = (s_st.last_worldao_run_cur_frame == fc) ||
                         (s_st.last_c1_run_cur_frame == fc);
    bool phase_defer   = !interval_skip && !shadow_defer &&
                         perf_phase_stagger_defer(fc, ACNH_PHASE_SLOT_ENVMAP, elapsed, interval, peer_ran);
    if (!probe_mid_capture && (interval_skip || shadow_defer || phase_defer)) {
        if (phase_defer) s_stats.phase_stagger_defers++;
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

    // Active frame: strict 1-face/frame TOTAL cap across all active probes!
    perf_envmap_clamp_one_face(c->mem, (uint32_t)mgr);

    s_st.last_envmap_draw_frame    = fc;
    s_st.last_envmap_run_cur_frame = fc;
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
// (s_c1_wait_ns, s_c1_wait_1024ns, s_c1_active_1024ns, s_c1_active_frames hoisted above acnh_c1_tel_log_5s)
void acnh_c1_record_wait_ns(uint64_t dt_ns) {
    s_c1_wait_ns += dt_ns;
    __atomic_store_n(&s_c1_wait_1024ns, (uint32_t)(s_c1_wait_ns >> 10), __ATOMIC_RELAXED);
}

uint32_t acnh_c1_active_snapshot(uint32_t *out_frames) {
    uint32_t f1, f2, k;
    for (int tries = 0; tries < 2; tries++) {
        f1 = __atomic_load_n(&s_c1_active_frames, __ATOMIC_ACQUIRE);
        k  = __atomic_load_n(&s_c1_active_1024ns, __ATOMIC_RELAXED);
        f2 = __atomic_load_n(&s_c1_active_frames, __ATOMIC_ACQUIRE);
        if (f1 == f2) break;
    }
    if (out_frames) *out_frames = f2;
    return k;
}

void acnh_perf_realtime_proc_frame(Cpu *c) {
    perf_ensure_init();
#if !defined(ACNH_PERF_HOOKS_STANDALONE) && defined(__WIIU__)
    gx2_register_cpu_main_thread();
#endif
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_APP_GF_PROC_FRAME);
    if (!orig) return;

    uint64_t gf = c->x[0];
    if (c->mem != NULL) {
        (void)perf_sync_eventflow_slow(c->mem, perf_active_eventflow_raw(c->mem), perf_cur_frame());
    }
    uint64_t t_start = wiiu_time_ns();
    uint64_t w_start = s_c1_wait_ns;
    uint32_t prev_ext_seq = s_st.external_frame_seq;

    orig(c);

#ifndef ACNH_PERF_HOOKS_STANDALONE
    // Wave 21: Normal 3D gameplay syncs deferred SoundUpdate at the START of next frame's
    // SoundMgr::calc (0x02055e70) for full-frame overlap; safety-sync here ONLY during
    // warmup / scene transitions / 2D screens (draws < 60) so 85-draw 3D Airport never stalls
    // on Core 2 SoundUpdate while TaskMgr::beforeCalc still stays 100% safe on 2D loads!
    if (s_st.warmup_remaining > 0u || s_st.last_frame_draws < 60u) {
        game_hot_hle_t14_sync_deferred_sound(c);
        game_hot_hle_t14_sync_deferred_doubutsugo(c);
    }
#endif

    uint64_t t_end = wiiu_time_ns();
    uint64_t w_end = s_c1_wait_ns;
    // Wave W5.6: Publish monotonic Core-1 procFrame_ completion sequence with release ordering so
    // Core 0 acnh_perf_on_frame_end() only consumes per-frame 3D draw/pass flags once per completed
    // Core-1 frame (prevents pipelined Core-0 frame-end race from falsely latching opaque_2d indoors!).
    {
        uint32_t next_c1_seq = __atomic_load_n(&s_st.c1_proc_seq, __ATOMIC_RELAXED) + 1u;
        if (next_c1_seq == 0u) next_c1_seq = 1u;
        __atomic_store_n(&s_st.c1_proc_seq, next_c1_seq, __ATOMIC_RELEASE);
    }
    if (t_end > t_start) {
        uint64_t span_ns = t_end - t_start;
        uint64_t wait_ns = (w_end >= w_start) ? (w_end - w_start) : 0ull;
        uint64_t act_ns  = (span_ns > wait_ns) ? (span_ns - wait_ns) : 0ull;
        if (act_ns < 500000000ull) {
            uint32_t prev_k = __atomic_load_n(&s_c1_active_1024ns, __ATOMIC_RELAXED);
            uint32_t prev_f = __atomic_load_n(&s_c1_active_frames, __ATOMIC_RELAXED);
            __atomic_store_n(&s_c1_active_1024ns, prev_k + (uint32_t)(act_ns >> 10), __ATOMIC_RELAXED);
            __atomic_store_n(&s_c1_active_frames, prev_f + 1u, __ATOMIC_RELEASE);
        }
    }

    uint32_t t_end_ms = (uint32_t)(t_end / 1000000ull);
    bool ext_active = s_st.has_external_frame &&
                      ((int32_t)(t_end_ms - s_st.last_external_frame_ms) <= ACNH_EXT_FRAME_TIMEOUT_MS);
    if (!ext_active && s_st.external_frame_seq == prev_ext_seq) {
        __atomic_add_fetch(&s_st.cur_frame, 1u, __ATOMIC_RELEASE);
        s_stats.frames_observed++;
        if (s_st.warmup_remaining > 0u) s_st.warmup_remaining--;
        uint32_t cd = __atomic_load_n(&s_st.cam_cut_cooldown, __ATOMIC_RELAXED);
        if (cd > 0u) __atomic_store_n(&s_st.cam_cut_cooldown, cd - 1u, __ATOMIC_RELAXED);
        uint64_t dur_ns = (t_end > t_start) ? (t_end - t_start) : 0ull;
        float dur_ms = (float)dur_ns * 1e-6f;
        if (dur_ms > 0.0f && dur_ms < 250.0f) {
            perf_update_pressure(dur_ms);
        }
        perf_recompute_fast_flags();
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

// Shared frustum-edge grazing trim test: checks the 4 view-space side frustum planes
// (+0x104..+0x140, verified in helper_01047660) using reduced radius 0.25f * spr so barely-grazing
// distant tiny clutter drops cleanly.
static inline bool perf_frustum_edge_grazing(const uint8_t *mem, uint32_t frustum_va,
                                             float cx, float cy, float cz, float nz, float spr) {
    if (!perf_va_ok((uint64_t)frustum_va, 0x144ull)) {
        return false;
    }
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
    for (uint32_t k = 0u; k < 4u; k++) {
        float nx  = le_ldf32(mem + frustum_va + 0x104u + k * 12u);
        float ny  = le_ldf32(mem + frustum_va + 0x108u + k * 12u);
        float nzp = le_ldf32(mem + frustum_va + 0x10cu + k * 12u);
        if (nx == 0.0f && ny == 0.0f && nzp == 0.0f) continue;
        float d = (((vx * nx) + (vy * ny)) + (vz * nzp)) -
                  le_ldf32(mem + frustum_va + 0x134u + (k << 2));
        if (isfinite(d) && d >= trim_r) return true;
    }
    return false;
}

// Visual Fix #3 + Wave W4.8 Opt 1: Exact WorldCurve-invariant cam.at-relative view coordinates
// using cached cam->cam_dist (0 sqrtf per prop!) and reusable camera snapshot (0 duplicate seqlocks!).
static inline bool perf_small_prop_cam_at_coords_cam(const PerfLiveCamSnap *cam,
                                                     const uint8_t *mem, uint32_t frustum_va,
                                                     float cx, float cy, float cz,
                                                     float *out_nz, float *out_dz, float *out_dist_at_sq) {
    float cam_dist = cam->cam_dist;
    if (!isfinite(cam_dist)) {
        return false;
    }
    float vx = le_ldf32(mem + frustum_va + 0x0cu) +
               (((cx * le_ldf32(mem + frustum_va + 0x00u)) +
                 (cy * le_ldf32(mem + frustum_va + 0x04u))) +
                (cz * le_ldf32(mem + frustum_va + 0x08u)));
    float vy = le_ldf32(mem + frustum_va + 0x1cu) +
               (((cx * le_ldf32(mem + frustum_va + 0x10u)) +
                 (cy * le_ldf32(mem + frustum_va + 0x14u))) +
                (cz * le_ldf32(mem + frustum_va + 0x18u)));
    float nz = -(le_ldf32(mem + frustum_va + 0x2cu) +
                 (((cx * le_ldf32(mem + frustum_va + 0x20u)) +
                   (cy * le_ldf32(mem + frustum_va + 0x24u))) +
                  (cz * le_ldf32(mem + frustum_va + 0x28u))));
    if (!isfinite(vx) || !isfinite(vy) || !isfinite(nz)) {
        return false;
    }
    float dz = nz - cam_dist;
    float dist_at_sq = (vx * vx + vy * vy) + (dz * dz);
    if (!isfinite(dz) || !isfinite(dist_at_sq)) {
        return false;
    }
    *out_nz         = nz;
    *out_dz         = dz;
    *out_dist_at_sq = dist_at_sq;
    return true;
}

static inline bool perf_small_prop_cam_at_coords(const uint8_t *mem, uint32_t frustum_va,
                                                 float cx, float cy, float cz,
                                                 float *out_nz, float *out_dz, float *out_dist_at_sq) {
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam)) {
        return false;
    }
    return perf_small_prop_cam_at_coords_cam(&cam, mem, frustum_va, cx, cy, cz,
                                             out_nz, out_dz, out_dist_at_sq);
}

static bool perf_should_cull_small_prop_impl(const uint8_t *mem, uint32_t frustum_va,
                                             float cx, float cy, float cz, float spr) {
    perf_ensure_init();
    uint32_t pf = acnh_perf_fast_flags();
    if ((pf & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
            !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0xe8ull)) {
            return false;
        }
        s_stats.prop_cull_tested++;
        if (!isfinite(spr) || !(spr > 0.01f) || spr > s_cfg.prop_cull_max_radius || spr > 5.5f) {
            return false;
        }
        s_stats.prop_cull_culled++;
        return true;
    }
    bool prop_dense  = __atomic_load_n(&s_st.prop_dense_latched,  __ATOMIC_RELAXED);
    bool base_island = __atomic_load_n(&s_st.base_island_latched, __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
        s_st.warmup_remaining > 0u || (!prop_dense && !base_island) ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0xe8ull)) {
        return false;
    }

    s_stats.prop_cull_tested++;

    // 10u/tile calibrated protection: NEVER cull PlayerBody (5.827), FldUnit terrain (7.071),
    // cliffs, buildings, trees/villagers (>= 8.0), or degenerate zero spheres!
    if (!(spr > 0.01f) || spr > s_cfg.prop_cull_max_radius || spr > 5.5f) {
        return false;
    }

    // Visual Fix #3: WorldCurve-invariant cam.at-relative culling!
    // If live camera is unavailable, NEVER cull blindly with raw eye-space nz!
    float nz = 0.0f, dz = 0.0f, dist_at_sq = 0.0f;
    if (!perf_small_prop_cam_at_coords(mem, frustum_va, cx, cy, cz, &nz, &dz, &dist_at_sq)) {
        return false;
    }

    // Hard foreground/neighborhood shield: NEVER cull anything within 45u (4.5 tiles)
    // of cam.at (player / talking villager) OR anything in front of / within 2.5 tiles
    // behind cam.at (dz <= 25.0f)! Protects ALL grass, weeds, flowers, and props at player's feet!
    if (dist_at_sq <= 2025.0f || dz <= 25.0f) {
        return false;
    }

    if (prop_dense) {
        uint32_t eff_prop_gov = perf_prop_gov_level();
        if (__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) {
            eff_prop_gov = 3u;
        }
        // Only cull genuinely far-horizon tiny clutter strictly beyond cam.at (dist_at > 45u & dz > 25u):
        //   gov >= 3: spr <= 2.4f @ dz >= 35u (edge >= 28u), spr <= 3.8f @ dz >= 45u (edge >= 32u),
        //             spr <= 5.5f @ dz >= 55u (edge >= 40u)
        //   gov == 2: spr <= 2.4f @ dz >= 45u (edge >= 35u), spr <= 3.8f @ dz >= 55u (edge >= 40u),
        //             spr <= 5.5f @ dz >= 70u (edge >= 50u)
        //   gov <  2: spr <= 3.8f @ dz >= 65u (edge >= 45u), spr <= 5.5f @ dz >= 80u (edge >= 60u)
        if (eff_prop_gov >= 3u) {
            if (spr <= 2.4f) {
                if (dz >= 35.0f ||
                    (dz >= 28.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                    s_stats.prop_cull_culled++;
                    return true;
                }
                return false;
            }
            if (spr <= 3.8f) {
                if (dz >= 45.0f ||
                    (dz >= 32.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                    s_stats.prop_cull_culled++;
                    return true;
                }
                return false;
            }
            if (dz >= 55.0f ||
                (dz >= 40.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                s_stats.prop_cull_culled++;
                return true;
            }
            return false;
        }
        if (eff_prop_gov == 2u) {
            if (spr <= 2.4f) {
                if (dz >= 45.0f ||
                    (dz >= 35.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                    s_stats.prop_cull_culled++;
                    return true;
                }
                return false;
            }
            if (spr <= 3.8f) {
                if (dz >= 55.0f ||
                    (dz >= 40.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                    s_stats.prop_cull_culled++;
                    return true;
                }
                return false;
            }
            if (dz >= 70.0f ||
                (dz >= 50.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                s_stats.prop_cull_culled++;
                return true;
            }
            return false;
        }
        if (spr <= 3.8f) {
            if (dz >= 65.0f ||
                (dz >= 45.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
                s_stats.prop_cull_culled++;
                return true;
            }
            return false;
        }
        if (dz >= 80.0f ||
            (dz >= 60.0f && perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr))) {
            s_stats.prop_cull_culled++;
            return true;
        }
        return false;
    }

    if (dz <= 65.0f || nz <= s_cfg.prop_cull_min_dist) {
        return false;
    }

    // 1. Sub-threshold projected angular size (spr / nz < max_ang * pressure)
    float ang_thresh = s_cfg.prop_cull_max_ang * s_st.pressure;
    if (spr < nz * ang_thresh) {
        s_stats.prop_cull_culled++;
        return true;
    }

    // 2. Far-distance tighten (up to 30% at pressure=1.0) strictly for tiny far clutter
    {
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

    // 3. Frustum-edge grazing trim for tiny far clutter (dz > 65u && nz > prop_cull_min_dist)
    if (perf_frustum_edge_grazing(mem, frustum_va, cx, cy, cz, nz, spr)) {
        s_stats.prop_cull_culled++;
        return true;
    }

    return false;
}

ACNH_HOT bool acnh_perf_should_cull_small_prop(const uint8_t *mem, uint32_t frustum_va,
                                               float cx, float cy, float cz, float spr) {
    return perf_should_cull_small_prop_impl(mem, frustum_va, cx, cy, cz, spr);
}

// Visual Fix #3: WorldField (0x01761420) uses the exact same cam.at-relative far-horizon small-prop
// curve (hard spr <= 5.5f shield + hard dist_at <= 45u || dz <= 25u foreground/neighborhood shield).
ACNH_HOT bool acnh_perf_should_cull_small_prop_wf(const uint8_t *mem, uint32_t frustum_va,
                                                  float cx, float cy, float cz, float spr) {
    return perf_should_cull_small_prop_impl(mem, frustum_va, cx, cy, cz, spr);
}

// Wave W2: Precomputed-coordinate small-prop cull helper matching acnh_perf_should_cull_small_prop
// after (nz, dz, dist_at_sq) are already known in t12_mdl.c (eliminates duplicate seqlock + sqrtf + matmul!).
ACNH_HOT bool acnh_perf_should_cull_small_prop_precomp(float spr, float nz, float dz, float dist_at_sq) {
    perf_ensure_init();
    uint32_t pf = acnh_perf_fast_flags();
    if ((pf & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull) {
            return false;
        }
        s_stats.prop_cull_tested++;
        if (!isfinite(spr) || !(spr > 0.01f) || spr > s_cfg.prop_cull_max_radius || spr > 5.5f) {
            return false;
        }
        s_stats.prop_cull_culled++;
        return true;
    }
    bool prop_dense  = __atomic_load_n(&s_st.prop_dense_latched,  __ATOMIC_RELAXED);
    bool base_island = __atomic_load_n(&s_st.base_island_latched, __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
        s_st.warmup_remaining > 0u || (!prop_dense && !base_island)) {
        return false;
    }

    s_stats.prop_cull_tested++;

    if (!isfinite(spr) || !isfinite(nz) || !isfinite(dz) || !isfinite(dist_at_sq)) {
        return false;
    }
    if (!(spr > 0.01f) || spr > s_cfg.prop_cull_max_radius || spr > 5.5f) {
        return false;
    }
    // Hard foreground/neighborhood shield: NEVER cull within 45u of cam.at OR dz <= 25.0f!
    if (dist_at_sq <= 2025.0f || dz <= 25.0f) {
        return false;
    }

    if (prop_dense) {
        uint32_t eff_prop_gov = perf_prop_gov_level();
        if (__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) {
            eff_prop_gov = 3u;
        }
        if (eff_prop_gov >= 3u) {
            if (spr <= 2.4f) {
                if (dz >= 35.0f) { s_stats.prop_cull_culled++; return true; }
                return false;
            }
            if (spr <= 3.8f) {
                if (dz >= 45.0f) { s_stats.prop_cull_culled++; return true; }
                return false;
            }
            if (dz >= 55.0f) { s_stats.prop_cull_culled++; return true; }
            return false;
        }
        if (eff_prop_gov == 2u) {
            if (spr <= 2.4f) {
                if (dz >= 45.0f) { s_stats.prop_cull_culled++; return true; }
                return false;
            }
            if (spr <= 3.8f) {
                if (dz >= 55.0f) { s_stats.prop_cull_culled++; return true; }
                return false;
            }
            if (dz >= 70.0f) { s_stats.prop_cull_culled++; return true; }
            return false;
        }
        if (spr <= 3.8f) {
            if (dz >= 65.0f) { s_stats.prop_cull_culled++; return true; }
            return false;
        }
        if (dz >= 80.0f) { s_stats.prop_cull_culled++; return true; }
        return false;
    }

    if (dz <= 65.0f || nz <= s_cfg.prop_cull_min_dist) {
        return false;
    }

    float ang_thresh = s_cfg.prop_cull_max_ang * s_st.pressure;
    if (spr < nz * ang_thresh) {
        s_stats.prop_cull_culled++;
        return true;
    }
    return false;
}

// Wave Q12: Tightened shadow-pass culling strictly on dense outdoor MainField
// (prop_dense_latched && prop_gov_level >= 2) using exact WorldCurve-invariant view-space
// distance from live camera target cam.at (|eye - at| along -Z):
//   - Small decorative props (0.01 < spr < 3.5u: weeds, flowers, small rocks, small fences,
//     small outdoor items) at dist_at > 32.0u (dist_at_sq > 1024.0f) -> cull shadow!
//   - Medium props (0.01 < spr < 8.0u, capped by max_spr) at dist_at > 55.0u
//     (dist_at_sq > 3025.0f) -> cull shadow!
// 100% NEVER culls Player (at cam.at -> dist_at ~= 0, skinned), Villagers (>= 8.0u, skinned),
// large trees, buildings, bridges, cliffs, waterfalls (>= 8.0u), or cloud shadows!
static inline bool perf_shadow_cam_target_prop_cull_cam(const PerfLiveCamSnap *cam,
                                                        const uint8_t *mem, uint32_t frustum_va,
                                                        float cx, float cy, float cz,
                                                        float spr, float max_spr) {
    if (!(spr > 0.01f) || spr >= 9.0f || spr > max_spr) {
        return false;
    }
    float cam_dist = cam->cam_dist;
    if (!isfinite(cam_dist)) {
        return false;
    }
    float vx = le_ldf32(mem + frustum_va + 0x0cu) +
               (((cx * le_ldf32(mem + frustum_va + 0x00u)) +
                 (cy * le_ldf32(mem + frustum_va + 0x04u))) +
                (cz * le_ldf32(mem + frustum_va + 0x08u)));
    float vy = le_ldf32(mem + frustum_va + 0x1cu) +
               (((cx * le_ldf32(mem + frustum_va + 0x10u)) +
                 (cy * le_ldf32(mem + frustum_va + 0x14u))) +
                (cz * le_ldf32(mem + frustum_va + 0x18u)));
    float nz = -(le_ldf32(mem + frustum_va + 0x2cu) +
                 (((cx * le_ldf32(mem + frustum_va + 0x20u)) +
                   (cy * le_ldf32(mem + frustum_va + 0x24u))) +
                  (cz * le_ldf32(mem + frustum_va + 0x28u))));
    if (!isfinite(vx) || !isfinite(vy) || !isfinite(nz)) {
        return false;
    }
    float dz = nz - cam_dist;
    float dist_at_sq = (vx * vx + vy * vy) + (dz * dz);
    if (!isfinite(dist_at_sq)) {
        return false;
    }
    // Wave Q13 + Wave W5.6: Tighten cam-target shadow-caster cull under gov >= 3 (100% 30 Hz shadows!):
    //   - 100% unconditional shadow shield for Player, Villagers/NPCs (skinned), Buildings/Tents/Bridges/Cliffs
    //     (spr >= 9.0f), and all near/mid Trees (spr < 9.0f within dist_at <= 36.0u, dist_at_sq <= 1296.0f).
    //   - gov >= 3: spr < 5.0f @ > 22.0u (484.0f) and distant static medium props/trees (5.0f <= spr < 9.0f) @ > 36.0u (1296.0f)
    //   - gov == 2: spr < 3.5f @ > 32.0u (1024.0f) and spr < 8.0f @ > 55.0u (3025.0f)
    bool gov3 = (perf_cpu_gov_level() >= 3u || perf_prop_gov_level() >= 3u);
    if (gov3) {
        if (spr < 5.0f && dist_at_sq > 484.0f) { // > 22.0u from camera target
            return true;
        }
        if (dist_at_sq > 1296.0f) { // 5.0f <= spr < 9.0f (capped by max_spr) && > 36.0u from camera target
            return true;
        }
        return false;
    }
    if (spr >= 8.0f) {
        return false;
    }
    if (spr < 3.5f && dist_at_sq > 1024.0f) { // > 32.0u from camera target
        return true;
    }
    if (dist_at_sq > 3025.0f) { // spr < 8.0f && > 55.0u from camera target
        return true;
    }
    return false;
}

static inline bool perf_shadow_cam_target_prop_cull(const uint8_t *mem, uint32_t frustum_va,
                                                    float cx, float cy, float cz,
                                                    float spr, float max_spr) {
    if (!(spr > 0.01f) || spr >= 9.0f || spr > max_spr) {
        return false;
    }
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam)) {
        return false;
    }
    return perf_shadow_cam_target_prop_cull_cam(&cam, mem, frustum_va, cx, cy, cz, spr, max_spr);
}

ACNH_HOT bool acnh_perf_should_cull_small_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                 float cx, float cy, float cz, float spr) {
    perf_ensure_init();
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool prop_dense   = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    bool base_island  = __atomic_load_n(&s_st.base_island_latched,  __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_small_prop_cull ||
        s_st.warmup_remaining > 0u || (!prop_dense && !base_island) ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0xe8ull)) {
        return false;
    }

    // 10u/tile calibrated cap: strictly enforces shadow_prop_max_radius (5.5f < 5.827 PlayerBody
    // < 7.071 FldUnit << 8.0 trees/buildings/villagers)!
    // Wave W.6 Rank #6: On dense outdoor MainField (prop_dense && eff_gov >= 3), also cull
    // mid-far small-medium props (5.5f < spr <= 7.5f) strictly beyond nz > 34.0u AND dist_at > 36.0u
    // (100% shielding Player at cam.at, Villagers, and all Trees/Houses/Cliffs/Tents > 7.5f!).
    if (!(spr > 0.01f)) {
        return false;
    }
    if (spr > s_cfg.shadow_prop_max_radius) {
        if (spr <= 7.5f && s_cfg.shadow_prop_max_radius >= 5.5f && prop_dense) {
            uint32_t eff_gov = dense_island ? perf_prop_gov_level() : 0u;
            if (__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) {
                eff_gov = 3u;
            }
            if (eff_gov >= 3u) {
                float mf_nz = 0.0f, mf_dz = 0.0f, mf_dist_at_sq = 0.0f;
                if (perf_small_prop_cam_at_coords(mem, frustum_va, cx, cy, cz,
                                                  &mf_nz, &mf_dz, &mf_dist_at_sq) &&
                    mf_nz > 34.0f && mf_dist_at_sq > 1296.0f) {
                    s_stats.shadow_prop_culled++;
                    return true;
                }
            }
        }
        return false;
    }

    float nz = perf_view_depth(mem, frustum_va, cx, cy, cz);
    if (!isfinite(nz)) {
        return false;
    }
    // Wave 71 + Wave I D3a: Behind-camera shadow-only tiny-clutter trim
    // (spr <= 3.8f && nz < -18.0f on prop_dense; spr <= 3.0f && nz < -28.0f on base_island).
    // Hard spr <= 5.5f shield above keeps trees/houses/villagers/Player 100% intact!
    if (prop_dense ? (spr <= 3.8f && nz < -18.0f)
                   : (spr <= 3.0f && nz < -28.0f)) {
        s_stats.shadow_prop_culled++;
        return true;
    }

    // Wave 71 latched dense-Island forward small-prop shadow cull + Wave C Governor + Wave I/O D1:
    //   - Hard spr <= 5.5f shield enforced above (Player 5.827, FldUnit 7.071, trees/villagers >= 8.0 NEVER culled!)
    //   - gov 0..1 (and prop_dense Flyover tier): micro <=1.8f, tiny <=3.8f @ 28u, med <=5.5f @ 44u
    //   - gov 2:    tiny <=3.8f @ 22u, med <=5.5f @ 36u
    //   - gov 3:    micro <=2.2f @ 8u (weeds/pebbles/flowers), tiny <=3.8f @ 14u, med <=5.5f @ 24u
    if (prop_dense) {
        if (spr <= 1.8f) {
            s_stats.shadow_prop_culled++;
            return true;
        }
        // Wave Q9 Cut R1-D1 + Cut R1-D6: Lock eff_gov = 3u whenever prop_dense_latched && cpu_governor
        // (decoupled from post-cull draws_ema >= 620!), and tighten continuous 30 Hz shadow clutter thresholds
        // (spr<=2.2f @ 0u, <=3.8f @ 6u, <=5.5f @ 12u; trees/buildings/tents/Player > 5.5f 100% shielded!).
        uint32_t eff_gov = dense_island ? perf_prop_gov_level() : 0u;
        if (__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) {
            eff_gov = 3u;
        }
        // Wave Q12: Close the nz <= 0 behind-camera gap for small (< 3.5u @ > 32u) &
        // medium-small (<= 5.5u @ > 55u) props from camera target on dense outdoor MainField!
        if (nz <= 0.0f && perf_prop_gov_level() >= 2u &&
            perf_shadow_cam_target_prop_cull(mem, frustum_va, cx, cy, cz, spr, s_cfg.shadow_prop_max_radius)) {
            s_stats.shadow_prop_culled++;
            return true;
        }
        float tiny_shd = (eff_gov >= 3u) ? 6.0f  : ((eff_gov == 2u) ? 22.0f : 28.0f);
        float med_shd  = (eff_gov >= 3u) ? 12.0f : ((eff_gov == 2u) ? 36.0f : 44.0f);
        float min_nz   = (eff_gov >= 3u && spr <= 2.2f) ? 0.0f
                       : ((spr <= 3.8f) ? tiny_shd : med_shd);
        if (nz < min_nz) {
            return false;
        }
        s_stats.shadow_prop_culled++;
        return true;
    }

    if (nz < s_cfg.shadow_prop_min_dist) {
        return false;
    }

    s_stats.shadow_prop_culled++;
    return true;
}

// Wave P/P.2 + Wave Q2: Sun-Direction-Aware Camera-Frustum Off-Screen Shadow Caster Culling.
// Called STRICTLY on main_vis == 0 (already off-screen!) shadow-only branches in
// game_hot_hle_t3.c (0x01761420 & 0x0166cf30). Never touches on-screen objects or
// giant landmarks (spr > 24.0f). Using the live directional sun light-ray vector L_v
// transformed into camera view space, any off-screen plane with outward normal n_k where
// dot(n_k, L_v) >= 0.20f (~11.5 deg strictly outward) proves cast shadows move strictly
// AWAY from the frustum (tight spr + 2.0f margin); up-sun/grazing/unknown planes retain
// the full generous guard band (16 + 1.1*spr behind, 18 + 1.1*spr sides, 95 + spr horizon)
// so every shadow casting INTO the camera frustum renders solidly at 30 Hz with ZERO flicker!
ACNH_HOT bool acnh_perf_should_cull_offscreen_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                     float cx, float cy, float cz, float spr) {
    perf_ensure_init();
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool prop_dense   = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_shadow_offscreen_cull ||
        s_st.warmup_remaining > 0u || (!dense_island && !prop_dense) ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0x144ull)) {
        return false;
    }

    bool ev_closeup = perf_outdoor_dialogue_ev_active_mem(mem);
    float max_spr = ev_closeup ? 32.0f : 24.0f;

    // Shield degenerate spheres and huge landmarks (> 24u normally; > 32u in close-up outdoor dialogue).
    if (!(spr > 0.01f) || spr > max_spr) {
        return false;
    }

    bool want_q12 = (prop_dense && perf_prop_gov_level() >= 2u && spr < 9.0f);
    PerfLiveCamSnap cam;
    bool has_cam = (ev_closeup || want_q12) ? perf_read_live_camera(&cam) : false;

    // Wave W2: Distance-bounded off-screen shadow culling during close-up outdoor dialogue:
    //   - spr <= 16.0f && dist_at > 40.0u (1600.0f) -> cull
    //   - spr <= 32.0f && dist_at > 55.0u (3025.0f) -> cull
    // Near landmarks (24u < spr <= 32u within <= 55u) remain shielded!
    if (ev_closeup) {
        float ev_nz = 0.0f, ev_dz = 0.0f, ev_dist_at_sq = 0.0f;
        if (has_cam && perf_small_prop_cam_at_coords_cam(&cam, mem, frustum_va, cx, cy, cz,
                                                         &ev_nz, &ev_dz, &ev_dist_at_sq)) {
            if ((spr <= 16.0f && ev_dist_at_sq > 1600.0f) ||
                (spr <= 32.0f && ev_dist_at_sq > 3025.0f)) {
                s_stats.shadow_offscreen_culled++;
                s_stats.shadow_prop_culled++;
                return true;
            }
        }
        if (spr > 24.0f) {
            return false;
        }
    }

    // Wave Q12 + Wave W5.6: Tighten off-screen shadow-pass culling strictly on dense outdoor MainField
    // (prop_dense_latched && prop_gov_level >= 2):
    //   - gov >= 3: spr < 5.0f @ > 22u, distant static medium props/trees (5.0f <= spr < 9.0f) @ > 36u.
    //   - gov == 2: spr < 3.5f @ > 32u, spr < 8.0f @ > 55u.
    // Player, Villagers/NPCs (skinned), Buildings/Tents/Bridges/Cliffs (>= 9.0f), and near/mid Trees (<= 36u) 100% shielded!
    if (want_q12 && has_cam &&
        perf_shadow_cam_target_prop_cull_cam(&cam, mem, frustum_va, cx, cy, cz, spr, 9.0f)) {
        s_stats.shadow_offscreen_culled++;
        s_stats.shadow_prop_culled++;
        return true;
    }

    float r00 = le_ldf32(mem + frustum_va + 0x00u);
    float r01 = le_ldf32(mem + frustum_va + 0x04u);
    float r02 = le_ldf32(mem + frustum_va + 0x08u);
    float r10 = le_ldf32(mem + frustum_va + 0x10u);
    float r11 = le_ldf32(mem + frustum_va + 0x14u);
    float r12 = le_ldf32(mem + frustum_va + 0x18u);
    float r20 = le_ldf32(mem + frustum_va + 0x20u);
    float r21 = le_ldf32(mem + frustum_va + 0x24u);
    float r22 = le_ldf32(mem + frustum_va + 0x28u);

    float vz = le_ldf32(mem + frustum_va + 0x2cu) +
               (((r20 * cx) + (r21 * cy)) + (r22 * cz));
    float nz = -vz;
    if (!isfinite(nz)) {
        return false;
    }

    float l_vx = 0.0f, l_vy = 0.0f, l_vz = 0.0f;
    float sun_lx = 0.0f, sun_ly = 0.0f, sun_lz = 0.0f;
    bool has_sun = perf_read_sun_dir(&sun_lx, &sun_ly, &sun_lz);
    if (has_sun) {
        l_vx = ((sun_lx * r00) + (sun_ly * r01)) + (sun_lz * r02);
        l_vy = ((sun_lx * r10) + (sun_ly * r11)) + (sun_lz * r12);
        l_vz = ((sun_lx * r20) + (sun_ly * r21)) + (sun_lz * r22);
        if (!isfinite(l_vx) || !isfinite(l_vy) || !isfinite(l_vz)) {
            has_sun = false;
        }
    }

    // Wave Q9 Cut R1-D6 + Wave Q14 Rank 6 + Wave Q16 A#4 + Wave W5.6: Tighten off-screen shadow margins under eff_prop_gov == 3
    // (100% continuous 30 Hz shadows!):
    //   - spr <=  9.0f: horizon 24u -> 18u, side 6.5u
    //   - spr <= 12.0f: horizon 24u, side 6.5u (Buildings/Tents/Bridges/Cliffs >= 9.0f keep full 24u/38u margins!)
    bool gov3 = (prop_dense && __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) ||
                perf_prop_gov_level() >= 3u;
    float back_base    = gov3 ? 8.0f  : 12.0f;
    float horizon_base = gov3
                             ? ((spr <= 9.0f) ? 18.0f : ((spr <= 12.0f) ? 24.0f : 38.0f))
                             : 48.0f;
    float side_base    = gov3 ? ((spr <= 12.0f) ? 6.5f  : 9.0f)  : 13.0f;

    // 1. Behind camera (near-plane outward normal = (0, 0, +1) in view space where nz = -vz):
    //    down-sun (l_vz >= 0.20f) casts strictly further behind camera -> tight (spr + 2.0f);
    //    up-sun or unknown sun keeps (back_base + 1.1f * spr) margin.
    float tight_margin = spr + 2.0f;
    float back_margin  = (has_sun && l_vz >= 0.20f) ? tight_margin : (back_base + 1.1f * spr);
    if (nz < -back_margin) {
        s_stats.shadow_offscreen_culled++;
        s_stats.shadow_prop_culled++;
        return true;
    }

    // 2. Far beyond curved-world horizon (Cut R1-D6: 48u -> 38u at gov3)
    if (nz > (horizon_base + spr)) {
        s_stats.shadow_offscreen_culled++;
        s_stats.shadow_prop_culled++;
        return true;
    }

    // 3. Outside any of the 4 view-space side frustum planes (+0x104..+0x140):
    //    outward normal n_k with dot(n_k, L_v) >= 0.20f -> down-sun tight (spr + 2.0f) margin;
    //    up-sun / grazing / unknown -> (side_base + 1.1f * spr) margin (Cut R1-D6: 13u -> 9u at gov3).
    float vx = le_ldf32(mem + frustum_va + 0x0cu) +
               (((cx * r00) + (cy * r01)) + (cz * r02));
    float vy = le_ldf32(mem + frustum_va + 0x1cu) +
               (((cx * r10) + (cy * r11)) + (cz * r12));
    float full_side_margin = side_base + 1.1f * spr;
    for (uint32_t k = 0u; k < 4u; k++) {
        float nx  = le_ldf32(mem + frustum_va + 0x104u + k * 12u);
        float ny  = le_ldf32(mem + frustum_va + 0x108u + k * 12u);
        float nzp = le_ldf32(mem + frustum_va + 0x10cu + k * 12u);
        if (nx == 0.0f && ny == 0.0f && nzp == 0.0f) continue;
        float d = (((vx * nx) + (vy * ny)) + (vz * nzp)) -
                  le_ldf32(mem + frustum_va + 0x134u + (k << 2));
        float side_margin = full_side_margin;
        if (has_sun) {
            float dot_out = ((nx * l_vx) + (ny * l_vy)) + (nzp * l_vz);
            if (isfinite(dot_out) && dot_out >= 0.20f) {
                side_margin = tight_margin;
            }
        }
        if (isfinite(d) && d > side_margin) {
            s_stats.shadow_offscreen_culled++;
            s_stats.shadow_prop_culled++;
            return true;
        }
    }

    return false;
}

// Wave W.6 Rank #2: Per-frame conservative 4x4 block off-screen shadow reject parameters for t11_wk.c.
// Active strictly when dense outdoor Island gov >= 3 and enable_shadow_offscreen_cull is enabled
// (matching acnh_perf_should_cull_offscreen_shadow gov3 margins 1:1 with zero shadow change!).
bool acnh_perf_offscreen_shadow_blk_params(bool *out_has_sun, float *out_lx, float *out_ly, float *out_lz) {
    if (out_has_sun) *out_has_sun = false;
    if (out_lx) *out_lx = 0.0f;
    if (out_ly) *out_ly = 0.0f;
    if (out_lz) *out_lz = 0.0f;
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) {
        return false;
    }
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool prop_dense   = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_shadow_offscreen_cull ||
        s_st.warmup_remaining > 0u || (!dense_island && !prop_dense)) {
        return false;
    }
    bool gov3 = (prop_dense && __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) ||
                perf_prop_gov_level() >= 3u;
    if (!gov3) {
        return false;
    }
    float lx = 0.0f, ly = 0.0f, lz = 0.0f;
    bool has_sun = perf_read_sun_dir(&lx, &ly, &lz);
    if (out_has_sun) *out_has_sun = has_sun;
    if (has_sun) {
        if (out_lx) *out_lx = lx;
        if (out_ly) *out_ly = ly;
        if (out_lz) *out_lz = lz;
    }
    return true;
}

// Wave Q9 Cut R1-D6 + Wave Q10 D10-2: On-screen far-horizon shadow cutoff for WorldField
// (t3.c:2254) and FieldUnit (t3.c:2415) beyond C1 shadow fade on 384x384:
//   - spr <= 8.5f:  nz > 45.0f (Wave Q9 R1-D6)
//   - spr <= 16.5f: nz > 50.0f (Wave Q10 D10-2: far-horizon trees/cliffs/terrain beyond C1 fade)
// Clears ONLY shadow visibility (ZERO main-pass effect; continuous 30 Hz shadows 100% intact;
// ALL trees/cliffs/buildings/tents/Player/NPCs within nz <= 50.0f cast 100% solid 30 Hz shadows!).
ACNH_HOT bool acnh_perf_should_cull_far_horizon_shadow(const uint8_t *mem, uint32_t frustum_va,
                                                       float cx, float cy, float cz, float spr) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) {
        return false;
    }
    bool prop_dense = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
    bool ev_closeup = perf_outdoor_dialogue_ev_active_mem(mem);
    if (!s_cfg.enabled || !s_cfg.enable_shadow_offscreen_cull ||
        s_st.warmup_remaining > 0u || (!prop_dense && !ev_closeup) ||
        !__atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED) ||
        !mem || frustum_va == 0u || !perf_va_ok((uint64_t)frustum_va, 0x30ull)) {
        return false;
    }
    if (!(spr > 0.01f)) {
        return false;
    }
    // Wave W2: Close-up outdoor dialogue far-horizon shadow culling with strict <= 40u foreground shield!
    if (ev_closeup) {
        if (spr > 24.0f) {
            return false;
        }
        float ev_nz = 0.0f, ev_dz = 0.0f, ev_dist_at_sq = 0.0f;
        if (!perf_small_prop_cam_at_coords(mem, frustum_va, cx, cy, cz, &ev_nz, &ev_dz, &ev_dist_at_sq)) {
            return false;
        }
        if (ev_dist_at_sq <= 1600.0f) {
            return false; // <= 40u 100% shielded!
        }
        if ((spr <= 16.5f && ev_dist_at_sq > 1600.0f) ||
            (spr <= 24.0f && ev_dist_at_sq > 3025.0f)) {
            s_stats.shadow_prop_culled++;
            return true;
        }
        return false;
    }
    if (spr > 16.5f) {
        return false;
    }
    // Wave Q12 + Wave W5.6: Tighten on-screen WorldField/FieldUnit shadow-pass culling strictly on dense
    // outdoor MainField (prop_dense_latched && prop_gov_level >= 2):
    //   - gov >= 3: spr < 5.0f @ > 22u, distant static medium props/trees (5.0f <= spr < 9.0f) @ > 36u.
    //   - gov == 2: spr < 3.5f @ > 32u, spr < 8.0f @ > 55u.
    // Buildings/Tents/Bridges/Cliffs (>= 9.0f), Player, Villagers, and near/mid Trees (<= 36u) 100% shielded!
    if (perf_prop_gov_level() >= 2u && spr < 9.0f &&
        perf_shadow_cam_target_prop_cull(mem, frustum_va, cx, cy, cz, spr, 9.0f)) {
        s_stats.shadow_prop_culled++;
        return true;
    }
    bool gov3 = (perf_cpu_gov_level() >= 3u || perf_prop_gov_level() >= 3u);
    // Wave Q13 + Wave Q14 Rank 6 + Wave Q16 A#4: Tighten far-horizon shadow cutoff under gov >= 3 (30 Hz crisp nearby shadows):
    //   spr <= 8.5f  -> nz > 22.0f (else 45.0f)
    //   spr <= 16.5f -> nz > 28.0f (else 50.0f)
    float min_nz = gov3 ? ((spr <= 8.5f) ? 22.0f : 28.0f)
                        : ((spr <= 8.5f) ? 45.0f : 50.0f);
    float nz = perf_view_depth(mem, frustum_va, cx, cy, cz);
    if (!isfinite(nz) || nz <= min_nz) {
        return false;
    }
    s_stats.shadow_prop_culled++;
    return true;
}

// Wave Q2 + Wave Q6 G1: Shadow-only skip of flat FieldUnit terrain tiles in DepthShadow
// Empirically verified against ALL 13 FldUnit*.Nin_NX_NVN.zs BFRES archives in ACNH v1.0.0:
//   - Level-0 flat Base_0 / Road overlays (wy<=0.5, |local_y|<=0.25, spr<=7.20) & River8A_0 riverbed (local_y<=-11.5)
//   - Wave Q6 G1.1: Recessed flat FldUnitRiver bank slabs (wy<=0.5, local_y in [-6.5..-4.5], spr in [8.5..9.8])
//   - Wave Q6 G1.2: Far or off-screen Level 1-3 flat plateau tiles (wy>=14.5, |local_y|<=0.25, spr<=7.20, !main_vis || nz>45)
//   - Strictly disjoint from ALL 44 FldUnitCliff (cy=-7.5..-7.3, r=10.3..10.5, wy>=15),
//     ALL 47 FldUnitFall (cy=-15.7..-12.9, r=14.2..16.4, wy>=15), near on-screen cliff-rim plateaus, and river water!
ACNH_HOT bool acnh_perf_should_skip_flat_terrain_shadow(float wy, float local_y, float spr,
                                                        bool main_vis, float nz) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) {
        return false;
    }
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool prop_dense   = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    bool dense_draws  = __atomic_load_n(&s_st.dense_draws_latched,  __ATOMIC_RELAXED);
    bool base_island  = __atomic_load_n(&s_st.base_island_latched,  __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.enable_shadow_offscreen_cull ||
        s_st.warmup_remaining > 0u ||
        (!dense_island && !prop_dense && !dense_draws && !base_island)) {
        return false;
    }
    if (!isfinite(wy) || !isfinite(local_y) || !isfinite(spr)) {
        return false;
    }
    bool skip = false;
    if (wy >= -20.0f && wy <= 0.5f) {
        if (spr > 0.1f && spr <= 7.20f) {
            bool is_flat_ground   = (local_y >= -0.25f && local_y <= 0.25f);
            bool is_flat_riverbed = (local_y <= -11.5f);
            if (is_flat_ground || is_flat_riverbed) {
                skip = true;
            }
        } else if (local_y >= -6.5f && local_y <= -4.5f && spr >= 8.5f && spr <= 9.8f) {
            // Wave Q6 G1.1: Recessed flat FldUnitRiver bank slab
            skip = true;
        }
    } else if (wy >= 14.5f && fabsf(local_y) <= 0.25f && spr > 0.1f && spr <= 7.20f) {
        // Wave Q6 G1.2 + Wave Q9 Cut R1-D6: Far or off-screen Level 1-3 flat plateau tile
        // (cliff walls FldUnitCliff r=10.3-10.5 & near rims <= 18u at gov3 untouched!)
        bool gov3 = (prop_dense && __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) ||
                    perf_prop_gov_level() >= 3u;
        float plateau_nz = gov3 ? 18.0f : 28.0f;
        if (!main_vis || (isfinite(nz) && nz > plateau_nz)) {
            skip = true;
        }
    }
    if (!skip) {
        return false;
    }
    s_stats.shadow_offscreen_culled++;
    s_stats.shadow_prop_culled++;
    return true;
}

ACNH_HOT void acnh_perf_note_shadow_prop_culled(void) {
    perf_ensure_init();
    s_stats.shadow_prop_culled++;
}

// Wave B2 L1 + Wave I D1 + Wave W4.8 Opt 1: Projected-texel small-caster culling gate (1 lwz!).
ACNH_HOT bool acnh_perf_shadow_small_caster_enabled(void) {
    return (acnh_perf_fast_flags() & ACNH_PF_SHD_SMALL_CASTER) != 0u;
}

// Wave B2 L1: Pure projected-texel small-caster decision on a cascade of world width `casc_width`
// and shadow map resolution `map_res` (512x512 or 768x768 on Wii U):
//   - Hard radius shield: NEVER culls spr >= 5.5f (PlayerBody=5.827, FldUnit=7.071, trees/villagers>=8.0).
//   - Micro-caster shield: culls tiny clutter spr < 1.2f OR projected diameter < 1.3 texels (C0) / < 1.8 texels (C1+).
ACNH_HOT bool acnh_perf_should_cull_shadow_texel(float spr, float casc_width, float map_res, uint32_t cascade_idx) {
    if (!acnh_perf_shadow_small_caster_enabled()) {
        return false;
    }
    if (!isfinite(spr) || !(spr > 0.01f) || spr >= 5.5f) {
        return false;
    }
    if (spr < 1.2f) {
        return true;
    }
    if (!isfinite(casc_width) || !isfinite(map_res) || casc_width <= 1.0f || map_res < 64.0f) {
        return false;
    }
    float texel_world_size = casc_width / map_res;
    float proj_texels      = (2.0f * spr) / texel_world_size;
    float min_texels       = (cascade_idx == 0u) ? 1.3f : 1.8f;
    // Under sustained dense-Island CPU/geometry pressure (gov >= 2) or Flyover draw pressure (P3.1),
    // raise sub-texel threshold for tiny clutter (C0: spr < 3.5f -> 10/15tx; Wave Q4 G4 C1+:
    // spr < 4.8f -> >= 8.0tx). Player/Villagers/Trees/Houses (>= 5.5f) remain 100% shielded!
    // Wave Q9 Cut R1-D1: Lock eff_gov = 3u whenever prop_dense_latched && cpu_governor
    // (decoupled from post-cull draws_ema >= 620!). Player/Villagers/Trees/Houses (>= 5.5f) 100% shielded!
    bool prop_dense = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
    uint32_t eff_gov = perf_cpu_gov_level();
    uint32_t pgov    = perf_prop_gov_level();
    if (pgov > eff_gov) eff_gov = pgov;
    if (prop_dense && __atomic_load_n(&s_cpu_governor, __ATOMIC_RELAXED)) {
        eff_gov = 3u;
    }
    if (eff_gov >= 2u) {
        if (spr < 3.5f) {
            float gov_min = (eff_gov >= 3u) ? 15.0f : 10.0f;
            if (gov_min > min_texels) min_texels = gov_min;
        } else if (cascade_idx >= 1u && spr < 4.8f) {
            if (8.0f > min_texels) min_texels = 8.0f;
        }
    }
    // Wave W.6 (Wave B2 L1 768x768 recalibration): min_texels was calibrated at 512x512;
    // scale proportionally when map_res > 512 (e.g. 1.5x at 768x768) to preserve physical
    // world-size clutter cutoff while keeping spr >= 5.5f 100% shielded!
    if (map_res > 512.0f) {
        min_texels *= (map_res / 512.0f);
    }
    return proj_texels < min_texels;
}

ACNH_HOT void acnh_perf_note_shadow_l1_texel_culled(void) {
    perf_ensure_init();
    s_stats.shadow_l1_texel_culled++;
    s_stats.shadow_prop_culled++;
}

// ============================================================================
// 1D. Lockstep WorldAoMap CPU Gate:
//     0x017a0d00 (WorldAoMap::setCenter) + 0x0179fb50 (WorldAoMap::drawImpl)
// ============================================================================

static inline bool perf_worldao_scene_eligible(void) {
    return (s_st.last_frame_draws >= 250u) ||
           perf_interior_pressure(0.50f);
}

void hle_perf_worldao_set_center(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WORLDAO_SET_CENTER);
    if (!orig) return;

    uint64_t fc  = (uint64_t)perf_cur_frame();
    uint64_t obj = c->x[0];
    uint64_t pos = c->x[1];
    bool pos_valid = perf_va_ok(pos, 12ull);
    if (pos_valid) {
        float lx = le_ldf32(c->mem + (uint32_t)pos + 0u);
        float ly = le_ldf32(c->mem + (uint32_t)pos + 4u);
        float lz = le_ldf32(c->mem + (uint32_t)pos + 8u);
        if (isfinite(lx) && isfinite(ly) && isfinite(lz)) {
#if defined(__WIIU__) && !defined(ACNH_PERF_HOOKS_STANDALONE)
            if (__builtin_expect(wiiu_current_core() != 1, 0)) {
                __atomic_store_n(&s_center_non_c1_writer, 1u, __ATOMIC_RELAXED);
            }
#endif
            __atomic_fetch_add(&s_center_seq, 1u, __ATOMIC_ACQ_REL);
            s_st.live_center_x = lx;
            s_st.live_center_y = ly;
            s_st.live_center_z = lz;
            __atomic_fetch_add(&s_center_seq, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_st.has_live_center, true, __ATOMIC_RELEASE);
        }
    }
    bool va_valid = perf_va_ok(obj, 0x740ull) && pos_valid;
    bool prev_wao_skip = s_st.worldao_skip_this_frame;
    s_st.last_worldao_eval_frame = fc;
    s_st.worldao_cut_this_frame  = false;

    if (!s_cfg.enabled || !s_cfg.gate_worldao ||
        perf_worldao_in_warmup() ||
        !perf_worldao_scene_eligible() ||
        !s_st.has_worldao_drawn ||
        obj != s_st.last_worldao_obj ||
        s_st.last_worldao_heap_epoch != perf_scene_destroy_epoch() ||
        !va_valid) {
        s_st.worldao_skip_this_frame = false;
        if (prev_wao_skip) perf_recompute_fast_flags();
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
        if (prev_wao_skip) perf_recompute_fast_flags();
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

    // Wave Q5 C3 + Wave Q8 Cut B1: Raise outdoor worldao_cut_dist (24u -> 48u) whenever
    // prop_dense_latched || dense_draws_latched || draws_ema >= 550 so Flyover & outdoor Island
    // don't trigger repeated WorldAoMap cut spikes!
    float eff_cut_dist = s_cfg.worldao_cut_dist;
    bool prop_dense_wao  = __atomic_load_n(&s_st.prop_dense_latched,  __ATOMIC_RELAXED);
    bool dense_draws_wao = __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
    if ((prop_dense_wao || dense_draws_wao || s_st.draws_ema >= 550.0f) &&
        eff_cut_dist < 48.0f) {
        eff_cut_dist = 48.0f;
    }
    bool pos_cut = (dist_mem >= eff_cut_dist || dist >= eff_cut_dist);
    bool cam_cut = perf_cam_cut_active();
    if (pos_cut || cam_cut) {
        if (pos_cut) s_stats.worldao_cuts++;
        s_st.worldao_skip_this_frame = false;
        s_st.worldao_cut_this_frame  = true;
        if (prev_wao_skip) perf_recompute_fast_flags();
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
    uint32_t eff_base = s_st.worldao_deferred_draw ? s_cfg.worldao_cadence_moving : cadence;
    // Strict Phase-Lock (legacy 15Hz shadow) + Wave B2 L4 frame % 3 phase-stagger (WorldAoMap = slot 1):
    // guarantees WorldAoMap (+1,334 draws) NEVER stacks on EnvMap or Cascade-1 refresh!
    bool interval_skip = (!s_st.worldao_deferred_draw && elapsed < (uint64_t)cadence);
    bool shadow_defer  = perf_shadow_phase_lock_defer(fc);
    bool peer_ran      = (s_st.last_envmap_run_cur_frame == fc) ||
                         (s_st.last_c1_run_cur_frame == fc);
    bool phase_defer   = !interval_skip && !shadow_defer &&
                         perf_phase_stagger_defer(fc, ACNH_PHASE_SLOT_WORLDAO, elapsed, eff_base, peer_ran);
    if (cadence > 1u && (interval_skip || shadow_defer || phase_defer)) {
        if (phase_defer) {
            s_st.worldao_deferred_draw = true;
            s_stats.phase_stagger_defers++;
        }
        s_st.worldao_skip_this_frame = true;
        if (!prev_wao_skip) perf_recompute_fast_flags();
        return;
    }

    s_st.worldao_skip_this_frame = false;
    if (prev_wao_skip) perf_recompute_fast_flags();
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
    uint64_t fc  = (uint64_t)perf_cur_frame();
    bool eligible = perf_worldao_scene_eligible();
    if (s_cfg.enabled && s_cfg.gate_worldao &&
        eligible &&
        s_st.has_worldao_drawn &&
        obj == s_st.last_worldao_obj &&
        s_st.last_worldao_heap_epoch == perf_scene_destroy_epoch() &&
        !perf_worldao_in_warmup()) {
        if (s_st.worldao_skip_this_frame) {
            s_stats.worldao_skips++;
            __atomic_store_n(&s_st.worldao_skips_u32, (uint32_t)s_stats.worldao_skips, __ATOMIC_RELAXED);
            return;
        }
        // Strict Phase-Lock + Wave B2 L4 guard if DepthShadow/EnvMap/C1 ran between setCenter and drawImpl:
        // defer without advancing last_worldao_draw_frame so next open slot runs cleanly!
        uint64_t elapsed = (fc >= s_st.last_worldao_draw_frame)
                           ? (fc - s_st.last_worldao_draw_frame)
                           : (uint64_t)s_cfg.worldao_cadence_moving;
        bool peer_ran    = (s_st.last_envmap_run_cur_frame == fc) ||
                           (s_st.last_c1_run_cur_frame == fc);
        bool shd_defer   = !s_st.worldao_cut_this_frame && perf_shadow_phase_lock_defer(fc);
        bool ph_defer    = !s_st.worldao_cut_this_frame && !shd_defer &&
                           perf_phase_stagger_defer(fc, ACNH_PHASE_SLOT_WORLDAO, elapsed,
                                                    s_cfg.worldao_cadence_moving, peer_ran);
        if (shd_defer || ph_defer) {
            if (ph_defer) s_stats.phase_stagger_defers++;
            s_st.worldao_deferred_draw = true;
            s_stats.worldao_skips++;
            __atomic_store_n(&s_st.worldao_skips_u32, (uint32_t)s_stats.worldao_skips, __ATOMIC_RELAXED);
            return;
        }
    }

    bool prev_wao_drawn = s_st.has_worldao_drawn;
    bool prev_wao_skip  = s_st.worldao_skip_this_frame;
    orig(c);
    s_st.last_worldao_obj           = obj;
    s_st.last_worldao_heap_epoch    = perf_scene_destroy_epoch();
    s_st.last_worldao_draw_frame    = fc;
    s_st.last_worldao_run_cur_frame = fc;
    s_st.has_worldao_drawn          = true;
    s_st.worldao_cut_this_frame     = false;
    s_st.worldao_deferred_draw      = false;
    s_st.worldao_skip_this_frame    = eligible;
    s_stats.worldao_runs++;
    if (!prev_wao_drawn || prev_wao_skip != eligible) {
        perf_recompute_fast_flags();
    }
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
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_0174d230;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_ENV_PALETTE_CALC);
#endif
    if (!orig) return;

    uint64_t obj = c->x[0];
    if (!s_cfg.enabled || !s_cfg.gate_env_palette ||
        s_st.warmup_remaining > 0u ||
        perf_effective_draws() < ACNH_PHASE2_MIN_DRAWS ||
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
    uint64_t fc  = (uint64_t)perf_cur_frame();
    uint32_t ep  = perf_combined_scene_epoch();

    EnvPaletteCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_ENVPAL_CACHE_SLOTS; i++) {
        if (s_st.envpal_cache[i].epoch == ep && s_st.envpal_cache[i].obj_va == obj) {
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
            if (s_st.envpal_cache[i].epoch != ep) { victim = i; break; }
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
    slot->epoch          = ep;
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
    GuestFn impl = hle_game_0178e580;
#else
    GuestFn impl = dispatch_lookup(ACNH_PERF_VA_SKY_ATMO_CALC);
#endif
    if (!impl) return;

    uint64_t obj = c->x[0];
    float dx = v_getf32(&c->v[0], 0);
    float dy = v_getf32(&c->v[1], 0);
    float dz = v_getf32(&c->v[2], 0);

    bool opaque_2d = (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
    if (!s_cfg.enabled || !s_cfg.gate_sky_atmo ||
        s_st.warmup_remaining > 0u ||
        (!opaque_2d && s_st.last_frame_draws < s_cfg.scene_3d_draw_threshold) ||
        obj == 0ull || !isfinite(dx) || !isfinite(dy) || !isfinite(dz)) {
        s_stats.sky_atmo_runs++;
        impl(c);
        return;
    }

    uint64_t fc = (uint64_t)perf_cur_frame();
    uint32_t ep = perf_combined_scene_epoch();
    SkyAtmoCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_SKY_ATMO_CACHE_SLOTS; i++) {
        if (s_st.sky_atmo_cache[i].epoch == ep && s_st.sky_atmo_cache[i].obj_va == obj) {
            slot = &s_st.sky_atmo_cache[i];
            break;
        }
    }

    if (slot != NULL && opaque_2d) {
        v_set32(&c->v[0], slot->out_v0);
        v_set32(&c->v[1], slot->out_v1);
        v_set32(&c->v[2], slot->out_v2);
        v_set32(&c->v[3], slot->out_v3);
        s_stats.sky_atmo_skips++;
        return;
    }

    if (slot != NULL &&
        !perf_cam_cut_active() &&
        fabsf(dx - slot->in_x) < 1e-4f &&
        fabsf(dy - slot->in_y) < 1e-4f &&
        fabsf(dz - slot->in_z) < 1e-4f &&
        slot->consec_skips < 2u &&
        fc >= slot->last_run_frame &&
        (fc - slot->last_run_frame) <= 2ull) {
        slot->consec_skips++;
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
        slot = (s_st.sky_atmo_cache[0].epoch != ep ||
                (s_st.sky_atmo_cache[1].epoch == ep &&
                 s_st.sky_atmo_cache[0].last_run_frame <= s_st.sky_atmo_cache[1].last_run_frame))
               ? &s_st.sky_atmo_cache[0] : &s_st.sky_atmo_cache[1];
    }
    slot->obj_va         = obj;
    slot->last_run_frame = fc;
    slot->consec_skips   = 0u;
    slot->in_x           = dx;
    slot->in_y           = dy;
    slot->in_z           = dz;
    slot->out_v0         = f32_bits(v_getf32(&c->v[0], 0));
    slot->out_v1         = f32_bits(v_getf32(&c->v[1], 0));
    slot->out_v2         = f32_bits(v_getf32(&c->v[2], 0));
    slot->out_v3         = f32_bits(v_getf32(&c->v[3], 0));
    slot->epoch          = ep;
}

// 5C. Fish / Insect Spawn Scanners (0x0159bc70, 0x015b98b0, 0x015ba4c0):
// Disassembly proof:
//   - 0x0159bc70 (0x0159bd3c / 0x0159bd50): returns w0 = 0 on no-spawn, writes no out-params!
//   - 0x015b98b0 (0x015b99d0..0x015b99d8) & 0x015ba4c0 (0x015ba5e0..0x015ba5e8):
//     on no-spawn, BOTH write *(uint32_t *)x1 = 0xfffe AND return w0 = 0!
//   - Wave Q14.2 Cut #4: Decimated to 6 Hz (1/5) under draws >= 300 && pres >= 0.35,
//     3 Hz (1/10) at perf_effective_draws() >= 400 || gov >= 2, and 2 Hz (1/15) under gov >= 3,
//     with camera-cut instant refresh! Insects/fish actors stay 100% 30 Hz serial; this ONLY scans empty tiles!
static inline bool perf_should_skip_spawner(void) {
    if (!s_cfg.enabled || !s_cfg.gate_spawners || s_st.warmup_remaining > 0u) {
        return false;
    }
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        return true;
    }
    if (perf_effective_draws() < ACNH_PHASE2_MIN_DRAWS ||
        s_st.pressure < 0.35f ||
        perf_cam_cut_active()) {
        return false;
    }
    uint32_t fc   = perf_cur_frame();
    uint32_t cgov = perf_cpu_gov_level();
    uint32_t pgov = perf_prop_gov_level();
    uint32_t gov  = (cgov > pgov) ? cgov : pgov;
    if (gov >= 3u) {
        return (fc % 30u) != 0u;
    }
    if (perf_effective_draws() >= 400u || gov >= 2u) {
        return (fc % 10u) != 0u;
    }
    return (fc % 5u) != 0u;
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
    uint64_t fc  = (uint64_t)perf_cur_frame();
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled && s_cfg.gate_weather_clear &&
        s_st.has_weather_run &&
        obj == s_st.last_weather_obj &&
        s_st.last_weather_heap_epoch == perf_scene_destroy_epoch()) {
        s_st.last_weather_skip_frame = fc;
        s_st.has_weather_skip        = true;
        s_stats.weather_skips++;
        return;
    }
    // Wave Q4 Arch 1 Rank 1: Enable WeatherMgr::calcWind 6 Hz post-warmup across ALL 3D scenes
    // (Airport/interiors/Flyover/Island) with instant gust, date/hour, and camera-cut refresh!
    if (!s_cfg.enabled || !s_cfg.gate_weather_clear ||
        s_st.warmup_remaining > 0u ||
        s_st.last_frame_draws < s_cfg.scene_3d_draw_threshold ||
        perf_cam_cut_active() ||
        !perf_va_ok(obj, 0x653d4ull)) {
        s_st.has_weather_skip = false;
        s_stats.weather_runs++;
        orig(c);
        if (s_st.has_weather_run) {
            s_st.last_weather_frame = fc;
        }
        return;
    }

    uint32_t obj32     = (uint32_t)obj;
    uint32_t date_word = le_ld32(c->mem + obj32 + 0x651d8u);
    uint8_t  hour_byte = le_ld8(c->mem + obj32 + 0x651dcu);
    float    wind      = le_ldf32(c->mem + obj32 + 0x653ccu);

    uint32_t wth_hep    = perf_scene_destroy_epoch();
    uint32_t wth_cgov   = perf_cpu_gov_level();
    uint32_t wth_pgov   = perf_prop_gov_level();
    uint32_t wth_gov    = (wth_cgov > wth_pgov) ? wth_cgov : wth_pgov;
    bool     wind_ok    = isfinite(wind) && isfinite(s_st.last_weather_wind);
    float    wind_delta = wind_ok ? fabsf(wind - s_st.last_weather_wind) : 1e9f;
    uint64_t wthr_cad   = (acnh_perf_indoor_pressure_active() ||
                           (wth_gov >= 3u && wind_delta < 0.15f)) ? 10ull : 5ull;
    if (s_st.has_weather_run &&
        obj == s_st.last_weather_obj &&
        s_st.last_weather_heap_epoch == wth_hep &&
        date_word == s_st.last_weather_date_word &&
        hour_byte == s_st.last_weather_hour &&
        wind_ok &&
        wind_delta < 0.25f &&
        fc >= s_st.last_weather_frame &&
        (fc - s_st.last_weather_frame) < wthr_cad) {
        s_st.last_weather_skip_frame = fc;
        s_st.has_weather_skip        = true;
        s_stats.weather_skips++;
        return;
    }

    s_st.has_weather_skip = false;
    bool prev_has_w = s_st.has_weather_run && (obj == s_st.last_weather_obj) &&
                      (s_st.last_weather_heap_epoch == wth_hep);
    uint32_t prev_date = s_st.last_weather_date_word;
    uint8_t  prev_hour = s_st.last_weather_hour;
    float    prev_wind = s_st.last_weather_wind;
    s_stats.weather_runs++;
    orig(c);
    float new_wind = le_ldf32(c->mem + obj32 + 0x653ccu);
    if (prev_has_w &&
        (date_word != prev_date || hour_byte != prev_hour ||
         (isfinite(new_wind) && isfinite(prev_wind) && fabsf(new_wind - prev_wind) >= 0.25f))) {
        s_st.sky_env_weather_dirty = true;
    }
    s_st.last_weather_obj        = obj;
    s_st.last_weather_heap_epoch = perf_scene_destroy_epoch();
    s_st.last_weather_frame      = fc;
    s_st.last_weather_date_word = date_word;
    s_st.last_weather_hour      = hour_byte;
    s_st.last_weather_wind      = new_wind;
    s_st.has_weather_run        = true;
}

// 5E. WaterModelMgr Wave Mesh Worker (0x01715bf0):
// Disassembly proof (0x01715bf0..0x017161cc + draw 0x017191c0..0x017193ac):
//   - Returns w0 = 1 (orr w0, wzr, #1 @ 0x01716198).
//   - Updates ping-pong ring slot [x0+0x699]/[x0+0x6e0], wave tile count [x0+0x700],
//     and entries [x0+0x6f8].
//   - Draw (0x017191c0) ONLY reads [x0+0x699] and [x0+0x700] without advancing the ring!
//   - Wave Q14.2 Cut #4:
//       * No water in view (view0+0x401 & 0x20 == 0: Broadcast/dry plaza/interior): cadence 8 (3.75 Hz),
//         with instant 0-frame refresh the moment water re-enters view or on camera cut!
//       * Dense outdoor Island under gov >= 3: cadence 3 (10 Hz smooth wave mesh; 0x017191c0 draw stays 30 Hz!).
//       * Otherwise (gate_water_wave || prop_gov >= 2, draws >= 300, pres >= 0.35): cadence 2 (15 Hz).
void acnh_perf_gate_water_wave(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WATER_WAVE_CALC);
    if (!orig) return;

    uint64_t obj      = c->x[0];
    uint64_t fc       = (uint64_t)perf_cur_frame();
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled &&
        s_st.has_water_run &&
        obj != 0ull && obj == s_st.last_water_obj &&
        s_st.last_water_heap_epoch == perf_scene_destroy_epoch()) {
        c->x[0] = 1ull;
        s_stats.water_wave_skips++;
        return;
    }
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
                        __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
    uint32_t cgov     = perf_cpu_gov_level();
    uint32_t pgov     = perf_prop_gov_level();
    uint32_t gov      = (cgov > pgov) ? cgov : pgov;
    bool cam_cut      = perf_cam_cut_active();

    bool water_vis_known = false;
    bool water_visible   = true;
    {
        uint32_t wvp = __atomic_load_n(&s_st.water_vis_packed, __ATOMIC_RELAXED);
        if ((wvp & 0x40000000u) != 0u) {
            uint32_t epc = perf_combined_scene_epoch();
            uint32_t ep8 = (epc ^ (epc >> 16)) & 0xffu;
            if (((wvp >> 22) & 0xffu) == ep8) {
                uint32_t wf   = wvp & 0x3fffffu;
                uint32_t curf = (uint32_t)fc & 0x3fffffu;
                uint32_t diff = (curf - wf) & 0x3fffffu;
                if (diff <= 2u) {
                    water_vis_known = true;
                    water_visible   = ((wvp & 0x80000000u) != 0u);
                }
            }
        }
    }

    PerfLiveCamSnap cam;
    bool has_cam    = perf_read_live_camera(&cam);
    bool cam_moving = (!has_cam || cam.cut_cooldown > 0u ||
                       !isfinite(cam.move_dist) || cam.move_dist >= 0.05f);

    bool dry_no_water    = (water_vis_known && !water_visible);
    bool water_reentered = (water_vis_known && water_visible && s_st.last_water_was_dry);
    uint64_t cadence     = 1ull;
    // Wave T Fix #2: NEVER decimate WaterModelMgr::calcWaveMesh while the camera is moving
    // (approaching a 16x16 river/ocean chunk from dry land must initialize [mgr+0x6f8] on frame 0
    // to prevent transient dark naked riverbed flashes!), and NEVER bypass s_cfg.gate_water_wave == false!
    if (s_cfg.enabled && s_st.warmup_remaining == 0u && !cam_cut && !cam_moving && !water_reentered) {
        if (dry_no_water &&
            (s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold || dense_island)) {
            cadence = 8ull; // 3.75 Hz strictly when stationary & no water is visible in view0!
        } else if (s_cfg.gate_water_wave &&
                   perf_effective_draws() >= ACNH_PHASE2_MIN_DRAWS &&
                   s_st.pressure >= 0.35f) {
            cadence = (gov >= 3u && dense_island) ? 3ull : 2ull;
        }
    }

    if (cadence > 1ull &&
        s_st.has_water_run &&
        obj != 0ull && obj == s_st.last_water_obj &&
        s_st.last_water_heap_epoch == perf_scene_destroy_epoch() &&
        fc >= s_st.last_water_frame &&
        (fc - s_st.last_water_frame) < cadence) {
        if (dry_no_water) {
            s_st.last_water_was_dry = true;
        }
        c->x[0] = 1ull;
        s_stats.water_wave_skips++;
        return;
    }

    s_stats.water_wave_runs++;
    orig(c);
    s_st.last_water_obj        = obj;
    s_st.last_water_heap_epoch = perf_scene_destroy_epoch();
    s_st.last_water_frame      = fc;
    s_st.has_water_run      = true;
    s_st.last_water_was_dry = dry_no_water;
}

// 5F. PutItemMgr::updatePriorityInfoListParralel_ (0x01619560 -> b 0x016189e0):
// Disassembly proof (0x01619560 + 0x016189e0..0x01618b24):
//   - Returns void; rebuilds priority list [x19+0x1578..0x15a0] (consumer 0x01618b30 is strictly read-only).
//   - Wave Q14.2 Cut #4: 7.5 Hz (cadence 4) under gov >= 3 on dense Island, else 15 Hz (cadence 2)
//     under draws >= 300 && warmup == 0 && pres >= 0.35, with instant refresh on camera cut!
void acnh_perf_gate_putitem_priority(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PUTITEM_PRIORITY);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)perf_cur_frame();
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled && s_cfg.gate_putitem_priority &&
        s_st.has_putitem_run &&
        obj != 0ull && obj == s_st.last_putitem_obj &&
        s_st.last_putitem_heap_epoch == perf_scene_destroy_epoch()) {
        s_stats.putitem_skips++;
        return;
    }
    if (s_cfg.enabled && s_cfg.gate_putitem_priority &&
        s_st.warmup_remaining == 0u &&
        perf_effective_draws() >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        !perf_cam_cut_active() &&
        s_st.has_putitem_run &&
        obj != 0ull && obj == s_st.last_putitem_obj &&
        s_st.last_putitem_heap_epoch == perf_scene_destroy_epoch() &&
        fc >= s_st.last_putitem_frame) {
        bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
                            __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
        uint32_t cgov     = perf_cpu_gov_level();
        uint32_t pgov     = perf_prop_gov_level();
        uint32_t gov      = (cgov > pgov) ? cgov : pgov;
        bool static_cam   = false;
        uint64_t cadence  = 2ull;
        if (gov >= 3u && dense_island) {
            PerfLiveCamSnap cam;
            static_cam = perf_read_live_camera(&cam) &&
                         cam.cut_cooldown == 0u &&
                         isfinite(cam.move_dist) &&
                         cam.move_dist < 0.05f;
            cadence = static_cam ? 10ull : 4ull;
        }
        bool wake_on_move = (!static_cam && s_st.last_putitem_was_static);
        if (!wake_on_move && (fc - s_st.last_putitem_frame) < cadence) {
            if (static_cam && cadence >= 10ull) {
                s_st.last_putitem_was_static = true;
            }
            s_stats.putitem_skips++;
            return;
        }
    }

    s_stats.putitem_runs++;
    orig(c);
    s_st.last_putitem_obj        = obj;
    s_st.last_putitem_heap_epoch = perf_scene_destroy_epoch();
    s_st.last_putitem_frame      = fc;
    s_st.has_putitem_run         = true;
    s_st.last_putitem_was_static = false;
}

// 5G. mProcGrass / RiverFlowSakura/Mist/Foam (0x0166b970):
// Disassembly proof (0x0166b970..0x0166bf28):
//   - Returns void; updates grass/river flow parameters into [x19+0x66c..0x680].
//   - 15 Hz gate (skip odd frames while same obj and already ran once) under draws>=300 && warmup==0 && pres>=0.35.
void acnh_perf_gate_proc_grass(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_0166b970;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PROC_GRASS);
#endif
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)perf_cur_frame();
    uint32_t pf  = acnh_perf_fast_flags();
    if (s_cfg.enabled &&
        s_st.warmup_remaining == 0u &&
        s_st.has_procgrass_run &&
        obj != 0ull && obj == s_st.last_procgrass_obj &&
        s_st.last_procgrass_heap_epoch == perf_scene_destroy_epoch()) {
        // Wave W4.8 Opt 3 T1-7 + Opt 4: Skip ProcGrass indoors (zero grass!) & during opaque 2D overlay!
        if ((pf & (ACNH_PF_OPAQUE_2D_OVERLAY | ACNH_PF_INDOOR_PRESSURE)) != 0u) {
            s_stats.procgrass_skips++;
            return;
        }
        if (s_cfg.gate_proc_grass &&
            perf_effective_draws() >= ACNH_PHASE2_MIN_DRAWS &&
            s_st.pressure >= 0.35f &&
            fc >= s_st.last_procgrass_frame &&
            (fc - s_st.last_procgrass_frame) < 2ull) {
            s_stats.procgrass_skips++;
            return;
        }
    }

    s_stats.procgrass_runs++;
    orig(c);
    s_st.last_procgrass_obj        = obj;
    s_st.last_procgrass_heap_epoch = perf_scene_destroy_epoch();
    s_st.last_procgrass_frame      = fc;
    s_st.has_procgrass_run    = true;
}

// 5H. FieldOutsideObject off-island visibility/status sync (0x01573380):
// Disassembly proof (0x01573380..0x015734b0, hot_0_t2_023.c:2014-2090):
//   - Returns void; pure early-out no-op whenever [x0+0x90] == 0 || [[x0+0x90]+8] == 0 (hoisted before orig!).
//   - Syncs off-island object visibility/status struct via [x0+0x90] (~408 calls/frame in BOTH Island AND 3D interiors).
//   - Decimates to 1.875 Hz (1-in-16) in high-pressure 3D interiors (draws < 250 && draws >= 55 && pres >= 0.45),
//     3.75 Hz (1-in-8) on heavy Island (draws >= 400 && pres >= 0.75), 7.5 Hz (1-in-4) on Island (draws >= 400 && pres >= 0.35)
//     or mid-draw high-pressure scenes (250..399 && pres >= 0.45), 15 Hz (1-in-2) for 300..399 draws (pres >= 0.35),
//     with instant 30 Hz camera-cut refresh!
__attribute__((weak)) void hle_game_01573380(Cpu *c) {
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_FIELD_OUTSIDE_OBJ);
    if (orig) orig(c);
}

ACNH_HOT void acnh_perf_gate_field_outside(Cpu *c) {
    uint64_t obj = c->x[0];
    if (c->mem != NULL && perf_va_ok(obj, 0x98ull)) {
        uint64_t sub = le_ld64(c->mem + (uint32_t)obj + 0x90u);
        if (sub == 0ull || (perf_va_ok(sub, 9ull) && le_ld8(c->mem + (uint32_t)sub + 8u) == 0u)) {
            return;
        }
    }

    perf_ensure_init();
#ifdef ACNH_PERF_HOST_TEST
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_FIELD_OUTSIDE_OBJ);
    if (!orig) return;
#endif

    uint32_t eff_draws = perf_effective_draws();
    bool interior_hi  = (s_st.last_frame_draws < 250u && perf_interior_pressure(0.45f));
    bool mid_hi       = (s_st.last_frame_draws < ACNH_PHASE3_MIN_DRAWS && perf_interior_pressure(0.45f));
    bool island_heavy = (eff_draws >= ACNH_PHASE3_MIN_DRAWS && s_st.pressure >= 0.75f);
    bool island_dense = (eff_draws >= ACNH_PHASE3_MIN_DRAWS && s_st.pressure >= 0.35f);
    bool moderate_3d  = (eff_draws >= ACNH_PHASE2_MIN_DRAWS && s_st.pressure >= 0.35f);
    if (s_cfg.enabled && s_cfg.gate_field_outside &&
        s_st.warmup_remaining == 0u &&
        (interior_hi || mid_hi || island_dense || moderate_3d) &&
        !perf_cam_cut_active() &&
        obj != 0ull) {
        uint32_t phase = ((uint32_t)obj >> 6) + perf_cur_frame();
        uint32_t mask  = interior_hi ? 15u
                       : (island_heavy ? 7u
                       : ((island_dense || mid_hi) ? 3u : 1u));
        if ((phase & mask) != 0u) {
            s_stats.outside_skips++;
            return;
        }
    }

    s_stats.outside_runs++;
#ifdef ACNH_PERF_HOST_TEST
    orig(c);
#else
    hle_game_01573380(c);
#endif
}

// 5I. Weather/Wind Blackboard Sync (0x0109be90 -> b 0x0109beb0):
// Disassembly proof (0x0109be90..0x0109bea8, 0x0109beb0..0x0109c034, caller 0x01fe5e0c):
//   - Returns void; copies current weather/wind scalars computed by WeatherMgr::calcWind (wthr)
//     into the blackboard singleton.
//   - Strictly lockstepped with wthr: skips ONLY on frames where wthr skipped (100% bit-identical!).
void acnh_perf_gate_weather_bb(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_0109be90;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_WEATHER_BB_SYNC);
#endif
    if (!orig) return;

    // Wave Q13: Fix 1-frame ordering bug (Step #4 0x0109be90 runs BEFORE Step #8 WeatherMgr::calcWind!):
    // Skip whenever the latest weather update was skipped (last_weather_skip_frame > last_weather_frame)
    // AND the blackboard has already synced at or after the latest weather run (last_wthr_bb_frame >= last_weather_frame).
    // Works 100% lockstepped in BOTH real Wii U order (wbb before wthr) and same-frame order (wthr before wbb)!
    uint64_t fc = (uint64_t)perf_cur_frame();
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled && s_cfg.gate_weather_bb &&
        s_st.has_wthr_bb_run) {
        s_stats.wthr_bb_skips++;
        return;
    }
    if (s_cfg.enabled && s_cfg.gate_weather_bb &&
        s_st.warmup_remaining == 0u &&
        s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold &&
        s_st.has_wthr_bb_run &&
        s_st.has_weather_skip &&
        (!s_st.has_weather_run || s_st.last_weather_skip_frame > s_st.last_weather_frame) &&
        s_st.last_wthr_bb_frame >= s_st.last_weather_frame) {
        s_stats.wthr_bb_skips++;
        return;
    }

    s_stats.wthr_bb_runs++;
    orig(c);
    s_st.last_wthr_bb_frame = fc;
    s_st.has_wthr_bb_run    = true;
}

// 5J. CloudDrawer::calc / ParkVR_m SkyDome (0x017371c0, void):
// Disassembly proof (0x017371c0..0x01738210):
//   - Returns void. w1 != 0 && w1 != 0xd jumps straight to epilogue L_1737698 (pure no-op return -> fast-return!).
//   - w1 == 0xd performs 5 UBO writes and flips double-buffer index [x19+0x321] -> ALWAYS run!
//   - w1 == 0 updates ParkVR_m ([x19+0x2e0]) world matrix, const_float/color/tex_srt0..2,
//     [Layer3D->0x2c18+0x370/0x374], [SkyScatter+0x3d4/0x3d8], and calls 0x02ab8440(ParkVR_m, 3) +
//     0x02ab8640(ParkVR_m) to enqueue ParkVR_m into ModelScene's per-frame update queue!
//     Skipping w1 == 0 blanks visual sky clouds for 4/5 frames (6 Hz strobe) while ground cloud
//     shadows remain normal, so gate_skydome defaults to FALSE (opt-in via gate_skydome=1).
void acnh_perf_gate_skydome(Cpu *c) {
    uint32_t mode = (uint32_t)c->x[1];
    if (mode != 0u && mode != 0xdu) {
        return;
    }
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_017371c0;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SKYDOME_CALC);
#endif
    if (!orig) return;

    if (mode == 0xdu) {
        s_stats.skydome_runs++;
        orig(c);
        return;
    }

    uint32_t obj32 = (uint32_t)c->x[0];
    uint32_t ep    = perf_combined_scene_epoch();
    uint32_t cid   = perf_core_idx();
    bool seen = perf_mark_seen_u32(s_st.skydome_seen_inst[cid], ACNH_CLOTH_SEEN_SLOTS - 1u, obj32, ep);
    if (s_cfg.enabled && s_cfg.gate_skydome &&
        s_st.warmup_remaining == 0u &&
        ((perf_effective_draws() >= 300u && s_st.pressure >= 0.45f) ||
         perf_interior_pressure(0.50f)) &&
        !perf_cam_cut_active() &&
        seen &&
        (perf_cur_frame() % 5u) != 0u) {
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
//   - Decimates to smooth 15 Hz (cadence 2) on dense Island (draws >= 800 && warmup == 0 && pres >= 0.45),
//     forcing immediate run on warmup, first-seen x0, camera cut, clock-minute change, or any frame where
//     WorldAoMap refreshes!
void acnh_perf_gate_sky_env_ctrl(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SKY_ENV_CTRL);
    if (!orig) return;

    uint64_t obj = c->x[0];
    uint64_t fc  = (uint64_t)perf_cur_frame();
    uint32_t pf  = acnh_perf_fast_flags();
    if ((pf & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled && s_cfg.gate_sky_env_ctrl &&
        s_st.has_sky_env_run &&
        obj != 0ull && obj == s_st.last_sky_env_obj &&
        s_st.last_sky_env_heap_epoch == perf_scene_destroy_epoch()) {
        s_stats.sky_env_skips++;
        return;
    }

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

    PerfLiveCamSnap cam;
    bool has_cam = perf_read_live_camera(&cam);

    // Wave Q10-2: Only force SkyEnv::ctrl for WorldAoMap when WorldAoMap ACTUALLY
    // refreshed on a cut or same-frame draw (NOT on routine periodic cadence ticks or
    // phase-staggered worldao_deferred_draw!), so SkyEnv::ctrl cleanly runs 1-in-15
    // on Flyover & Island instead of 24/150f = 1-in-6!
    bool worldao_due = false;
    if (s_st.has_worldao_drawn && s_st.last_worldao_eval_frame == fc) {
        worldao_due = s_st.worldao_cut_this_frame ||
                      (s_st.last_worldao_draw_frame == fc && s_st.last_sky_env_frame != fc);
    }

    bool clock_changed = has_clock && (!s_st.has_sky_env_clock || clock_min != s_st.last_sky_env_clock_min);
    bool cam_cut       = has_cam && cam.cut_cooldown > 0u;

    uint32_t eff_draws = perf_effective_draws();
    bool prop_dense    = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
    bool indoor_pres   = (pf & ACNH_PF_INDOOR_PRESSURE) != 0u;
    bool senv_out_free = (prop_dense || eff_draws >= 300u);
    bool senv_int_free = (s_st.last_frame_draws >= 65u && s_st.last_frame_draws < 250u);
    bool senv_int_hi   = (eff_draws < 300u && perf_interior_pressure(0.50f));
    if (s_cfg.enabled && s_cfg.gate_sky_env_ctrl &&
        s_st.warmup_remaining == 0u &&
        (senv_out_free || senv_int_free || senv_int_hi || indoor_pres) &&
        s_st.has_sky_env_run &&
        obj != 0ull && obj == s_st.last_sky_env_obj &&
        s_st.last_sky_env_heap_epoch == perf_scene_destroy_epoch() &&
        !clock_changed && !s_st.sky_env_weather_dirty && !worldao_due && !cam_cut) {
        // Wave Q9-3A + Wave W4.8 Opt 3 T1-7: Steady-state outdoor & indoor-pressure cadence = 15 (2 Hz);
        // light interiors remain 6 Hz (cadence 5).
        // Instant frame-0 refresh on warmup, scene entry, clock-minute / time-of-day jump, weather/wind change,
        // WorldAoMap refresh, or camera cut!
        uint32_t cadence = (senv_out_free || indoor_pres) ? 15u : 5u;
        if (fc >= s_st.last_sky_env_frame && (fc - s_st.last_sky_env_frame) < (uint64_t)cadence) {
            s_stats.sky_env_skips++;
            return;
        }
    }

    s_stats.sky_env_runs++;
    orig(c);
    s_st.last_sky_env_obj        = obj;
    s_st.last_sky_env_heap_epoch = perf_scene_destroy_epoch();
    s_st.last_sky_env_frame      = fc;
    s_st.has_sky_env_run       = true;
    s_st.sky_env_weather_dirty = false;
    if (has_clock) {
        s_st.last_sky_env_clock_min = clock_min;
        s_st.has_sky_env_clock      = true;
    }
}

// 5L. 3D Sound Emitter Attenuation (0x020410c0, void, Core 2 worker):
// Disassembly proof (0x020410c0..0x02041200):
//   - Returns void; x0 = SoundEmitter ([x0+0x18] = int32_t active listener count; <1 is a pure no-op!),
//     x1 = const float3 *world_pos (12B).
//   - P2 Upgrade:
//     * First-seen x0 & camera cuts ALWAYS run!
//     * Under Island pressure (draws >= 400 && pres >= 0.45):
//         - Silent / zero-listener emitters ([x0+0x18] < 1 when x1 valid): skip immediately!
//         - Close active emitters (dist <= 30u): stay responsive at 15 Hz (1/2)!
//         - Distant active emitters (dist > 80u): decimate to 5 Hz (1/6)!
//         - Standard Island emitters: 10 Hz (1/3)!
//     * Moderate 3D load (draws >= 300 && pres >= 0.35): 15 Hz (1/2).
void acnh_perf_gate_sound_atten(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SOUND_EMITTER_ATTEN);
    if (!orig) return;
    if (!s_cfg.enabled || !s_cfg.gate_sound_atten ||
        (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        s_stats.sound_atten_runs++;
        orig(c);
        return;
    }

    uint32_t obj32 = (uint32_t)c->x[0];
    uint32_t ep    = perf_combined_scene_epoch();
    uint32_t cid   = perf_core_idx();
    bool seen = perf_mark_seen_u32(s_st.sound_seen_inst[cid], ACNH_SEEN_256_SLOTS - 1u, obj32, ep);
    uint32_t eff_draws = perf_effective_draws();
    if (s_cfg.enabled && s_cfg.gate_sound_atten &&
        s_st.warmup_remaining == 0u &&
        eff_draws >= ACNH_PHASE2_MIN_DRAWS &&
        s_st.pressure >= 0.35f &&
        obj32 != 0u && seen) {
        PerfLiveCamSnap cam;
        bool has_cam = perf_read_live_camera(&cam);
        if (has_cam && cam.cut_cooldown > 0u) {
            s_stats.sound_atten_runs++;
            orig(c);
            return;
        }

        bool dense_latched   = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) ||
                               __atomic_load_n(&s_st.dense_draws_latched, __ATOMIC_RELAXED);
        bool island_pressure = ((eff_draws >= ACNH_PHASE3_MIN_DRAWS || dense_latched) &&
                                s_st.pressure >= 0.45f);
        uint32_t gov = perf_cpu_gov_level();
        uint32_t cadence = island_pressure ? ((gov >= 2u) ? ((gov >= 3u) ? 6u : 4u) : 3u) : 2u;

        if (c->mem != NULL && perf_va_ok(c->x[0], 0x20ull) &&
            c->x[1] != 0ull && perf_va_ok(c->x[1], 12ull)) {
            int32_t n_listen = (int32_t)le_ld32(c->mem + obj32 + 0x18u);
            if (island_pressure && n_listen < 1) {
                // Disassembly proof (f_20410c0:691-692): [x0+0x18] < 1 exits immediately w/ 0 writes!
                s_stats.sound_atten_skips++;
                return;
            }
            if (has_cam) {
                uint32_t p32 = (uint32_t)c->x[1];
                float ex = le_ldf32(c->mem + p32 + 0u);
                float ey = le_ldf32(c->mem + p32 + 4u);
                float ez = le_ldf32(c->mem + p32 + 8u);
                if (isfinite(ex) && isfinite(ey) && isfinite(ez)) {
                    float dx = ex - cam.at_x;
                    float dy = ey - cam.at_y;
                    float dz = ez - cam.at_z;
                    float dist_sq = dx * dx + dy * dy + dz * dz;
                    if (isfinite(dist_sq)) {
                        if (gov >= 3u && dense_latched && island_pressure) {
                            // Wave Q14 Rank 8 + Wave Q14.2 Cut #4: On gov >= 3 dense outdoor Island,
                            // keep Player footsteps, dialogue & tools (<= 8u) 100% 30 Hz and mid
                            // (8..20u) 15 Hz, while tightening distant (> 20u) ambient 3D emitters
                            // (20..50u: 3.75 Hz / cad 8, 50..80u: 2.5 Hz / cad 12, > 80u: 1.25 Hz / cad 24).
                            if (dist_sq <= 64.0f) {
                                cadence = 1u;
                            } else if (dist_sq <= 400.0f) {
                                cadence = 2u;
                            } else if (dist_sq > 6400.0f) {
                                cadence = 24u;
                            } else if (dist_sq > 2500.0f) {
                                cadence = 12u;
                            } else {
                                cadence = 8u;
                            }
                        } else if (gov >= 2u && island_pressure) {
                            // Wave E gov>=2: close/player/dialogue emitters (<= 15u) stay 100% 30 Hz;
                            // tighten distant ambient emitters (>30u / >55u / >80u) for extra Core 2 headroom.
                            if (dist_sq <= 225.0f) {
                                cadence = 1u;
                            } else if (dist_sq <= 900.0f) {
                                cadence = 2u;
                            } else if (dist_sq > 6400.0f) {
                                cadence = (gov >= 3u) ? 12u : 8u;
                            } else if (dist_sq > 3025.0f) {
                                cadence = (gov >= 3u) ? 8u : 6u;
                            } else {
                                cadence = (gov >= 3u) ? 6u : 4u;
                            }
                        } else if (dist_sq <= 900.0f) {
                            cadence = 2u; // Close active emitter (<= 30u): stay responsive at 15 Hz!
                        } else if (island_pressure && dist_sq > 6400.0f) {
                            cadence = 6u; // Distant emitter (> 80u): 5 Hz!
                        }
                    }
                }
            }
        }

        uint32_t phase = (obj32 >> 6) + perf_cur_frame();
        bool should_skip;
        if (cadence <= 1u) {
            should_skip = false;
        } else if (cadence == 2u) {
            should_skip = (phase & 1u) != 0u;
        } else {
            should_skip = (phase % cadence) != 0u;
        }
        if (should_skip) {
            s_stats.sound_atten_skips++;
            return;
        }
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
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_01768dc0;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PANORAMA_ENV_LERP);
#endif
    if (!orig) return;

    // Wave Q5 B3: Pass ONLY recursive self-calls (LR=0x01769b00) straight through!
    // Catches ALL top-level callers including PanoramaEnv (0x016840b0) AND Flyover/Island caller
    // (0x0174d384), activating the 3 Hz cache and fixing the pan=0/0 bug on Island/Flyover!
    if (c->x[30] == ACNH_PERF_VA_PANORAMA_ENV_REC_LR) {
        orig(c);
        return;
    }

    uint64_t dst   = c->x[0];
    uint64_t src_a = c->x[1];
    uint64_t src_b = c->x[2];
    float    t     = v_getf32(&c->v[0], 0);
    bool opaque_2d = (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
    // Wave Q11 Cut #3a: Unlock high-pressure 3D interiors/broadcasts (draws=106, pres>=0.50)
    // alongside outdoor Island (eff_draws>=300), while low-pressure 2D menus still bypass!
    bool draws_ok  = opaque_2d ||
                     (perf_effective_draws() >= ACNH_PHASE2_MIN_DRAWS) ||
                     perf_interior_pressure(0.50f);
    if (!s_cfg.enabled || !s_cfg.gate_panorama_env ||
        s_st.warmup_remaining > 0u ||
        !draws_ok ||
        perf_cam_cut_active() ||
        dst == 0ull || !isfinite(t)) {
        s_stats.panorama_env_runs++;
        orig(c);
        return;
    }

    uint64_t fc = (uint64_t)perf_cur_frame();
    uint32_t ep = perf_combined_scene_epoch();
    PanoramaEnvCacheSlot *slot = NULL;
    for (uint32_t i = 0u; i < ACNH_PANORAMA_ENV_CACHE_SLOTS; i++) {
        if (s_st.pan_cache[i].epoch == ep && s_st.pan_cache[i].dst_va == dst) {
            slot = &s_st.pan_cache[i];
            break;
        }
    }

    if (slot != NULL && opaque_2d) {
        s_stats.panorama_env_skips++;
        return;
    }

    // Wave Q11 Cut #3a: Fix pan=1388/0 (0 skips) on Island!
    // SkyEnv::ctrl (5K) already spaces EnvPalette::calc (LR=0x0174d384) calls by 15 frames (0.5s),
    // during which fractional-hour `t` advances by 0.5/3600 = 1.39e-4 (> 1e-4f!) AND
    // (fc - last_run_frame) == 15 (>= 10), defeating both prior thresholds on every Island call!
    // Use EnvPalette's proven 0.002f (~7.2s) tolerance and 90-frame (3.0s) refresh window for
    // EnvPalette::calc (LR!=0x016840b0), while keeping PanoramaEnv::calc (LR=0x016840b0) at
    // tight 1e-4f / 10-frame (3 Hz) caching with instant cut/scene/pointer refresh!
    bool     is_pan_caller = (c->x[30] == ACNH_PERF_VA_PANORAMA_ENV_LR);
    float    t_eps         = is_pan_caller ? 1e-4f : 0.002f;
    uint64_t max_age       = is_pan_caller ? 10ull : 90ull;

    if (slot != NULL &&
        slot->src_a == src_a &&
        slot->src_b == src_b &&
        fabsf(t - slot->last_t) < t_eps &&
        fc >= slot->last_run_frame &&
        (fc - slot->last_run_frame) < max_age) {
        s_stats.panorama_env_skips++;
        return;
    }

    s_stats.panorama_env_runs++;
    orig(c);

    if (slot == NULL) {
        uint32_t victim = 0u;
        for (uint32_t i = 0u; i < ACNH_PANORAMA_ENV_CACHE_SLOTS; i++) {
            if (s_st.pan_cache[i].epoch != ep) { victim = i; break; }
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
    slot->epoch          = ep;
}

// ============================================================================
// 6. Phase 3 Safe Checkerboard Staggering Under Dense Island Load
//    Strictly active ONLY when draws >= 400 && pres >= 0.45 && warmup == 0.
// ============================================================================

static inline bool perf_phase3_dense_active(void) {
    return s_cfg.enabled &&
           s_st.warmup_remaining == 0u &&
           ((perf_effective_draws() >= ACNH_PHASE3_MIN_DRAWS &&
             s_st.pressure >= ACNH_PHASE3_MIN_PRESSURE) ||
            (__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
             (s_st.pressure >= ACNH_PHASE3_MIN_PRESSURE || perf_cpu_gov_level() >= 1u)) ||
            perf_interior_pressure(0.65f));
}

static inline bool perf_stagger_island_active(void) {
    return s_cfg.enabled &&
           s_st.warmup_remaining == 0u &&
           ((perf_effective_draws() >= ACNH_PHASE3_MIN_DRAWS &&
             s_st.pressure >= ACNH_STAGGER_MIN_PRESSURE) ||
            (__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
             (s_st.pressure >= ACNH_STAGGER_MIN_PRESSURE || perf_cpu_gov_level() >= 1u)) ||
            perf_interior_pressure(0.65f));
}

// Wave 71 + Wave H + Wave O: High-density geometry Island predicate (latched at >=750 draws / exit <420,
// paired with dense_island_latched & pressure/gov) for close-up distance tightening (prop/mcull/skel/actor)!
// Note: Full CPU governor (gov=3), Villager Mode A, DepthShadow skip, SSAO/Refl, PhiveCloth, FootIK,
// Villager AS, Fish, Insect, WorldAoMap, and EnvMap use dense_draws_latched / dense_island_latched
// directly (250 unlatch floor, 380 && 28ms enter) so zoomed-in outdoor scenes keep gov=3!
static inline bool perf_dense_island_heavy(void) {
    return __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) &&
           __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
           (s_st.pressure >= 0.80f || perf_prop_gov_level() >= 2u);
}

// Wave H + Wave Q4 Arch 2 Rank 8: Off-screen Villager cosmetic-only P2/P3 skip
// (SpringBone/LookAt/Facial/WindQuery/Footstep).
// Strictly requires (mc_flags & 0x600u) == 0u (engine-proven outside BOTH main & shadow frustums!)
// and cam_cut_cooldown == 0. During EventFlow (ev=1), allows skipping ONLY strictly off-screen
// NpcActors (vt == 0x040d58a0, !(player || player_parts), dist_at > 20u, AND strict off_cam margin),
// keeping 100% of visible/on-screen/moving NPCs at 30 Hz!
static bool perf_is_offscreen_cosmetic_skip_mask(const uint8_t *mem, uint64_t actor_va,
                                                 uint32_t mc_flags, uint32_t vis_mask) {
    if ((mc_flags & vis_mask) != 0u) return false;
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u) return false;
    bool outdoor_latched = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
                           __atomic_load_n(&s_st.dense_draws_latched,  __ATOMIC_RELAXED) ||
                           __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    if (!outdoor_latched) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x278ull)) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    bool in_cut = perf_in_event_cutscene(mem);

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return false;
    }
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    uint64_t vt  = le_ld64(mem + a32);
    if (pid == 1u || vt == 0x040e3578ull ||
        (pid >= 101u && pid <= 125u) ||
        vt == 0x040e6488ull || vt == 0x040e6920ull) {
        return false; // Hard PlayerActor & PlayerParts shield
    }
    // Hard non-main-view UI preview shield ([mc+0x8b0] != 0 -> CharaMake/Wardrobe/Mirror!)
    uint64_t mc_va = le_ld64(mem + a32 + 0x60u);
    if (mc_va != 0ull && perf_va_ok(mc_va, 0x8b4ull) &&
        le_ld32(mem + (uint32_t)mc_va + 0x8b0u) != 0u) {
        return false;
    }
    if (in_cut && vt != 0x040d58a0ull) {
        return false;
    }

    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x284ull)) return false;
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return false;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) {
        return false;
    }
    if (in_cut) {
        float vx = cam.r0[0] * ax + cam.r0[1] * ay + cam.r0[2] * az + cam.r0[3];
        float nz = -(cam.r2[0] * ax + cam.r2[1] * ay + cam.r2[2] * az + cam.r2[3]);
        if (!isfinite(vx) || !isfinite(nz)) return false;
        float nz_pos = (nz > 0.0f) ? nz : 0.0f;
        bool strict_off_cam = (nz < -12.0f) || (fabsf(vx) > 0.85f * nz_pos + 16.0f);
        return strict_off_cam && dist_at_sq > 400.0f;
    }
    if (dist_at_sq <= 225.0f) { // Wave I: strictly dist_at > 15.0f
        return false;
    }
    return true;
}

ACNH_HOT bool acnh_perf_is_offscreen_cosmetic_skip(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    return perf_is_offscreen_cosmetic_skip_mask(mem, actor_va, mc_flags, 0x600u);
}

// Wave W.6 Rank #4: Off-screen main-camera-only cosmetic skip (checks (mc_flags & 0x200u) == 0u,
// decoupling zero-shadow-impact micro-cosmetics like LookAt/SpringBone/EyeWink/TalkMouth/idle-XLink
// from the 0x400u shadow-visibility bit while keeping identical Player/PlayerParts/UI/ev=1 shields!).
ACNH_HOT bool acnh_perf_is_offscreen_main_cosmetic_skip(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    return perf_is_offscreen_cosmetic_skip_mask(mem, actor_va, mc_flags, 0x200u);
}

// Wave I: Strong off-screen AttachModelComponent throttle (6 Hz / cadence 5).
// Strictly gated on BOTH child AND parent (mc+0x8f8 & 0x600) == 0, dist_at > 20.0f,
// !in_event_cutscene, cam.cut_cooldown == 0, dense_island_latched; instant 30 Hz wake on frustum entry!
bool acnh_perf_should_throttle_attach_model(const uint8_t *mem, uint32_t mc_va, uint32_t parent_mc_va) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u) return false;
    if (!__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED)) return false;
    if (mem == NULL || mc_va == 0u || parent_mc_va == 0u) return false;
    if (!perf_va_ok((uint64_t)mc_va, 0x900ull) || !perf_va_ok((uint64_t)parent_mc_va, 0x900ull)) return false;

    // Instant 30 Hz wake if EITHER child or parent is visible in main or shadow frustum!
    if ((le_ld32(mem + mc_va + 0x8f8u) & 0x600u) != 0u) return false;
    if ((le_ld32(mem + parent_mc_va + 0x8f8u) & 0x600u) != 0u) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    bool in_ev = perf_in_event_cutscene(mem);

    // Hard Player & PlayerParts shield if either child or parent belongs to Player/PlayerParts
    uint64_t child_actor  = le_ld64(mem + mc_va + 0x48u);
    uint64_t parent_actor = le_ld64(mem + parent_mc_va + 0x48u);
    if (perf_is_player_or_parts_actor(mem, child_actor) ||
        perf_is_player_or_parts_actor(mem, parent_actor)) {
        return false;
    }

    // Resolve world position from parent/child gsys::Model translation (+0x244/254/264) or actor Transform (+0x278/27c/280)
    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    bool has_pos = false;
    uint64_t models[2] = { le_ld64(mem + parent_mc_va + 0x8a8u), le_ld64(mem + mc_va + 0x8a8u) };
    for (int k = 0; k < 2 && !has_pos; k++) {
        if (models[k] != 0ull && perf_va_ok(models[k], 0x268ull)) {
            uint32_t m32 = (uint32_t)models[k];
            float mx = le_ldf32(mem + m32 + 0x244u);
            float my = le_ldf32(mem + m32 + 0x254u);
            float mz = le_ldf32(mem + m32 + 0x264u);
            if (isfinite(mx) && isfinite(my) && isfinite(mz) &&
                fabsf(mx) < 1e6f && fabsf(my) < 1e6f && fabsf(mz) < 1e6f &&
                (fabsf(mx) + fabsf(my) + fabsf(mz) > 1e-3f)) {
                ax = mx; ay = my; az = mz;
                has_pos = true;
            }
        }
    }
    if (!has_pos) {
        uint64_t actors[2] = { parent_actor, child_actor };
        for (int k = 0; k < 2 && !has_pos; k++) {
            if (actors[k] != 0ull && perf_va_ok(actors[k], 0x70ull)) {
                uint64_t xf = le_ld64(mem + (uint32_t)actors[k] + 0x68u);
                if (xf != 0ull && perf_va_ok(xf, 0x284ull)) {
                    uint32_t xf32 = (uint32_t)xf;
                    float tx = le_ldf32(mem + xf32 + 0x278u);
                    float ty = le_ldf32(mem + xf32 + 0x27cu);
                    float tz = le_ldf32(mem + xf32 + 0x280u);
                    if (isfinite(tx) && isfinite(ty) && isfinite(tz) &&
                        fabsf(tx) < 1e6f && fabsf(ty) < 1e6f && fabsf(tz) < 1e6f) {
                        ax = tx; ay = ty; az = tz;
                        has_pos = true;
                    }
                }
            }
        }
    }
    if (!has_pos) return false;

    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) {
        return false;
    }
    if (in_ev) {
        // Wave Q5 Arch A Rank 2: Unlock strictly off-screen non-Player/PlayerParts attach models in ev=1 (> 16u)!
        if (!perf_is_strict_off_cam(&cam, ax, ay, az) || dist_at_sq <= 256.0f) {
            return false;
        }
    } else if (dist_at_sq <= 400.0f) { // strictly dist_at > 20.0f
        return false;
    }

    uint32_t cur_frame = perf_cur_frame();
    return ((((mc_va >> 6) + cur_frame) % 5u) != 0u);
}

static inline bool perf_is_villager_npc_pid(uint32_t pid) {
    return pid == 5u || pid == 6u || pid == 25u;
}

// Verified ACNH v1.0.0 Bug/Fish ActorProfileIds ([actor+0x15c], decoded from main NSO):
//   84=InsectFieldActor, 134=InsectMuseumActor, 135=FishFieldActor,
//   136=FishMuseumActor, 139=ShellfishFieldActor.
static inline bool perf_is_bug_or_fish_pid(uint32_t pid) {
    return pid == 84u || pid == 134u || pid == 135u || pid == 136u || pid == 139u;
}

// Wave I + Wave L WL-P23-2c + Wave N N2 + Wave Q5: Off-screen Villager/NPC XLink throttle.
//   - !ev && dist > 15u: 3 Hz (cadence 10) for pid in {5, 6, 25} (NEVER Player pid == 1!)
//   - ev=1 silent stationary BG (> 4.5u 15 Hz, > 14u 10 Hz) or !ev offscreen BG (4.5..15u): unified lockstep!
static inline bool perf_villager_dialogue_emote_safe(const uint8_t *m, uint32_t a32, bool allow_ev_bystander);
static uint32_t perf_villager_bg_cadence(const uint8_t *mem, uint64_t actor_va,
                                         uint32_t mc_flags, bool allow_moving, bool *out_stationary);

bool acnh_perf_should_throttle_offscreen_npc_xlink(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    if ((mc_flags & 0x200u) != 0u) return false;
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u) return false;
    if (!__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED)) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x278ull)) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    bool in_ev = perf_in_event_cutscene(mem);
    if (in_ev) {
        bool ev_closeup = acnh_perf_outdoor_dialogue_ev_active();
        if (ev_closeup) {
            uint32_t a32 = (uint32_t)actor_va;
            if (le_ld32(mem + a32 + 0x150u) == 1u &&
                (le_ld32(mem + a32 + 0x248u) & 0x3882u) == 0u &&
                perf_is_villager_npc_pid(le_ld32(mem + a32 + 0x15cu)) &&
                perf_villager_dialogue_emote_safe(mem, a32, false)) {
                uint64_t xf = le_ld64(mem + a32 + 0x68u);
                if (xf != 0ull && perf_va_ok(xf, 0x284ull)) {
                    uint32_t xf32 = (uint32_t)xf;
                    float ax = le_ldf32(mem + xf32 + 0x278u);
                    float ay = le_ldf32(mem + xf32 + 0x27cu);
                    float az = le_ldf32(mem + xf32 + 0x280u);
                    if (isfinite(ax) && isfinite(ay) && isfinite(az) &&
                        fabsf(ax) < 1e6f && fabsf(ay) < 1e6f && fabsf(az) < 1e6f) {
                        float dx = ax - cam.at_x;
                        float dy = ay - cam.at_y;
                        float dz = az - cam.at_z;
                        float dist_at_sq = dx * dx + dy * dy + dz * dz;
                        bool shd_ok = ((mc_flags & 0x400u) == 0u) || (dist_at_sq > 2025.0f);
                        if (isfinite(dist_at_sq) && shd_ok && dist_at_sq > 1225.0f &&
                            perf_is_strict_off_cam(&cam, ax, ay, az)) {
                            uint32_t cur_frame = perf_cur_frame();
                            return ((((a32 >> 6) + cur_frame) % 10u) != 0u); // Wave W2: 3 Hz XLink!
                        }
                    }
                }
            }
        }
        if ((mc_flags & 0x600u) != 0u) return false;
        return acnh_perf_villager_bg_15hz_skip(mem, actor_va, mc_flags, false);
    }
    if ((mc_flags & 0x600u) != 0u) return false;

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return false;
    }
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (!perf_is_villager_npc_pid(pid)) return false;

    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x284ull)) return false;
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return false;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) {
        return false;
    }
    if (dist_at_sq <= 225.0f) { // 5..15u offscreen BG -> unified 15 Hz lockstep (if verified safe NpcActor)
        return acnh_perf_villager_bg_15hz_skip(mem, actor_va, mc_flags, true);
    }

    uint32_t cur_frame = perf_cur_frame();
    return ((((a32 >> 6) + cur_frame) % 10u) != 0u);
}

// Wave L WL-P23-2c/2d: Distant on-screen Villager predicate for 10 Hz NpcXLink & SpringBone tiers.
// Returns true ONLY when gov >= 2, dense_island_active(), live camera valid, !cam_cut,
// !in_event_cutscene, active non-Player actor (pid != 1), and dist_at > min_dist!
// Close/talking Villagers (<= 14u), Player (pid==1), and EventFlow cutscenes ALWAYS stay 100% 30 Hz!
ACNH_HOT bool acnh_perf_is_distant_onscreen_villager(const uint8_t *mem, uint64_t actor_va, float min_dist) {
    if (!acnh_perf_dense_island_active()) return false;
    if (acnh_perf_cpu_gov_level() < 2u) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x278ull)) return false;
    if (!isfinite(min_dist) || min_dist < 0.0f) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    bool in_ev = perf_in_event_cutscene(mem);

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return false;
    }
    if (le_ld32(mem + a32 + 0x15cu) == 1u ||
        le_ld64(mem + a32) == 0x040e3578ull) {
        return false; // Hard PlayerActor shield (pid==1 OR Player vtable!)
    }
    if (in_ev) {
        // Wave Q5 Arch A Rank 2: Per-NPC dialogue/emote/reaction/XLink shield replaces global ev=1!
        // Silent distant BG Villagers (> max(min_dist, 12u)) unlock 10 Hz NpcXLink/SpringBone/FootIK;
        // speaking/reacting/emoting/lip-syncing NPCs stay 100% 30 Hz!
        if (!perf_villager_dialogue_emote_safe(mem, a32, false)) {
            return false;
        }
        if (min_dist < 12.0f) {
            min_dist = 12.0f;
        }
    }

    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x284ull)) return false;
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return false;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    return isfinite(dist_at_sq) && (dist_at_sq > (min_dist * min_dist));
}

static inline VillagerAsEntry *perf_villager_as_slot_locked(uint32_t actor32, uint32_t ep, bool create) {
    uint32_t mask = ACNH_VILLAGER_AS_SLOTS - 1u;
    uint32_t slot = ((actor32 >> 6) ^ (actor32 >> 12)) & mask;
    VillagerAsEntry *first_free = NULL;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        VillagerAsEntry *e = &s_st.villager_as[(slot + probe) & mask];
        if (e->epoch == ep && e->actor_va == actor32) return e;
        if (first_free == NULL && (e->epoch != ep || e->actor_va == 0u)) {
            first_free = e;
        }
    }
    if (!create) return NULL;
    return first_free ? first_free : &s_st.villager_as[slot];
}

// Wave M V1 + Wave N N2 + Wave Q6 + Wave W.3: Strengthened Dialogue / Emote / LipSync / TalkMouth / Reaction / XLink shield
// for background Villagers. Strictly requires NpcActor (vt == 0x040d58a0, pid in {5,6,25}, NEVER Player 0x040e3578!),
// empty reaction queue ([react_va+8] == 0), zero TalkMouth lip-sync or AS slot-6 overlay reaction activity
// ([mc+0xb9c] == 0, [mc+0xba0] == 0, ([mc+0xdc0] & 0xc0) == 0), zero pending anim/footstep events ([mc+0x46b9..46bb] == 0),
// zero XLink speech/trigger flags ([xlink+0x2e0/345/346] == 0), and zero NpcAct talking state ([act+0x7768+0x33da]&0x20 == 0, not cTalkTurn/Hold).
// When allow_ev_bystander == false (ev=0 or non-Mode-A): also blocks [npc_st+0x294] == 3||4 and ([mc+0xdc0] & 0xc2) != 0.
// When allow_ev_bystander == true (ev=1 Plaza silent cutscene bystander): allows prio 3||4 and event anim slot 1
// while keeping ALL active speaker / AS slot-6 reaction / mouth / XLink speech shields 100% enforced!
static inline bool perf_villager_dialogue_emote_safe(const uint8_t *m, uint32_t a32, bool allow_ev_bystander) {
    if (!perf_va_ok((uint64_t)a32, 0x318ull)) return false;
    if (le_ld64(m + a32) != 0x040d58a0ull) return false;
    uint32_t pid = le_ld32(m + a32 + 0x15cu);
    if (!perf_is_villager_npc_pid(pid)) return false;

    uint64_t react_va = le_ld64(m + a32 + 0x310u);
    if (react_va != 0ull) {
        if (!perf_va_ok(react_va, 0xcull) || le_ld32(m + (uint32_t)react_va + 8u) != 0u) {
            return false;
        }
    }
    uint64_t act_va = le_ld64(m + a32 + 0x2f8u);
    if (act_va != 0ull && perf_va_ok(act_va, 0xab50ull)) {
        uint32_t act32 = (uint32_t)act_va;
        if (!allow_ev_bystander) {
            if ((le_ld8(m + act32 + 0x7768u + 0x33dau) & 0x20u) != 0u) {
                return false; // Active talk/interact trigger (strict in ev=0)
            }
            if (le_ld32(m + act32 + 0x7768u) == 4u) {
                uint32_t mode_st = le_ld32(m + act32 + 0x7c10u + 0x18u);
                if (mode_st == 3u || mode_st == 4u) {
                    return false; // NpcAIState::cTalkCast Mode::cTalkTurn / Mode::cTalkHold (strict in ev=0)
                }
            }
        } else {
            // Wave Q10-3B: In ev=1 cutscenes/dialogues (Plaza/Zoomed), silent standing bystanders
            // watching Tom Nook are ALSO in cTalkCast (mode_st == 4 cTalkHold) with bit 0x20 set!
            // Shield actively turning NPCs (cTalkTurn sub_ph == 0 or SubMode::cTurn starting turn),
            // while allowing passive settled non-speaking bystanders (TalkMouth == 0, AS slot 7 == 0,
            // react+8 == 0, XLink speech idle, anim events == 0, stationary streak >= 2) to take
            // Mode-A 15 Hz (conserved 2*dt AS, 30 Hz submitDraw)!
            if (le_ld32(m + act32 + 0x7768u) == 4u) {
                uint32_t cast    = act32 + 0x7c10u;
                uint32_t mode_st = le_ld32(m + cast + 0x18u);
                if (mode_st == 3u && le_ld8(m + cast + 0xb7u) == 0u) {
                    return false; // Mode::cTalkTurn actively turning toward speaker
                }
                if (le_ld8(m + cast + 0xb5u) != 0u) {
                    uint32_t sm2_st = le_ld32(m + cast + 0x58u + 0x08u);
                    if (sm2_st == 2u && le_ld8(m + cast + 0xb8u) == 0u) {
                        return false; // SubMode::cTurn actively turning
                    }
                }
            }
        }
    }
    uint64_t npc_st = le_ld64(m + a32 + 0x300u);
    if (npc_st != 0ull) {
        if (!perf_va_ok(npc_st, 0x298ull)) {
            return false;
        }
        if (!allow_ev_bystander) {
            uint32_t prio = le_ld32(m + (uint32_t)npc_st + 0x294u);
            if (prio == 3u || prio == 4u) {
                return false;
            }
        }
    }
    uint64_t mc_va = le_ld64(m + a32 + 0x60u);
    if (mc_va != 0ull) {
        if (!perf_va_ok(mc_va, 0x48c0ull)) {
            return false;
        }
        uint32_t mc32      = (uint32_t)mc_va;
        uint32_t slot_mask = le_ld32(m + mc32 + 0xdc0u);
        // Active TalkMouth lip-sync pulse/state (HumanModelComp+0xb78: +0x24/+0x28, AS slot 7 = 0x80),
        // AS slot 6 upper-body overlay reaction (0x40), pending anim/footstep events (+0x46b9..46bb),
        // and pending AS->XLink emit slots (+0x46c0 + {0x078,0x0f8,0x178,0x1f8}) ALWAYS shield
        // speaker/emoter at 30 Hz!
        if (le_ld32(m + mc32 + 0xb9cu) != 0u ||
            le_ld32(m + mc32 + 0xba0u) != 0u ||
            (slot_mask & 0xc0u) != 0u ||
            le_ld8(m + mc32 + 0x46b9u) != 0u ||
            le_ld8(m + mc32 + 0x46bau) != 0u ||
            le_ld8(m + mc32 + 0x46bbu) != 0u ||
            (le_ld8(m + mc32 + 0x46c0u + 0x078u) |
             le_ld8(m + mc32 + 0x46c0u + 0x0f8u) |
             le_ld8(m + mc32 + 0x46c0u + 0x178u) |
             le_ld8(m + mc32 + 0x46c0u + 0x1f8u)) != 0u) {
            return false;
        }
        if (!allow_ev_bystander && (slot_mask & 0xc2u) != 0u) {
            return false;
        }
    }
    uint64_t xlink_va = le_ld64(m + a32 + 0x80u);
    if (xlink_va != 0ull) {
        if (!perf_va_ok(xlink_va, 0x350ull)) {
            return false;
        }
        uint32_t xl32 = (uint32_t)xlink_va;
        if (le_ld8(m + xl32 + 0x2e0u) != 0u ||
            le_ld8(m + xl32 + 0x345u) != 0u ||
            le_ld8(m + xl32 + 0x346u) != 0u) {
            return false;
        }
        // Wave U: Active ELink check via xlink_va + 0x2a8 (flag at +0x2b0 & 1, user ptr at +0x2b8 -> +0x14a8 != 0):
        // NEVER throttle an NPC with an active Mnp_* / ELink particle effect!
        if ((le_ld8(m + xl32 + 0x2b0u) & 1u) != 0u) {
            uint64_t x20 = le_ld64(m + xl32 + 0x2b8u);
            if (perf_va_ok(x20, 0x14b0ull) && le_ld32(m + (uint32_t)x20 + 0x14a8u) != 0u) {
                return false;
            }
        }
    }
    return true;
}

static uint32_t perf_villager_ev_stationary_streak(uint32_t a32, float px, float py, float pz,
                                                   bool stationary) {
    uint32_t cur_frame = perf_cur_frame();
    uint32_t ep        = perf_combined_scene_epoch();
    uint32_t mask      = ACNH_VILLAGER_AS_SLOTS - 1u;
    uint32_t slot      = ((a32 >> 6) ^ (a32 >> 12)) & mask;
    uint32_t streak    = 0u;

    perf_bucket_lock(61u);
    VillagerStatEntry *e          = NULL;
    VillagerStatEntry *first_free = NULL;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        VillagerStatEntry *cand = &s_st.villager_stat[(slot + probe) & mask];
        if (cand->epoch == ep && cand->actor_va == a32) {
            e = cand;
            break;
        }
        if (first_free == NULL && (cand->epoch != ep || cand->actor_va == 0u)) {
            first_free = cand;
        }
    }
    if (e == NULL) {
        e = first_free ? first_free : &s_st.villager_stat[slot];
        e->actor_va   = a32;
        e->epoch      = ep;
        e->last_frame = cur_frame;
        e->last_px    = px;
        e->last_py    = py;
        e->last_pz    = pz;
        e->streak     = stationary ? 1u : 0u;
    } else if (!stationary) {
        e->last_frame = cur_frame;
        e->last_px    = px;
        e->last_py    = py;
        e->last_pz    = pz;
        e->streak     = 0u;
    } else if (fabsf(px - e->last_px) >= 0.002f ||
               fabsf(py - e->last_py) >= 0.002f ||
               fabsf(pz - e->last_pz) >= 0.002f) {
        e->last_frame = cur_frame;
        e->last_px    = px;
        e->last_py    = py;
        e->last_pz    = pz;
        e->streak     = 1u;
    } else if (e->last_frame != cur_frame) {
        uint32_t df = cur_frame - e->last_frame;
        if (df <= 2u) {
            if (e->streak < 1000u) e->streak++;
        } else {
            e->last_px = px;
            e->last_py = py;
            e->last_pz = pz;
            e->streak  = 1u;
        }
        e->last_frame = cur_frame;
    }
    streak = e->streak;
    perf_bucket_unlock(61u);
    return streak;
}

// Wave T2: Compact 16-entry visible foreground NPC counter (bucket 61 + scene_epoch;
// ZERO lwarx/stwcx., ZERO __thread). Tracks distinct visible foreground NPCs (<= 55u,
// on-screen) seen within the last 1 frame so <= 6 NPCs (or dialogue) stay native 30 Hz.
static uint32_t perf_villager_record_and_count_vis(uint32_t a32, bool is_vis_fg,
                                                   uint32_t cur_frame) {
    uint32_t ep    = perf_combined_scene_epoch();
    uint32_t count = 0u;
    perf_bucket_lock(61u);
    int match_idx = -1;
    int free_idx  = -1;
    for (int i = 0; i < 16; i++) {
        VillagerVisEntry *e = &s_st.villager_vis[i];
        if (e->epoch == ep && e->actor_va == a32) {
            match_idx = i;
            break;
        }
        uint32_t diff = (cur_frame >= e->last_frame) ? (cur_frame - e->last_frame)
                                                     : (e->last_frame - cur_frame);
        if (free_idx < 0 && (e->actor_va == 0u || e->epoch != ep || diff > 1u)) {
            free_idx = i;
        }
    }
    if (is_vis_fg && a32 != 0u) {
        int idx = (match_idx >= 0) ? match_idx
                                   : ((free_idx >= 0) ? free_idx
                                                      : (int)(((a32 >> 6) ^ (a32 >> 12)) & 15u));
        s_st.villager_vis[idx].actor_va   = a32;
        s_st.villager_vis[idx].last_frame = cur_frame;
        s_st.villager_vis[idx].epoch      = ep;
    } else if (match_idx >= 0) {
        s_st.villager_vis[match_idx].actor_va = 0u;
    }
    for (int i = 0; i < 16; i++) {
        const VillagerVisEntry *e = &s_st.villager_vis[i];
        if (e->actor_va != 0u && e->epoch == ep) {
            uint32_t diff = (cur_frame >= e->last_frame) ? (cur_frame - e->last_frame)
                                                         : (e->last_frame - cur_frame);
            if (diff <= 1u) {
                count++;
            }
        }
    }
    perf_bucket_unlock(61u);
    return count;
}

// Wave Q10-3B: Tight 0.002f float epsilon replaces exact bitwise float equality so 1-ULP
// ground-snap / root sway / +-0.0f stops breaking stationary detection while any real move wakes immediately!
static inline bool perf_villager_is_stationary(const uint8_t *m, uint32_t a32, uint32_t xf32) {
    float vel = le_ldf32(m + xf32 + 0x290u);
    if (!isfinite(vel) || fabsf(vel) >= 0.002f || le_ld8(m + xf32 + 0x2c8u) != 0u) {
        return false;
    }
    float px = le_ldf32(m + xf32 + 0x278u);
    float py = le_ldf32(m + xf32 + 0x27cu);
    float pz = le_ldf32(m + xf32 + 0x280u);
    if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) {
        return false;
    }
    uint32_t qx_b = le_ld32(m + xf32 + 0x284u);
    uint32_t qy_b = le_ld32(m + xf32 + 0x288u);
    uint32_t qz_b = le_ld32(m + xf32 + 0x28cu);
    if ((qx_b | qy_b | qz_b) != 0u) {
        float qx = le_ldf32(m + xf32 + 0x284u);
        float qy = le_ldf32(m + xf32 + 0x288u);
        float qz = le_ldf32(m + xf32 + 0x28cu);
        if (!isfinite(qx) || !isfinite(qy) || !isfinite(qz) ||
            fabsf(px - qx) >= 0.002f ||
            fabsf(py - qy) >= 0.002f ||
            fabsf(pz - qz) >= 0.002f) {
            return false;
        }
    }
    uint64_t mc_va = le_ld64(m + a32 + 0x60u);
    if (mc_va != 0ull && perf_va_ok(mc_va, 0x8b0ull)) {
        uint64_t mdl = le_ld64(m + (uint32_t)mc_va + 0x8a8u);
        if (mdl != 0ull && perf_va_ok(mdl, 0x268ull)) {
            uint32_t m32 = (uint32_t)mdl;
            uint32_t mx_b = le_ld32(m + m32 + 0x244u);
            uint32_t my_b = le_ld32(m + m32 + 0x254u);
            uint32_t mz_b = le_ld32(m + m32 + 0x264u);
            if ((mx_b | my_b | mz_b) != 0u) {
                float mx = le_ldf32(m + m32 + 0x244u);
                float my = le_ldf32(m + m32 + 0x254u);
                float mz = le_ldf32(m + m32 + 0x264u);
                if (!isfinite(mx) || !isfinite(my) || !isfinite(mz) ||
                    fabsf(px - mx) >= 0.002f ||
                    fabsf(py - my) >= 0.002f ||
                    fabsf(pz - mz) >= 0.002f) {
                    return false;
                }
            }
        }
    }
    return true;
}

// Wave N N2 + Wave Q5 Arch A Rank 2 + Wave Q8 Rank 2.2: Authoritative cadence policy for Unified Background Villager Lockstep.
//   - Active ONLY when dense_island_active && gov >= 2 && live_cam_valid && cam.cut_cooldown == 0.
//   - Player (pid==1 || vt==0x040e3578) and speaking/lip-syncing/emoting/reacting Villagers 100% protected.
//   - Per-NPC dialogue shield replaces global ev=1 for stationary silent BG Villagers:
//       * Off-screen Mode-A ((mc_flags & 0x600) == 0 && dist > 20.0u; strict off-cam in ev=1): 6 Hz (cad 5, conserved 5*dt)!
//       * On-screen stationary silent BG (BOTH ev=0 and ev=1): > 10.0u -> 10 Hz (cad 3, conserved 3*dt),
//         > 4.5u -> 15 Hz (cad 2, conserved 2*dt), <= 4.5u -> 30 Hz (cad 1)! (submitDraw stays 30 Hz!)
//       * Moving BG: NEVER throttled in ev=1 or when !allow_moving; in ev=0 requires (off_cam || > 25u) && > 5u -> 15 Hz.
static uint32_t perf_villager_bg_cadence(const uint8_t *mem, uint64_t actor_va,
                                         uint32_t mc_flags, bool allow_moving, bool *out_stationary) {
    if (out_stationary) *out_stationary = false;
    if (!acnh_perf_dense_island_active()) return 1u;
    if (acnh_perf_cpu_gov_level() < 2u) return 1u;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x318ull)) return 1u;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return 1u;

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x15cu) == 1u || le_ld64(mem + a32) == 0x040e3578ull) {
        return 1u; // Hard Player shield
    }
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return 1u;
    }
    bool in_ev             = perf_in_event_cutscene(mem);
    bool strict_safe       = perf_villager_dialogue_emote_safe(mem, a32, false);
    bool ev_bystander_safe = false;
    if (!strict_safe) {
        if (!in_ev || !perf_villager_dialogue_emote_safe(mem, a32, true)) {
            return 1u;
        }
        ev_bystander_safe = true;
    }

    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) return 1u;
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return 1u;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) return 1u;

    bool ev_closeup = in_ev && acnh_perf_outdoor_dialogue_ev_active();

    if (!s_cfg.fg_npc_30hz) {
        // Legacy Wave Q17 cadence policy (exact rollback when fg_npc_30hz=0)
        bool offscreen  = ((mc_flags & 0x600u) == 0u) ||
                          (ev_closeup && (mc_flags & 0x200u) == 0u && dist_at_sq > 2025.0f);
        bool stationary = perf_villager_is_stationary(mem, a32, xf32);
        if (out_stationary) *out_stationary = stationary;
        if (stationary) {
            uint32_t streak = perf_villager_ev_stationary_streak(a32, ax, ay, az, true);
            if (ev_bystander_safe) {
                // Wave Q6/Q8 + Wave Q9-2B + Wave Q10-3B: Stationary silent cutscene bystander in ev=1:
                // settled >= 2f -> off-screen > 20u (strict off-cam) 6 Hz, ALL on-screen distances 15 Hz!
                // Active speakers/emoting/reacting/turning NPCs are 100% shielded above!
                if (streak >= 2u) {
                    if (offscreen && dist_at_sq > 400.0f && perf_is_strict_off_cam(&cam, ax, ay, az)) {
                        return 5u; // Off-screen Mode-A > 20u: 6 Hz (conserved 5*dt)
                    }
                    return 2u; // Mode-A 15 Hz (conserved 2*dt, submitDraw stays 30 Hz!)
                }
                return 1u;
            }
            if ((offscreen || (ev_closeup && strict_safe && dist_at_sq > 1225.0f)) &&
                dist_at_sq > 400.0f &&
                (!in_ev || perf_is_strict_off_cam(&cam, ax, ay, az))) {
                return 5u; // Off-screen Mode-A > 20u (or Wave W2 >35u strict off-cam): 6 Hz (conserved 5*dt)
            }
            if (dist_at_sq > 100.0f) return 3u; // > 10.0u: 10 Hz (submitDraw stays 30 Hz!)
            // Wave Q9-2B: Expand Mode-A 15 Hz to ALL stationary, non-speaking Villagers
            // (stationary >= 2f AND mouth/emote/reaction idle) regardless of dist_at in ev=0 or ev=1!
            if (dist_at_sq > 20.25f || streak >= 2u) return 2u;
            return 1u;
        }
        perf_villager_ev_stationary_streak(a32, 0.0f, 0.0f, 0.0f, false);
        if (in_ev) {
            if (ev_closeup && strict_safe && dist_at_sq > 1225.0f &&
                perf_is_strict_off_cam(&cam, ax, ay, az)) {
                return 5u; // Wave W2: > 35u strictly off-cam safe walking bystander -> 6 Hz!
            }
            return 1u; // Never throttle moving Villagers in ev=1!
        }
        float vx = cam.r0[0] * ax + cam.r0[1] * ay + cam.r0[2] * az + cam.r0[3];
        float nz = -(cam.r2[0] * ax + cam.r2[1] * ay + cam.r2[2] * az + cam.r2[3]);
        bool off_cam        = isfinite(vx) && isfinite(nz) &&
                              ((nz < -10.0f) || (fabsf(vx) > 0.85f * nz + 18.0f));
        bool q17_walk_trim  = (s_cfg.q16_actor_trim && acnh_perf_cpu_gov_level() >= 3u);
        float far_walk_sq   = q17_walk_trim ? 64.0f : 196.0f; // Wave Q17: >= 8.0u (gov>=3) / >= 14.0u (gov==2 or q16_actor_trim=0)
        bool far_walk       = (dist_at_sq >= far_walk_sq);
        if (q17_walk_trim && (offscreen || off_cam) && dist_at_sq > 784.0f) {
            return 5u; // Wave Q17: Off-screen / off-cam walking Villager > 28.0u -> 6 Hz (matches 6 Hz AS + 30 Hz pos sync!)
        }
        if (!allow_moving) {
            if ((offscreen || off_cam || far_walk) && dist_at_sq > 25.0f) {
                return 2u;
            }
            return 1u;
        }
        if (!offscreen && !off_cam && !far_walk) return 1u;
        if (dist_at_sq <= 25.0f) return 1u;
        return 2u;
    }

    // Wave T2: Native 30 Hz foreground NPC animation policy (Option 2: 30 Hz anim/skeleton/LookAt/SpringBone
    // when visible <= 55.0u and (in_ev || vis_cnt <= 6), keeping invisible flat-ground cosmetics at 15 Hz
    // and off-screen NPCs unchanged at 6-15 Hz; crowd >= 7 visible NPCs keeps <= 25.0u at 30 Hz / 25..55u at 15 Hz).
    uint32_t vis_mask   = acnh_perf_depth_shadow_clean_off_active() ? 0x200u : 0x600u;
    bool     offscreen  = ((mc_flags & vis_mask) == 0u) ||
                          (ev_closeup && (mc_flags & 0x200u) == 0u && dist_at_sq > 2025.0f);
    float    vx         = cam.r0[0] * ax + cam.r0[1] * ay + cam.r0[2] * az + cam.r0[3];
    float    nz         = -(cam.r2[0] * ax + cam.r2[1] * ay + cam.r2[2] * az + cam.r2[3]);
    bool     off_cam    = isfinite(vx) && isfinite(nz) &&
                          ((nz < -10.0f) || (fabsf(vx) > 0.85f * nz + 18.0f));
    bool     vis_fg     = (!offscreen && !off_cam && dist_at_sq <= 3025.0f); // <= 55.0u (5.5 tiles)
    uint32_t vis_cnt    = perf_villager_record_and_count_vis(a32, vis_fg, perf_cur_frame());
    bool     stationary = perf_villager_is_stationary(mem, a32, xf32);
    if (out_stationary) *out_stationary = stationary;
    if (stationary) {
        uint32_t streak = perf_villager_ev_stationary_streak(a32, ax, ay, az, true);
        if (offscreen || off_cam) {
            // Off-screen stationary: 100% unchanged from Wave Q17 (+ Wave W2 close-up outdoor dialogue > 35u 6 Hz)!
            if (ev_bystander_safe) {
                if (streak >= 2u) {
                    if (offscreen && dist_at_sq > 400.0f && perf_is_strict_off_cam(&cam, ax, ay, az)) {
                        return 5u; // Off-screen Mode-A > 20u: 6 Hz (conserved 5*dt)
                    }
                    return 2u; // Closer off-screen: 15 Hz
                }
                return 1u;
            }
            if ((offscreen || (ev_closeup && strict_safe && dist_at_sq > 1225.0f)) &&
                dist_at_sq > 400.0f &&
                (!in_ev || perf_is_strict_off_cam(&cam, ax, ay, az))) {
                return 5u; // Off-screen Mode-A > 20u (or Wave W2 >35u strict off-cam): 6 Hz (conserved 5*dt)
            }
            if (dist_at_sq > 20.25f || streak >= 2u) return 2u; // Closer off-screen: 15 Hz
            return 1u;
        }
        // Visible on-screen stationary (!offscreen && !off_cam):
        if (in_ev || vis_cnt <= 6u) {
            if (vis_fg) {
                return 1u; // <= 55.0u visible foreground NPC: native 30 Hz!
            }
            if (ev_bystander_safe && streak < 2u) {
                return 1u;
            }
            if (dist_at_sq > 6400.0f) return 3u; // > 80.0u distant on-screen stationary: 10 Hz
            return 2u;                           // > 55.0u..80.0u distant on-screen stationary: 15 Hz
        }
        // Crowd mode (!in_ev && vis_cnt > 6u — rare 7-10 NPC crowd on screen):
        if (dist_at_sq <= 625.0f) return 1u;  // <= 25.0u (2.5 tiles): native 30 Hz!
        if (dist_at_sq <= 3025.0f) return 2u; // 25..55u: 15 Hz
        return 3u;                            // > 55.0u stationary: 10 Hz
    }
    perf_villager_ev_stationary_streak(a32, 0.0f, 0.0f, 0.0f, false);
    if (in_ev) {
        if (ev_closeup && strict_safe && dist_at_sq > 1225.0f &&
            perf_is_strict_off_cam(&cam, ax, ay, az)) {
            return 5u; // Wave W2: > 35u strictly off-cam safe walking bystander in close-up dialogue -> 6 Hz!
        }
        return 1u; // Never throttle moving Villagers in ev=1!
    }
    bool q17_walk_trim = (s_cfg.q16_actor_trim && acnh_perf_cpu_gov_level() >= 3u);
    if (offscreen || off_cam) {
        // Off-screen / off-cam walking: 100% unchanged from Wave Q17!
        if (q17_walk_trim && dist_at_sq > 784.0f) {
            return 5u; // Off-screen / off-cam walking Villager > 28.0u -> 6 Hz (matches 6 Hz AS + 30 Hz pos sync!)
        }
        if (dist_at_sq <= 25.0f) return 1u;
        return 2u; // Closer off-screen walking: 15 Hz
    }
    // Visible on-screen walking (!offscreen && !off_cam):
    if (vis_cnt <= 6u) {
        if (vis_fg) {
            return 1u; // <= 55.0u visible foreground walking NPC: native 30 Hz!
        }
        return 2u;     // > 55.0u distant on-screen walking NPC: 15 Hz
    }
    // Crowd mode (!in_ev && vis_cnt > 6u — rare 7-10 NPC crowd on screen):
    if (dist_at_sq <= 625.0f) return 1u; // <= 25.0u (2.5 tiles): native 30 Hz!
    return 2u;                           // > 25.0u walking in crowd: 15 Hz
}

// Wave Q11 Cut #7 + Wave Q12 + Wave Q16 B#9 + Wave Q17 + Wave T2: Near/foreground flat-ground
// non-speaking Villagers (|ny - 1.0f| < 0.02f via HumanBase::getGroundNormal [actor+0xa0]->[+0x178]&1, [+0x4fe4]):
// stagger invisible secondary cosmetics (0x017d2810 handVis, 0x017d2ac0 bodyToCam/sway, 0x017d2cf0 FootIK,
// idle NpcXLink) at 15 Hz via ((fid + (a32 >> 4)) & 1) while keeping AS, skeleton/root matrices (0x01044020),
// LookAt, SpringBone, submitDraw, and Npc::calcP2/P3 at full 30 Hz!
// Under fg_npc_30hz=1: extends to stationary silent bystanders (allow_ev_bystander=true) and <= 55.0u,
// keeping active speaker, turning, reacting, jumping, and stair-climbing NPCs strictly at 30 Hz!
static bool perf_villager_near_walk_flat_cosmetic_skip(const uint8_t *mem, uint64_t actor_va) {
    if (!acnh_perf_dense_island_active()) return false;
    uint32_t gov = acnh_perf_cpu_gov_level();
    if (gov < 2u) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x318ull)) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    bool in_ev = perf_in_event_cutscene(mem);
    // Wave R1 B1 + Wave T2 + Wave U: Under fg_npc_30hz (or latched dense outdoor Island gov >= 3),
    // rely on per-actor perf_villager_dialogue_emote_safe() below instead of global !in_ev,
    // passing (in_ev && s_cfg.fg_npc_30hz) so ev == 0 ALWAYS enforces all 4 strict emote/reaction shields!
    bool allow_ev_cosmetic = s_cfg.fg_npc_30hz ||
                             (__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
                              (gov >= 3u));
    if (in_ev && !allow_ev_cosmetic) return false;

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x15cu) == 1u || le_ld64(mem + a32) == 0x040e3578ull) {
        return false; // Hard Player shield
    }
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u) {
        return false;
    }
    if (!perf_villager_dialogue_emote_safe(mem, a32, in_ev && s_cfg.fg_npc_30hz)) {
        return false; // Hard speaking / reacting / emoting / lip-syncing / turning / XLink / ELink shield
    }

    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) return false;
    uint32_t xf32 = (uint32_t)xf;
    if (!s_cfg.fg_npc_30hz && perf_villager_is_stationary(mem, a32, xf32)) {
        return false; // Legacy mode: stationary Villagers are handled by Mode-A above
    }

    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return false;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) {
        return false;
    }
    if (s_cfg.fg_npc_30hz) {
        if (dist_at_sq > 3025.0f) {
            return false; // Foreground <= 55.0u (5.5 tiles)
        }
    } else {
        float near_cap_sq = (s_cfg.q16_actor_trim && gov >= 3u) ? 64.0f : 196.0f;
        if (dist_at_sq >= near_cap_sq) {
            return false; // Strictly near (< 8u at gov>=3, < 14u otherwise) visible walking Villagers
        }
    }

    uint64_t pa0 = le_ld64(mem + a32 + 0xa0u);
    if (pa0 == 0ull || !perf_va_ok(pa0, 0x4fecull)) return false;
    uint32_t p32 = (uint32_t)pa0;
    if ((le_ld8(mem + p32 + 0x178u) & 1u) == 0u) return false;
    float ny = le_ldf32(mem + p32 + 0x4fe4u);
    if (!isfinite(ny) || fabsf(ny - 1.0f) >= 0.02f) return false;

    uint32_t fid = perf_cur_frame();
    return (((fid + (a32 >> 4)) & 1u) != 0u);
}

ACNH_HOT bool acnh_perf_villager_bg_15hz_skip(const uint8_t *mem, uint64_t actor_va,
                                               uint32_t mc_flags, bool allow_moving) {
    uint32_t cad = perf_villager_bg_cadence(mem, actor_va, mc_flags, allow_moving, NULL);
    if (cad <= 1u) {
        if (allow_moving) {
            return perf_villager_near_walk_flat_cosmetic_skip(mem, actor_va);
        }
        return false;
    }
    uint32_t cur_frame = perf_cur_frame();
    bool skip = ((((uint32_t)(actor_va >> 6) + cur_frame) % cad) != 0u);
    if (skip && !allow_moving) {
        perf_record_mode_a_actor_skipped((uint32_t)actor_va, cur_frame);
    }
    return skip;
}

// Wave I + Wave M V1 + Wave N N2: Villager/NPC AS conserved-dt throttle (bucket-locked 62u).
//   - Strictly pid in {5, 6, 25} (NEVER Player pid == 1 / vt == 0x040e3578!),
//     cam.cut_cooldown == 0, dense_island_latched:
//       * Off-screen ((mc_flags & 0x600) == 0), !ev, dist > 16u:
//           16..28u -> 10 Hz (cadence 3), > 28u -> 6 Hz (cadence 5)
//       * Wave N N2 Unified Background Villager 15 Hz Lockstep (cadence 2, conserved 2*dt):
//           ev=0 (> 5u, moving or stationary) OR ev=1 (> 6u, strictly stationary silent BG),
//           passing strengthened Dialogue/Emote/Reaction/Footstep/XLink shield!
//   - Returns true when SKIPPED (banks incoming_dt into pending_dt, sets *out_dt = 0.0f).
//   - Returns false when RUNNING (flushes any banked pending_dt into *out_dt = min(incoming_dt + banked_dt, 0.25f)).
//   - Instant wake & banked-dt flush on approach, dialogue, emote, reaction, cam cut, or cutscene move!
bool acnh_perf_villager_as_conserved_dt(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags,
                                        float incoming_dt, float *out_dt) {
    if (out_dt) *out_dt = incoming_dt;
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x278ull)) return false;

    uint32_t a32 = (uint32_t)actor_va;
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (!perf_is_villager_npc_pid(pid) || le_ld64(mem + a32) == 0x040e3578ull) {
        return false; // Hard Player (pid == 1 / vt == 0x040e3578) & non-Villager/NPC shield
    }

    uint32_t cadence = 1u;
    bool mode_a_stationary = false;
    // Wave Q10.5: ASController::calc receives frame-unit dt = 1.0f (data[0x0415a580] via GOT[0x043136f8])
    // in real ACNH gameplay, while unit tests also exercise seconds-unit dt = 1/30 s!
    bool is_frame_unit = (isfinite(incoming_dt) && incoming_dt >= 0.99f && incoming_dt <= 1.01f);
    bool is_sec_unit   = (isfinite(incoming_dt) && incoming_dt > 0.0f && incoming_dt <= (1.0f / 30.0f + 1e-6f));
    float flush_cap    = is_frame_unit ? 6.0f : 0.25f;
    if (s_cfg.enabled &&
        s_st.warmup_remaining == 0u &&
        __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
        (is_frame_unit || is_sec_unit) &&
        le_ld32(mem + a32 + 0x150u) == 1u &&
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) == 0u) {
        bool ev_closeup  = perf_outdoor_dialogue_ev_active_mem(mem);
        bool offscreen   = ((mc_flags & 0x600u) == 0u);
        bool ev_shd_only = (!offscreen && ev_closeup && (mc_flags & 0x200u) == 0u);
        if (offscreen || ev_shd_only) {
            PerfLiveCamSnap cam;
            if (perf_read_live_camera(&cam) && cam.cut_cooldown == 0u) {
                bool in_ev = perf_in_event_cutscene(mem);
                uint64_t xf = le_ld64(mem + a32 + 0x68u);
                if (xf != 0ull && perf_va_ok(xf, 0x284ull)) {
                    uint32_t xf32 = (uint32_t)xf;
                    float ax = le_ldf32(mem + xf32 + 0x278u);
                    float ay = le_ldf32(mem + xf32 + 0x27cu);
                    float az = le_ldf32(mem + xf32 + 0x280u);
                    if (isfinite(ax) && isfinite(ay) && isfinite(az) &&
                        fabsf(ax) < 1e6f && fabsf(ay) < 1e6f && fabsf(az) < 1e6f) {
                        float dx = ax - cam.at_x;
                        float dy = ay - cam.at_y;
                        float dz = az - cam.at_z;
                        float dist_at_sq = dx * dx + dy * dy + dz * dz;
                        bool eff_offscreen = offscreen || (ev_shd_only && dist_at_sq > 2025.0f);
                        // Wave Q5 Arch A Rank 2 + Wave W2: Unlock strictly off-screen Villager AS (> 16u)
                        // even in ev=1 (ignoring shadow-only 0x400u > 45u during close-up outdoor dialogue)!
                        if (eff_offscreen && isfinite(dist_at_sq) && dist_at_sq > 256.0f &&
                            (!in_ev || perf_is_strict_off_cam(&cam, ax, ay, az))) {
                            cadence = (dist_at_sq > 784.0f) ? 5u : 3u; // > 28u: 6 Hz, 16..28u: 10 Hz
                        }
                    }
                }
            }
        }
        // Wave Q8 Rank 2.1/2.2: Always evaluate perf_villager_bg_cadence (even when offscreen) so
        // stationary off-screen Mode-A Villagers (> 20u) unify to 6 Hz (cad 5) AND record
        // mode_a_stationary -> perf_record_mode_a_actor_skipped(a32, cur_frame)!
        bool is_stat = false;
        uint32_t bg_cad = perf_villager_bg_cadence(mem, actor_va, mc_flags, true, &is_stat);
        if (bg_cad > cadence) {
            cadence = bg_cad;
        }
        if (bg_cad > 1u) {
            mode_a_stationary = true; // Records Mode-A actor skip (stationary OR distant/offscreen walking!)
        }
    }

    // Fast exit when running at 30 Hz and zero actors have banked dt (zero lock overhead!)
    if (cadence <= 1u && __atomic_load_n(&s_st.villager_as_any_banked, __ATOMIC_RELAXED) == 0u) {
        return false;
    }

    uint32_t cur_frame   = perf_cur_frame();
    bool     should_skip = false;
    float    consumed_dt = 0.0f;

    perf_bucket_lock(62u);
    uint32_t ep = perf_combined_scene_epoch();
    if (cadence <= 1u) {
        VillagerAsEntry *e = perf_villager_as_slot_locked(a32, ep, false);
        if (e != NULL) {
            if (e->pending_dt > 0.0f) {
                consumed_dt           = e->pending_dt;
                e->pending_dt         = 0.0f;
                e->last_frame         = cur_frame;
                e->last_flushed_frame = cur_frame;
                e->last_flushed_dt    = consumed_dt;
            } else if (e->last_flushed_frame == cur_frame && e->last_flushed_dt > 0.0f) {
                consumed_dt        = e->last_flushed_dt;
                e->last_flushed_dt = 0.0f;
            }
        }
    } else {
        VillagerAsEntry *e = perf_villager_as_slot_locked(a32, ep, true);
        bool same_frame = false;
        if (e->epoch != ep || e->actor_va != a32) {
            e->actor_va           = a32;
            e->epoch              = ep;
            e->last_frame         = cur_frame;
            e->last_flushed_frame = 0u;
            e->pending_dt         = 0.0f;
            e->last_flushed_dt    = 0.0f;
        } else {
            same_frame    = (e->last_frame == cur_frame);
            e->last_frame = cur_frame;
        }
        float step_unit   = is_frame_unit ? incoming_dt : (1.0f / 30.0f);
        float max_pending = (float)(cadence - 1u) * step_unit + (is_frame_unit ? 1e-3f : 1e-5f);
        if (!same_frame &&
            (e->pending_dt + incoming_dt) <= max_pending &&
            (e->pending_dt + incoming_dt) <= flush_cap &&
            (((a32 >> 6) + cur_frame) % cadence) != 0u) {
            e->pending_dt += incoming_dt;
            e->last_flushed_dt = 0.0f;
            __atomic_store_n(&s_st.villager_as_any_banked, 1u, __ATOMIC_RELAXED);
            should_skip = true;
        } else if (e->pending_dt > 0.0f) {
            consumed_dt           = e->pending_dt;
            e->pending_dt         = 0.0f;
            e->last_flushed_frame = cur_frame;
            e->last_flushed_dt    = consumed_dt;
        } else if (same_frame && e->last_flushed_frame == cur_frame && e->last_flushed_dt > 0.0f) {
            // Same-frame handoff from t16 -> t41: deliver the exact banked dt flushed by t16!
            consumed_dt        = e->last_flushed_dt;
            e->last_flushed_dt = 0.0f;
        }
    }
    perf_bucket_unlock(62u);

    if (should_skip) {
        if (mode_a_stationary) {
            perf_record_mode_a_actor_skipped(a32, cur_frame);
        }
        if (out_dt) *out_dt = 0.0f;
        return true;
    }
    if (consumed_dt > 0.0f && isfinite(incoming_dt) && incoming_dt > 0.0f) {
        float cap = (consumed_dt > 0.5f || incoming_dt > 0.5f) ? 6.0f : 0.25f;
        float total = incoming_dt + consumed_dt;
        if (total > cap) total = cap;
        if (out_dt) *out_dt = total;
    }
    return false;
}

// Wave J: Distant / off-camera Fish AI 10 Hz staggered throttle (1-in-3).
// Returns true (skip) ONLY when gov >= 2, dense_island_active(), live camera valid,
// !cam_cut_cooldown, !event_cutscene, and (off_cam || dist_at > 30.0f), staggered via ((actor_va>>6)+frame)%3 != 0.
bool acnh_perf_should_throttle_distant_fish(const uint8_t *mem, uint32_t actor_va,
                                            float px, float pz) {
    if (!acnh_perf_dense_island_active()) return false;
    if (acnh_perf_cpu_gov_level() < 2u) return false;
    if (!isfinite(px) || !isfinite(pz) || fabsf(px) >= 1e6f || fabsf(pz) >= 1e6f) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    (void)mem; // Wave Q5 Arch A Rank 2: Unlock critters in ev=1!

    float py = cam.at_y;
    float dx = px - cam.at_x;
    float dz = pz - cam.at_z;
    float dist_at_sq = dx * dx + dz * dz;
    float vx = cam.r0[0] * px + cam.r0[1] * py + cam.r0[2] * pz + cam.r0[3];
    float nz = -(cam.r2[0] * px + cam.r2[1] * py + cam.r2[2] * pz + cam.r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) return false;

    bool off_cam  = (nz < -12.0f) || (fabsf(vx) > 0.85f * nz + 18.0f);
    bool far_fish = (dist_at_sq > 900.0f); // strictly dist_at > 30.0f
    if (!off_cam && !far_fish) return false;

    uint32_t frame = perf_cur_frame();
    return ((((actor_va >> 6) + frame) % 3u) != 0u);
}

// Pure read-only single-player check matching 0x0119da00() == 0 ([m0+0x476] <= 1)
// AND 0x0119da30() != 0 (via GOT 0x042d0df0): returns false for both multiplayer guests & hosts.
static inline bool perf_is_single_player(const uint8_t *mem) {
    if (!mem || !perf_va_ok(ACNH_PERF_NET_GOT_VA, 8ull)) return false;
    uint64_t m_slot = le_ld64(mem + (uint32_t)ACNH_PERF_NET_GOT_VA);
#ifdef ACNH_PERF_HOOKS_STANDALONE
    if (m_slot == 0ull) return true; // Unpopulated net GOT in standalone host tests -> single-player
#endif
    if (!perf_va_ok(m_slot, 8ull)) return false;
    uint64_t mgr64 = le_ld64(mem + (uint32_t)m_slot);
    if (!perf_va_ok(mgr64, 0x18ull)) return false;
    uint64_t m0 = le_ld64(mem + (uint32_t)mgr64);
    if (!perf_va_ok(m0, 0x480ull)) return false;
    if (le_ld8(mem + (uint32_t)m0 + 0x476u) > 1u) return false; // > 1 player connected (multiplayer)
    uint8_t idx = le_ld8(mem + (uint32_t)m0 + 0x473u);
    if (idx == 0xffu) return true;
    uint32_t sl = (uint32_t)m0 + 0x48u + ((idx < 8u) ? ((uint32_t)idx << 7) : 0u);
    if ((le_ld8(mem + sl) & 8u) == 0u) return true;
    uint64_t sub = le_ld64(mem + (uint32_t)mgr64 + 0x10u);
    if (!perf_va_ok(sub, 0x180ull)) return false;
    uint32_t bsl = (uint32_t)sub + 0x108u + ((idx < 8u) ? ((uint32_t)idx * 12u) : 0u);
    return le_ld8(mem + bsl + 0xau) != 0u;
}

// Wave N Cut 5: Strict off-camera idle Fish P1 10 Hz gate (1-in-3 staggered).
// Requires single-player, !event_cutscene, dense_island && gov >= 2, cam.cut_cooldown == 0,
// AND BOTH off_cam && dist_at > 30.0f (NEVER throttles visible or close Fish in P1!).
bool acnh_perf_should_throttle_distant_fish_p1(const uint8_t *mem, uint32_t actor_va,
                                               float px, float pz) {
    if (!acnh_perf_dense_island_active()) return false;
    if (acnh_perf_cpu_gov_level() < 2u) return false;
    if (mem == NULL || actor_va == 0u) return false;
    if (!isfinite(px) || !isfinite(pz) || fabsf(px) >= 1e6f || fabsf(pz) >= 1e6f) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;
    // Wave Q5 Arch A Rank 2: Unlock off-cam distant fish P1 in ev=1 (still single-player + strict off_cam && >30u)!
    if (!perf_is_single_player(mem)) return false;

    float py = cam.at_y;
    float dx = px - cam.at_x;
    float dz = pz - cam.at_z;
    float dist_at_sq = dx * dx + dz * dz;
    float vx = cam.r0[0] * px + cam.r0[1] * py + cam.r0[2] * pz + cam.r0[3];
    float nz = -(cam.r2[0] * px + cam.r2[1] * py + cam.r2[2] * pz + cam.r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) return false;

    bool off_cam  = (nz < -12.0f) || (fabsf(vx) > 0.85f * nz + 18.0f);
    bool far_fish = (dist_at_sq > 900.0f); // strictly dist_at > 30.0f
    if (!off_cam || !far_fish) return false;

    uint32_t frame = perf_cur_frame();
    return ((((actor_va >> 6) + frame) % 3u) != 0u);
}

// Wave J: On-screen NPC secondary component staggered throttle.
// Returns true (skip) ONLY when gov >= 2, dense_island_active(), cadence >= 2,
// and (((uint32_t)(actor_va >> 6) + frame) % cadence) != 0u.
ACNH_HOT bool acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    if (cadence < 2u) return false;
    if (!acnh_perf_dense_island_active()) return false;
    if (acnh_perf_cpu_gov_level() < 2u) return false;
    uint32_t frame = perf_cur_frame();
    return ((((uint32_t)(actor_va >> 6) + frame) % cadence) != 0u);
}

// Per-core epoch-validated 2-way set-associative first-seen warmup table (ZERO cross-core races,
// ZERO memset invalidation races, eliminates direct-mapped slot collision thrashing on dense islands).
static ActorAgeEntry *perf_age_lookup_2way(ActorAgeEntry tbl[ACNH_ACTOR_AGE_SETS][2],
                                           uint32_t va, uint32_t cur_frame, uint32_t min_age,
                                           uint32_t epoch) {
    uint32_t set = ((va >> 6) ^ (va >> 16)) & (ACNH_ACTOR_AGE_SETS - 1u);
    ActorAgeEntry *w0 = &tbl[set][0];
    if (w0->epoch == epoch && w0->va == va) {
        uint32_t age = cur_frame - w0->first_frame;
        return (age >= min_age && age <= 0x80000000u) ? w0 : NULL;
    }
    ActorAgeEntry *w1 = &tbl[set][1];
    if (w1->epoch == epoch && w1->va == va) {
        uint32_t age = cur_frame - w1->first_frame;
        return (age >= min_age && age <= 0x80000000u) ? w1 : NULL;
    }
    ActorAgeEntry *dst;
    if (w0->epoch != epoch || w0->va == 0u) {
        dst = w0;
    } else if (w1->epoch != epoch || w1->va == 0u) {
        dst = w1;
    } else {
        uint32_t a0 = cur_frame - w0->first_frame;
        uint32_t a1 = cur_frame - w1->first_frame;
        dst = (a0 >= a1) ? w0 : w1;
    }
    dst->first_frame    = cur_frame;
    dst->va             = va;
    dst->epoch          = epoch;
    dst->p3_drift_epoch = 0u;
    return NULL;
}

static bool perf_age_ready_2way(ActorAgeEntry tbl[ACNH_ACTOR_AGE_SETS][2],
                                uint32_t va, uint32_t cur_frame, uint32_t min_age, uint32_t epoch) {
    return perf_age_lookup_2way(tbl, va, cur_frame, min_age, epoch) != NULL;
}

// 160-bit static ActorProfileId ([actor+0x15c], 0..157) whitelists.
// Default = NEVER skip (shields ALL Player/NPC/Camera/EventFlow/Door/UI/Mgr actors!).
// Tier-A (Static Outdoor Decorative Props — safe for Phase 0, Phase 2, AND stationary Phase 3):
//   { 9, 14 (FieldActor), 18, 37, 43, 48, 49, 64, 65, 66, 67, 68, 69, 70, 73, 74, 75, 76,
//     92, 93, 94, 95, 131, 132, 144, 145, 146, 147, 148, 149, 150, 151, 152 }
static const uint32_t k_actor_tier_a_mask[5] = {
    (1u << 9) | (1u << 14) | (1u << 18),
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

// Interacting tree/bush FgActor (vt=0x04060418, pid=18): spawned only for the 1-2 trees/bushes
// currently playing SwingShake / HitAxeShake / CollidShake / BushSwingShake / ReadyShake / Fall
// ([actor+0x294] != 0 or active shake/fade flags [actor+0x29b] & 0x0b != 0). Keep at 100% 30 Hz
// so tree shaking runs at full native 1:1 speed with the player's hands (0.00 ms FPS cost).
static inline bool perf_is_active_fg_tree_actor(const uint8_t *mem, uint64_t actor_va) {
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x29cull)) return false;
    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld64(mem + a32) != 0x04060418ull) return false;
    return (le_ld32(mem + a32 + 0x294u) != 0u ||
            (le_ld8(mem + a32 + 0x29bu) & 0x0bu) != 0u);
}

// 6A. P1 Strictly Distance- & Frustum-Gated Far/Off-Camera Actor Phase Stagger (called by 0x01028cb0 HLE):
//     Phase 0 & Phase 2 ONLY — NEVER Phase 1 or Phase 3! (ModelComponent::submitDraw runs ONLY in Phase 3.)
//     Active strictly under Island load (draws >= 400 && pres >= 0.35 && warmup == 0 && has_live_cam):
//       - 100% 30 Hz (NEVER staggered): Player, Villagers/NPCs, Camera, UI, EventFlow, Door, Managers,
//         actors within dist <= 35.0f (3.5 tiles) AND inside camera frustum, and any actor without a
//         known valid world position!
//       - 15 Hz (cadence 2 = every 2nd frame): off-camera actors (behind camera or outside side frustum,
//         dist <= 65u) OR far background whitelisted actors (dist > 35.0f, inside frustum)!
//       - 7.5 Hz (cadence 4 = every 4th frame): very far off-camera actors (dist > 65.0f & off-camera)!
static uint32_t perf_actor_phase_cadence(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    perf_ensure_init();
    uint32_t pf = acnh_perf_fast_flags();
    bool opaque_2d = (pf & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
    // Wave W4.8 Opt 4 + Wave W5.6: During verified opaque 2D overlay (e.g. Nook Miles):
    //   - Phase 1 ALWAYS stays 100% 30 Hz.
    //   - Phase 0 runs cadence 4 (7.5 Hz) on unshielded background 3D actors while keeping
    //     UI/Player/NPC/EventFlow/Camera/Door/Managers, edited PutItems, and UI previews 100% 30 Hz!
    //   - Phase 2 & 3 run cadence 6 (5 Hz) on unshielded background 3D actors.
    if (opaque_2d && phase == 1u) {
        return 1u;
    }
    bool opaque_2d_p023 = opaque_2d && (phase == 0u || phase == 2u || phase == 3u);
    // 1. Master / Island load / live-camera / Phase-1 & Phase-4+ / VA gate
    if (!s_cfg.enabled || (!s_cfg.enable_actor_phase_stagger && !opaque_2d_p023) ||
        (!perf_stagger_island_active() && !opaque_2d_p023) ||
        phase == 1u || phase > 3u ||
        perf_cam_cut_active() ||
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

    // 3. ActorProfileId ([actor+0x15c], 0..157) Shield:
    //    Player, Villagers/NPCs, Camera, UI, EventFlow, Door, Demo, Managers, and active FgActor trees -> NEVER staggered!
    if (perf_is_active_fg_tree_actor(mem, actor_va)) {
        return 1u;
    }
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (pid >= 158u) {
        return 1u;
    }
    uint32_t word = pid >> 5;
    uint32_t bit  = 1u << (pid & 31u);
    bool is_tier_a     = ((k_actor_tier_a_mask[word] & bit) != 0u);
    bool is_tier_b     = ((k_actor_tier_b_mask[word] & bit) != 0u);
    bool is_putitem    = (le_ld64(mem + a32) == 0x04073948ull);
    bool is_unshielded = ((k_comp_shield_actor_mask[word] & bit) == 0u) || is_putitem;
    if (!is_unshielded) {
        return 1u;
    }
    bool idle_putitem = false;
    if (is_putitem) {
        // PutItem EditState::cNone is [actor+0x8e8] == 0 (verified in t35_human_p23.c:5640).
        idle_putitem = (perf_va_ok((uint64_t)a32, 0x8ecu) && le_ld32(mem + a32 + 0x8e8u) == 0u);
    }

    // Wave W4.8 Opt 4 + Wave W5.6: Throttle unshielded background 3D actors during verified opaque 2D overlay:
    //   - Phase 0: cadence 4 (7.5 Hz)
    //   - Phase 2 & 3: cadence 6 (5 Hz)
    // Player/NPC/UI/EventFlow/Camera/Door/Managers (filtered by is_unshielded above), edited PutItems,
    // and non-main-view UI preview actors (mc+0x8b0 != 0) remain 100% 30 Hz!
    if (opaque_2d_p023) {
        if (is_putitem && !idle_putitem) {
            return 1u;
        }
        uint64_t mc = le_ld64(mem + a32 + 0x60u);
        if (mc != 0ull && perf_va_ok(mc, 0x8b4ull) &&
            le_ld32(mem + (uint32_t)mc + 0x8b0u) != 0u) {
            return 1u;
        }
        return (phase == 0u) ? 4u : 6u;
    }

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) {
        return 1u;
    }

    // 4. Live 3D Camera Frustum + Distance Shield via TransformComponent* ([actor+0x68])
    uint64_t xf = le_ld64(mem + a32 + 0x68u);
    if (xf == 0ull || !perf_va_ok(xf, 0x2d0ull)) {
        return 1u; // No known valid world position -> 100% 30 Hz
    }
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        fabsf(ax) >= 1e6f || fabsf(ay) >= 1e6f || fabsf(az) >= 1e6f) {
        return 1u;
    }

    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    float vx = cam.r0[0] * ax +
               cam.r0[1] * ay +
               cam.r0[2] * az +
               cam.r0[3];
    float nz = -(cam.r2[0] * ax +
                 cam.r2[1] * ay +
                 cam.r2[2] * az +
                 cam.r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
        return 1u;
    }

    // Wave H + Wave M M4 + Wave N N4a + Wave Q5 Arch A Rank 5:
    // Deep-Offscreen Stationary Tier-A / idle PutItem (vt=0x04073948) Phase 3 Throttle:
    // Strictly requires latched dense outdoor Island, stationary Transform, ModelComponent outside
    // BOTH main & shadow frustums + no active/prev-vis/parent-vis flag ((mc_flags & 0x1602u) == 0u,
    // main view [mc+0x8b0] == 0), plus cam_drift_epoch wake!
    //   - Strictly off_cam: dist > 12u (144.0f), max_cam_move = 3.00f (Wave Q12), cad = 6 (> 28u) / 3 (12..28u).
    //   - Inside view cone (!off_cam, Tier-A only): dist > 28u (784.0f), max_cam_move = 0.05f, cad = 3.
    bool off_cam = (nz < -10.0f) || (fabsf(vx) > 0.85f * nz + 18.0f);
    if (phase == 3u) {
        float max_cam_move = off_cam ? 3.00f : 0.05f;
        float min_dist_sq  = off_cam ? 144.0f : 784.0f;
        bool  p3_eligible  = is_tier_a || (idle_putitem && off_cam);
        if (!p3_eligible ||
            !__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
            cam.move_dist >= max_cam_move ||
            dist_at_sq <= min_dist_sq) {
            return 1u;
        }
        if (le_ldf32(mem + xf32 + 0x290u) != 0.0f || le_ld8(mem + xf32 + 0x2c8u) != 0u) {
            return 1u; // Non-stationary transform -> 30 Hz
        }
        uint64_t mc = le_ld64(mem + a32 + 0x60u);
        if (mc == 0ull || !perf_va_ok(mc, 0x900ull)) {
            return 1u;
        }
        uint32_t mc32 = (uint32_t)mc;
        if (le_ld32(mem + mc32 + 0x8b0u) != 0u) {
            return 1u; // Non-main view -> 30 Hz
        }
        uint64_t p3_mdl = le_ld64(mem + mc32 + 0x8a8u);
        if (p3_mdl != 0ull && (p3_mdl >> 32) == 0ull &&
            acnh_perf_model_has_bind_light((uint32_t)p3_mdl)) {
            return 1u; // Wave W.4 Tent Light Fix 2B: active ModelBindLight owner -> 30 Hz Phase 3!
        }
        uint32_t p3_mc_flags = le_ld32(mem + mc32 + 0x8f8u);
        uint32_t p3_vis_mask = 0x1602u;
        if ((p3_mc_flags & 0x600u) == 0x400u && dist_at_sq > 2025.0f &&
            perf_outdoor_dialogue_ev_active_mem(mem)) {
            p3_vis_mask = 0x1200u; // Wave W2: ignore shadow-only 0x400u (> 45u) in close-up outdoor dialogue!
        }
        if ((p3_mc_flags & p3_vis_mask) != 0u) {
            return 1u; // Visible, shadow-casting, active/prev-vis, or parent-vis -> instant 30 Hz!
        }
        return (off_cam && dist_at_sq > 784.0f) ? 6u : 3u;
    }

    bool prop_dense  = __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED);
    uint32_t gov     = prop_dense ? perf_prop_gov_level() : 0u;
    bool dense_heavy = prop_dense && perf_dense_island_heavy();

    // Wave Q5 Arch A Rank 5: Stationary Tier-A / idle PutItem P0 (no active AS, (model+0x280 & 1) == 0)
    // tightened under dense_heavy && gov >= 2 to 6 Hz (<= 15u) / 3.75 Hz (> 15u) / 2 Hz (off_cam)!
    if (phase == 0u && dense_heavy && gov >= 2u && (is_tier_a || idle_putitem)) {
        bool stationary_p0 = (le_ldf32(mem + xf32 + 0x290u) == 0.0f &&
                              le_ld8(mem + xf32 + 0x2c8u) == 0u);
        if (stationary_p0) {
            uint32_t px_b = le_ld32(mem + xf32 + 0x278u);
            uint32_t py_b = le_ld32(mem + xf32 + 0x27cu);
            uint32_t pz_b = le_ld32(mem + xf32 + 0x280u);
            uint32_t qx_b = le_ld32(mem + xf32 + 0x284u);
            uint32_t qy_b = le_ld32(mem + xf32 + 0x288u);
            uint32_t qz_b = le_ld32(mem + xf32 + 0x28cu);
            if ((qx_b | qy_b | qz_b) != 0u &&
                (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                stationary_p0 = false;
            }
            if (stationary_p0) {
                uint64_t mc = le_ld64(mem + a32 + 0x60u);
                if (mc != 0ull && perf_va_ok(mc, 0x900ull)) {
                    uint64_t mdl = le_ld64(mem + (uint32_t)mc + 0x8a8u);
                    if (mdl != 0ull && perf_va_ok(mdl, 0x284ull)) {
                        uint32_t m32 = (uint32_t)mdl;
                        if ((le_ld8(mem + m32 + 0x280u) & 1u) != 0u) {
                            stationary_p0 = false; // Model transform dirty -> instant 30 Hz wake!
                        } else {
                            uint32_t mx_b = le_ld32(mem + m32 + 0x244u);
                            uint32_t my_b = le_ld32(mem + m32 + 0x254u);
                            uint32_t mz_b = le_ld32(mem + m32 + 0x264u);
                            if ((mx_b | my_b | mz_b) != 0u &&
                                (px_b != mx_b || py_b != my_b || pz_b != mz_b)) {
                                stationary_p0 = false;
                            }
                            if (stationary_p0) {
                                // Require no active AnimationSequence callback on the model!
                                uint64_t cb = le_ld64(mem + m32 + 0x58u);
                                if (cb != 0ull) {
                                    if (!perf_va_ok(cb, 8ull)) {
                                        stationary_p0 = false;
                                    } else {
                                        uint64_t cb_vt = le_ld64(mem + (uint32_t)cb);
                                        if (cb_vt == 0x0415a640ull) {
                                            // Standard non-AS ModelCalcCallback -> OK
                                        } else if ((cb_vt == 0x0415a4a0ull || cb_vt == 0x040225f0ull) &&
                                                   cb >= PERF_VA_LO + 0xb8ull &&
                                                   perf_va_ok(cb - 0xb8ull, 0x2bcu) &&
                                                   perf_msync_as_ctrl_idle(mem, (uint32_t)cb - 0xb8u)) {
                                            // AS callback with verified idle AS controller -> OK
                                        } else {
                                            stationary_p0 = false;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (stationary_p0) {
            if (off_cam)              return 15u; // off_cam: 2 Hz
            if (dist_at_sq > 225.0f)  return 8u;  // > 15u: 3.75 Hz
            return 5u;                            // <= 15u: 6 Hz
        }
    }

    if (off_cam) {
        // Under sustained Island governor pressure (gov >= 2 && dense_heavy):
        //   off-cam > 28u (784) -> 3.75 Hz (cadence 8), <= 28u -> 7.5 Hz (cadence 4).
        // Under normal/moderate load: dense_heavy > 35u -> 7.5 Hz, else > 65u -> 7.5 Hz, nearer -> 15 Hz.
        // Player/Villagers/NPCs/Camera/UI/EventFlow/Door/Demo/Managers are 100% shielded above!
        if (dense_heavy && gov >= 2u) {
            return (dist_at_sq > 784.0f) ? 8u : 4u;
        }
        float far_off_sq = dense_heavy ? 1225.0f : 4225.0f;
        return (dist_at_sq > far_off_sq) ? 4u : 2u;
    }

    // Inside camera frustum:
    //   - Wave N N4a + Cut 4: Stationary Tier-A props at dense_heavy && gov >= 2:
    //       * P0 (only runs 0x0102e470 + 0x01043de0, instant wake on pos/dirty/vis/cam_cut):
    //           <= 10u -> 15 Hz (cad 2), 10..20u -> 10 Hz @ gov>=3 / 15 Hz @ gov==2, > 20u -> 7.5 Hz (cad 4).
    //       * P2: fg_on_sq lowered 400.0f -> 100.0f (10u): <= 10u 30 Hz, 10..20u 15 Hz, > 20u 7.5 Hz.
    //   - Normal / moving / Tier-B: <= 35u (<= 20u heavy) 30 Hz; background Tier A/B 15 Hz (7.5 Hz > 28u @ gov>=3).
    if (is_tier_a && dense_heavy && gov >= 2u) {
        bool stationary_xf = (le_ldf32(mem + xf32 + 0x290u) == 0.0f &&
                              le_ld8(mem + xf32 + 0x2c8u) == 0u);
        if (stationary_xf) {
            uint32_t px_b = le_ld32(mem + xf32 + 0x278u);
            uint32_t py_b = le_ld32(mem + xf32 + 0x27cu);
            uint32_t pz_b = le_ld32(mem + xf32 + 0x280u);
            uint32_t qx_b = le_ld32(mem + xf32 + 0x284u);
            uint32_t qy_b = le_ld32(mem + xf32 + 0x288u);
            uint32_t qz_b = le_ld32(mem + xf32 + 0x28cu);
            if ((qx_b | qy_b | qz_b) != 0u &&
                (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                stationary_xf = false;
            }
            if (stationary_xf && phase == 0u) {
                uint64_t mc = le_ld64(mem + a32 + 0x60u);
                if (mc != 0ull && perf_va_ok(mc, 0x900ull)) {
                    uint64_t mdl = le_ld64(mem + (uint32_t)mc + 0x8a8u);
                    if (mdl != 0ull && perf_va_ok(mdl, 0x284ull)) {
                        uint32_t m32 = (uint32_t)mdl;
                        if ((le_ld8(mem + m32 + 0x280u) & 1u) != 0u) {
                            stationary_xf = false; // Model transform dirty -> instant 30 Hz wake!
                        } else {
                            uint32_t mx_b = le_ld32(mem + m32 + 0x244u);
                            uint32_t my_b = le_ld32(mem + m32 + 0x254u);
                            uint32_t mz_b = le_ld32(mem + m32 + 0x264u);
                            if ((mx_b | my_b | mz_b) != 0u &&
                                (px_b != mx_b || py_b != my_b || pz_b != mz_b)) {
                                stationary_xf = false;
                            }
                        }
                    }
                }
            }
        }
        if (stationary_xf) {
            if (phase == 0u) {
                if (dist_at_sq > 400.0f) return 4u;                     // > 20u: 7.5 Hz
                if (dist_at_sq > 100.0f) return (gov >= 3u) ? 3u : 2u;  // 10..20u: 10 Hz / 15 Hz
                return 2u;                                               // <= 10u: 15 Hz
            }
            // Phase 2 stationary Tier-A: fg_on_sq = 100.0f (10u)
            if (dist_at_sq <= 100.0f) return 1u;
            if (dist_at_sq > 400.0f)  return 4u;
            return 2u;
        }
    }

    // Wave T B1 + Wave W2: On latched dense outdoor Island gov>=3 !cam_cut, extend 15 Hz Phase 0/2
    // decimation to mid-range (> 12u when !ev, strictly > 35u during close-up outdoor dialogue)
    // non-stationary Tier-A & idle PutItem props (NEVER Tier-B critters, NEVER Player/NPC/Camera/UI/Tools/Phase 1/3!).
    if (dense_heavy && (is_tier_a || idle_putitem) &&
        acnh_perf_b1_midrange_decim_enabled()) {
        bool in_ev_b1 = perf_in_event_cutscene(mem);
        if (!in_ev_b1 && dist_at_sq > 144.0f && dist_at_sq <= 400.0f) {
            return 2u;
        }
        if (in_ev_b1 && acnh_perf_outdoor_dialogue_ev_active() &&
            !is_tier_a && dist_at_sq > 1225.0f) {
            return 2u;
        }
    }

    float fg_on_sq = dense_heavy ? 400.0f : 1225.0f;
    if (dist_at_sq <= fg_on_sq) {
        return 1u;
    }
    if (!is_tier_a && !is_tier_b) {
        return 1u;
    }
    if (dense_heavy && gov >= 3u && is_tier_a && dist_at_sq > 784.0f) {
        return 4u;
    }
    return 2u;
}

// Wave T B1: Guarded mid-range 15 Hz non-player actor decimation helper.
// Pure read-only guest mem + camera math (ZERO allocations, ZERO locks, FP_CONTRACT OFF safe).
// Strictly returns false if !b1_midrange_decim_enabled(), no live camera, cam_cut_cooldown > 0,
// EventFlow cutscene active, inactive/dying/post-phase1 actor, Player/PlayerParts/Camera/UI/
// EventFlow/Door/Manager/Tool/UnitIcon/Insect/Fish/speaking-NPC, or close actor (<= 12.0u
// on-screen, or <= 8.0u off-screen). For eligible mid-range non-player actors (> 12.0u, or
// off-screen > 8.0u): deterministic checkerboard 15 Hz skip (((actor_va >> 4) ^ frame) & 1) != 0!
ACNH_HOT bool acnh_perf_b1_should_skip_midrange_actor(const uint8_t *mem, uint64_t actor_va,
                                                       uint32_t mc_flags, float px, float pz) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || !s_cfg.b1_midrange_decim || !s_cfg.q16_actor_trim) return false;
    if (mem == NULL || actor_va == 0ull || !perf_va_ok(actor_va, 0x268ull)) return false;
    bool in_ev      = perf_in_event_cutscene(mem);
    bool ev_closeup = false;
    bool opaque_2d  = (acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
    if (in_ev && !opaque_2d) {
        ev_closeup = acnh_perf_outdoor_dialogue_ev_active();
        if (!ev_closeup) return false;
    }
    if (!acnh_perf_b1_midrange_decim_enabled()) return false;
    if (!isfinite(px) || !isfinite(pz) || fabsf(px) >= 1e6f || fabsf(pz) >= 1e6f) return false;

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;

    uint32_t a32 = (uint32_t)actor_va;
    if (le_ld32(mem + a32 + 0x150u) != 1u ||
        (le_ld32(mem + a32 + 0x248u) & 0x3882u) != 0u ||
        le_ld8(mem + a32 + 0x260u) != 0u) {
        return false;
    }
    if (perf_is_player_or_parts_actor(mem, actor_va) ||
        perf_is_active_fg_tree_actor(mem, actor_va)) {
        return false;
    }
    uint32_t pid = le_ld32(mem + a32 + 0x15cu);
    if (pid >= 158u || perf_is_bug_or_fish_pid(pid) || pid == 137u || pid == 140u) {
        return false; // Shield out-of-range PIDs, Insects, Fish, SeaCreatures, Birds
    }
    uint64_t avt     = le_ld64(mem + a32);
    bool is_villager = perf_is_villager_npc_pid(pid);
    bool is_npc_part = (pid >= 126u && pid <= 130u);
    bool is_putitem  = (avt == 0x04073948ull);
    if (is_putitem && (!perf_va_ok((uint64_t)a32, 0x8ecu) || le_ld32(mem + a32 + 0x8e8u) != 0u)) {
        return false; // Active/edited PutItem stays 30 Hz
    }
    if ((k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) != 0u &&
        !is_villager && !is_npc_part && !is_putitem) {
        return false; // Shield Camera, UI, UnitIcon/Preview, Tools, Door, EventFlow, Demo, Managers
    }
    if (is_villager && avt == 0x040d58a0ull &&
        !perf_villager_dialogue_emote_safe(mem, a32, false)) {
        return false; // Shield speaking / emoting / reacting / lip-syncing Villagers
    }
    uint64_t mc_va = le_ld64(mem + a32 + 0x60u);
    if (mc_va != 0ull && perf_va_ok(mc_va, 0x8b4ull) &&
        le_ld32(mem + (uint32_t)mc_va + 0x8b0u) != 0u) {
        return false; // Non-main-view UI/preview actor stays 30 Hz
    }

    float dx = px - cam.at_x;
    float dz = pz - cam.at_z;
    float dist_at_sq = dx * dx + dz * dz;
    if (!isfinite(dist_at_sq)) return false;

    if (ev_closeup) {
        // Wave W2: Hard <= 35u shield in close-up outdoor dialogue (NEVER skip <= 35u, even if off-screen!)
        if (dist_at_sq <= 1225.0f) {
            return false;
        }
        bool offscreen = ((mc_flags & 0x610u) == 0u) ||
                         ((mc_flags & 0x210u) == 0u && dist_at_sq > 2025.0f);
        if (s_cfg.fg_npc_30hz && is_npc_part && !offscreen && dist_at_sq <= 3025.0f) {
            return false; // Wave U: Keep foreground visible NpcParts (pid 126..130 <= 55.0u) 100% locked to 30 Hz Villager!
        }
    } else {
        // Off-screen accepts both real ACNH [mc+0x8f8] vis bits (0x200|0x400) and bit 4 (0x10)
        bool offscreen = ((mc_flags & 0x610u) == 0u);
        if (dist_at_sq <= 144.0f && !(offscreen && dist_at_sq > 64.0f)) {
            return false; // Close actors (<= 12.0u on-screen, <= 8.0u off-screen) stay 100% 30 Hz!
        }
        if (s_cfg.fg_npc_30hz && is_npc_part && !offscreen && dist_at_sq <= 3025.0f) {
            return false; // Wave U: Keep foreground visible NpcParts (pid 126..130 <= 55.0u) 100% locked to 30 Hz Villager!
        }
    }

    uint32_t cur_frame = perf_cur_frame();
    return ((((uint32_t)(actor_va >> 4) ^ cur_frame) & 1u) != 0u);
}

ACNH_HOT bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    uint32_t cadence = perf_actor_phase_cadence(mem, actor_va, phase);
    if (cadence <= 1u) return false;
    uint32_t a32 = (uint32_t)actor_va;

    // 5. Per-core epoch-validated 8-frame first-seen warmup (2-way x 1024 per core)
    //    (Bypassed during opaque 2D overlay: mState==1 / flags / shields already guard new actors,
    //     and Phase 0/1 stay 100% 30 Hz!)
    uint32_t cur_frame = perf_cur_frame();
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) == 0u) {
        uint32_t ep  = perf_combined_scene_epoch();
        uint32_t cid = perf_core_idx();
        ActorAgeEntry *age_e = perf_age_lookup_2way(s_st.actor_age[cid], a32, cur_frame, 8u, ep);
        if (!age_e) {
            return false;
        }
        if (phase == 3u) {
            uint32_t drift_ep = __atomic_load_n(&s_st.cam_drift_epoch, __ATOMIC_RELAXED);
            if (age_e->p3_drift_epoch != drift_ep) {
                age_e->p3_drift_epoch = drift_ep;
                return false; // Instant 30 Hz refresh on first frame of a new camera anchor epoch!
            }
        }
    }

    // 6. Checkerboard Cadence Spread (15 Hz = 2, 10 Hz = 3, 7.5 Hz = 4, 6 Hz = 5, 5 Hz = 6, 3.75 Hz = 8, 2 Hz = 15)
    bool should_skip;
    if (cadence == 15u) {
        should_skip = (((a32 >> 6) + cur_frame) % 15u) != 0u;
    } else if (cadence == 8u) {
        should_skip = ((((a32 >> 6) + cur_frame) & 7u) != 0u);
    } else if (cadence == 6u) {
        should_skip = (((a32 >> 6) + cur_frame) % 6u) != 0u;
    } else if (cadence == 4u) {
        should_skip = ((((a32 >> 6) + cur_frame) & 3u) != 0u);
    } else if (cadence == 5u) {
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
ACNH_HOT bool acnh_perf_should_skip_component(const Cpu *c, uint64_t comp_va, uint64_t target_pc, uint32_t phase) {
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
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u && phase == 0u) {
        return false; // Wave W4.8 Opt 4: NEVER affect Phase 0 during opaque 2D overlay!
    }
    if (!s_cfg.enabled || !s_cfg.gate_comp_vtable ||
        !perf_phase3_dense_active() ||
        c == NULL || c->mem == NULL || !perf_va_ok(comp_va, 0x50ull)) {
        return false;
    }

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) {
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
    if (pid >= 158u || (k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) != 0u ||
        perf_is_active_fg_tree_actor(mem, actor)) {
        return false;
    }

    // The containing actor phase already owns the temporal cadence when enabled.
    // When enable_actor_phase_stagger == false, perf_actor_phase_cadence() returns 1u so
    // strictly non-visual component gating remains 100% active on dense Island!
    if (perf_actor_phase_cadence(mem, actor, phase) > 1u) return false;

    uint32_t gov = perf_prop_gov_level();
    uint32_t cadence = 1u;
    if (kind == 4u) {
        // LocalWind P0/P2 -> 10 Hz (cadence 3); Wave C gov>=2 tightens strictly off-cam > 45u (5 Hz / 3.75 Hz)
        cadence = 3u;
        if (gov >= 2u) {
            uint64_t xf = le_ld64(mem + a32 + 0x68u);
            if (xf != 0ull && perf_va_ok(xf, 0x2d0ull)) {
                uint32_t xf32 = (uint32_t)xf;
                float ax = le_ldf32(mem + xf32 + 0x278u);
                float ay = le_ldf32(mem + xf32 + 0x27cu);
                float az = le_ldf32(mem + xf32 + 0x280u);
                float dx = ax - cam.at_x;
                float dy = ay - cam.at_y;
                float dz = az - cam.at_z;
                float dist_at_sq = dx * dx + dy * dy + dz * dz;
                float vx = cam.r0[0] * ax + cam.r0[1] * ay + cam.r0[2] * az + cam.r0[3];
                float nz = -(cam.r2[0] * ax + cam.r2[1] * ay + cam.r2[2] * az + cam.r2[3]);
                if (isfinite(dist_at_sq) && isfinite(vx) && isfinite(nz) &&
                    dist_at_sq > 2025.0f && (nz < -12.0f || fabsf(vx) > 0.85f * nz + 16.0f)) {
                    cadence = (gov >= 3u) ? 8u : 6u;
                }
            }
        }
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
            // XLinkComponent::calcPhase2: stationary -> 6 Hz (cadence 5) regardless of distance;
            // Wave C gov>=2 tightens strictly off-cam > 45u to 3.75 Hz (gov 2) / 3 Hz (gov 3)
            if (!stationary) return false;
            cadence = 5u;
            if (gov >= 2u) {
                float ax = le_ldf32(mem + xf32 + 0x278u);
                float ay = le_ldf32(mem + xf32 + 0x27cu);
                float az = le_ldf32(mem + xf32 + 0x280u);
                float dx = ax - cam.at_x;
                float dy = ay - cam.at_y;
                float dz = az - cam.at_z;
                float dist_at_sq = dx * dx + dy * dy + dz * dz;
                float vx = cam.r0[0] * ax + cam.r0[1] * ay + cam.r0[2] * az + cam.r0[3];
                float nz = -(cam.r2[0] * ax + cam.r2[1] * ay + cam.r2[2] * az + cam.r2[3]);
                if (isfinite(dist_at_sq) && isfinite(vx) && isfinite(nz) &&
                    dist_at_sq > 2025.0f && (nz < -12.0f || fabsf(vx) > 0.85f * nz + 16.0f)) {
                    cadence = (gov >= 3u) ? 10u : 8u;
                }
            }
        } else {
            // kind == 2u: XLinkComponent::calcPhase3:
            // behind-camera (nz < -12.0f) OR side-frustum (|vx| > 0.85*nz + 16.0f) -> 6 Hz
            // (Wave C gov>=2 tightens strictly off-cam > 45u to 3.75 Hz / 3 Hz);
            // distant (dist_at >= 28.0f -> 784.0f) -> 15 Hz; foreground (< 28.0f) -> 30 Hz!
            float ax = le_ldf32(mem + xf32 + 0x278u);
            float ay = le_ldf32(mem + xf32 + 0x27cu);
            float az = le_ldf32(mem + xf32 + 0x280u);
            float dx = ax - cam.at_x;
            float dy = ay - cam.at_y;
            float dz = az - cam.at_z;
            float dist_at_sq = dx * dx + dy * dy + dz * dz;
            float vx = cam.r0[0] * ax +
                       cam.r0[1] * ay +
                       cam.r0[2] * az +
                       cam.r0[3];
            float nz = -(cam.r2[0] * ax +
                         cam.r2[1] * ay +
                         cam.r2[2] * az +
                         cam.r2[3]);
            if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
                return false;
            }
            if (nz < -12.0f || fabsf(vx) > 0.85f * nz + 16.0f) {
                if (gov >= 2u && dist_at_sq > 2025.0f) {
                    cadence = (gov >= 3u) ? 10u : 8u;
                } else {
                    cadence = 5u;
                }
            } else if (dist_at_sq >= 784.0f ||
                       (!perf_is_bug_or_fish_pid(pid) &&
                        acnh_perf_b1_midrange_decim_enabled() &&
                        ((!perf_in_event_cutscene(mem) && dist_at_sq > 144.0f) ||
                         (perf_outdoor_dialogue_ev_active_mem(mem) && dist_at_sq > 1225.0f)))) {
                cadence = 2u;
            } else {
                return false;
            }
        }
    }

    // Per-core epoch-validated 8-frame 2-way actor_age warmup
    uint32_t cur_frame = perf_cur_frame();
    uint32_t ep        = perf_combined_scene_epoch();
    uint32_t cid       = perf_core_idx();
    if (!perf_age_ready_2way(s_st.actor_age[cid], a32, cur_frame, 8u, ep)) {
        return false;
    }

    bool should_skip;
    if (cadence == 2u) {
        should_skip = ((((comp32 >> 6) + cur_frame) & 1u) != 0u);
    } else if (cadence == 8u) {
        should_skip = ((((comp32 >> 6) + cur_frame) & 7u) != 0u);
    } else {
        should_skip = (((comp32 >> 6) + cur_frame) % cadence) != 0u;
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
                                   uint32_t va, uint32_t cur_frame, uint32_t min_age, uint32_t epoch) {
    uint32_t set = perf_mc_set_hash(va);
    ActorAgeEntry *ways = tbl[set];
    ActorAgeEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].epoch == epoch && ways[w].va == va) {
            ways[w].last_frame = cur_frame;
            uint32_t age = cur_frame - ways[w].first_frame;
            return (age >= min_age && age <= 0x80000000u);
        }
        if (ways[w].epoch != epoch || ways[w].va == 0u) {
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
    evict->va          = va;
    evict->epoch       = epoch;
    return false;
}

static inline bool perf_mc_pos_match_or_update(uint32_t cid, uint32_t mc32, uint32_t cur_frame,
                                               uint32_t epoch,
                                               uint32_t pxb, uint32_t pyb, uint32_t pzb,
                                               McCullPosEntry **out_ent) {
    uint32_t set = perf_mc_set_hash(mc32);
    McCullPosEntry *ways = s_st.mc_pos_cache[cid][set];
    McCullPosEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].epoch == epoch && ways[w].mc_va == mc32) {
            ways[w].last_frame = cur_frame;
            if (ways[w].px_bits == pxb && ways[w].py_bits == pyb && ways[w].pz_bits == pzb) {
                if (out_ent) *out_ent = &ways[w];
                return true;
            }
            ways[w].px_bits             = pxb;
            ways[w].py_bits             = pyb;
            ways[w].pz_bits             = pzb;
            ways[w].proved_drift_epoch  = 0u;
            ways[w].proved_frame_margin = 0u;
            if (out_ent) *out_ent = &ways[w];
            return false;
        }
        if (ways[w].epoch != epoch || ways[w].mc_va == 0u) {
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
    evict->mc_va               = mc32;
    evict->last_frame          = cur_frame;
    evict->epoch               = epoch;
    evict->px_bits             = pxb;
    evict->py_bits             = pyb;
    evict->pz_bits             = pzb;
    evict->proved_drift_epoch  = 0u;
    evict->proved_frame_margin = 0u;
    if (out_ent) *out_ent = evict;
    return false;
}

static inline bool perf_mcull_shadow_entry_clearance(const uint8_t *mem, uint64_t entry,
                                                     float cx, float cy, float sz, float r,
                                                     float *out_clr) {
    if (!perf_va_ok(entry, 0x380ull)) return false;
    uint64_t shd_frust = le_ld64(mem + (uint32_t)entry + 0x378u);
    if (!perf_va_ok(shd_frust, 0x440ull)) return false;
    int32_t n_planes = (int32_t)le_ld32(mem + (uint32_t)shd_frust + 0x438u);
    if (n_planes < 1 || n_planes > 24) return false;
    if (!perf_va_ok(shd_frust, 0x43cull + (uint64_t)n_planes * 16ull)) return false;
    uint32_t sp32 = (uint32_t)shd_frust + 0x43cu;
    float max_clr = -1e30f;
    for (int32_t p = 0; p < n_planes; p++) {
        uint32_t po = sp32 + ((uint32_t)p << 4);
        float snx = le_ldf32(mem + po + 0x0u);
        float sny = le_ldf32(mem + po + 0x4u);
        float snz = le_ldf32(mem + po + 0x8u);
        float sd  = le_ldf32(mem + po + 0xcu);
        float d   = cx * snx + cy * sny + sz * snz - sd;
        if (!isfinite(d)) return false;
        float clr = d - r; // Exact 0x01045190: d > r + margin => clr > margin
        if (clr > max_clr) max_clr = clr;
    }
    if (!isfinite(max_clr)) return false;
    *out_clr = max_clr;
    return true;
}

static bool perf_mcull_sphere_outside_main_frustum_ex(const uint8_t *mem, uint32_t model32,
                                                      float min_margin, float *out_main_clr,
                                                      uint64_t *out_mgr_sub,
                                                      float *out_cx, float *out_cy,
                                                      float *out_cz, float *out_sz, float *out_r,
                                                      float *out_vx, float *out_vy, float *out_vz) {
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
    float clr_near = near_z - nz - r;
    float clr_far  = nz - far_z - r;
    float main_clr = (clr_near > clr_far) ? clr_near : clr_far;
    for (uint32_t k = 0u; k < 4u; k++) {
        float pnx = le_ldf32(mem + f32 + 0x104u + k * 12u);
        float pny = le_ldf32(mem + f32 + 0x108u + k * 12u);
        float pnz = le_ldf32(mem + f32 + 0x10cu + k * 12u);
        float pd  = le_ldf32(mem + f32 + 0x134u + (k << 2));
        float d   = vx * pnx + vy * pny + vz * pnz - pd;
        if (!isfinite(d)) return false;
        float sc = d - r;
        if (sc > main_clr) main_clr = sc;
    }

    // 4b. Wave W2 Rank #2: Exact conservative WorldCurve Horizon Plane (0x0173ca00)
    //     h78 = [mgr+0x78]: blend=[+0x3c], z_gate=[+0x58], plane=(nx,ny,nz,dist) at [+0x60..+0x6f].
    //     When blend > 0.0f && mz + r < z_gate && |n|^2 near 1 && d < 0.0f:
    //       h_clr = min(z_gate - mz, -d) - r; upgrade best_clr = max(main_clr, h_clr)!
    if (s_cfg.mcull_horizon_cull && warp != 0ull && perf_va_ok(warp, 0x70ull)) {
        uint32_t h32    = (uint32_t)warp;
        float    hblend = le_ldf32(mem + h32 + 0x3cu);
        float    z_gate = le_ldf32(mem + h32 + 0x58u);
        if (isfinite(hblend) && hblend > 0.0f && isfinite(z_gate) && (mz + r) < z_gate) {
            float hnx = le_ldf32(mem + h32 + 0x60u);
            float hny = le_ldf32(mem + h32 + 0x64u);
            float hnz = le_ldf32(mem + h32 + 0x68u);
            float hdi = le_ldf32(mem + h32 + 0x6cu);
            if (isfinite(hnx) && isfinite(hny) && isfinite(hnz) && isfinite(hdi)) {
                float n2 = ((hnx * hnx) + (hny * hny)) + (hnz * hnz);
                if (isfinite(n2) && n2 >= 0.90f && n2 <= 1.10f) {
                    float d = (((hnx * mx) + (hny * my)) + (hnz * mz)) - hdi;
                    if (isfinite(d) && d < 0.0f) {
                        float zg_dist = z_gate - mz;
                        float neg_d   = -d;
                        float h_clr   = ((zg_dist < neg_d) ? zg_dist : neg_d) - r;
                        if (isfinite(h_clr) && h_clr > main_clr) {
                            main_clr = h_clr;
                        }
                    }
                }
            }
        }
    }

    if (!isfinite(main_clr) || main_clr < min_margin) return false;

    if (out_main_clr) *out_main_clr = main_clr;
    if (out_mgr_sub)  *out_mgr_sub  = mgr_sub;
    if (out_cx)       *out_cx       = cx;
    if (out_cy)       *out_cy       = cy;
    if (out_cz)       *out_cz       = cz;
    if (out_sz)       *out_sz       = sz;
    if (out_r)        *out_r        = r;
    if (out_vx)       *out_vx       = vx;
    if (out_vy)       *out_vy       = vy;
    if (out_vz)       *out_vz       = vz;
    return true;
}

// Wave W.6 Rank #1: Conservative clearance past the already-active gov3 off-screen shadow-cull
// boundary (mirroring acnh_perf_should_cull_offscreen_shadow 1:1 in view space) so Path-B O(1)
// cache skips off-screen models whose shadow is proven culled (strictly tagged 0xc0000000u!).
static bool perf_offscreen_shadow_clearance(const uint8_t *mem, uint32_t f32,
                                            float vx, float vy, float vz, float r,
                                            const PerfLiveCamSnap *cam, float *out_off_clr) {
    if (!(r > 0.01f) || r > 24.0f || !perf_va_ok((uint64_t)f32, 0x144ull)) {
        return false;
    }
    float nz = -vz;
    if (!isfinite(vx) || !isfinite(vy) || !isfinite(nz)) {
        return false;
    }

    float r00 = le_ldf32(mem + f32 + 0x00u);
    float r01 = le_ldf32(mem + f32 + 0x04u);
    float r02 = le_ldf32(mem + f32 + 0x08u);
    float r10 = le_ldf32(mem + f32 + 0x10u);
    float r11 = le_ldf32(mem + f32 + 0x14u);
    float r12 = le_ldf32(mem + f32 + 0x18u);
    float r20 = le_ldf32(mem + f32 + 0x20u);
    float r21 = le_ldf32(mem + f32 + 0x24u);
    float r22 = le_ldf32(mem + f32 + 0x28u);

    float l_vx = 0.0f, l_vy = 0.0f, l_vz = 0.0f;
    float sun_lx = 0.0f, sun_ly = 0.0f, sun_lz = 0.0f;
    bool has_sun = perf_read_sun_dir(&sun_lx, &sun_ly, &sun_lz);
    if (has_sun) {
        l_vx = ((sun_lx * r00) + (sun_ly * r01)) + (sun_lz * r02);
        l_vy = ((sun_lx * r10) + (sun_ly * r11)) + (sun_lz * r12);
        l_vz = ((sun_lx * r20) + (sun_ly * r21)) + (sun_lz * r22);
        if (!isfinite(l_vx) || !isfinite(l_vy) || !isfinite(l_vz)) {
            has_sun = false;
        }
    }

    // Exact gov3 margins from acnh_perf_should_cull_offscreen_shadow (caller guarantees gov3!)
    const float back_base    = 8.0f;
    const float horizon_base = (r <= 9.0f) ? 18.0f : ((r <= 12.0f) ? 24.0f : 38.0f);
    const float side_base    = (r <= 12.0f) ? 6.5f : 9.0f;
    const float tight_margin = r + 2.0f;
    const float back_margin  = (has_sun && l_vz >= 0.20f) ? tight_margin : (back_base + 1.1f * r);

    float c_back = (-back_margin) - nz;
    float c_hor  = nz - (horizon_base + r);
    float best   = (c_back > c_hor) ? c_back : c_hor;

    const float full_side_margin = side_base + 1.1f * r;
    for (uint32_t k = 0u; k < 4u; k++) {
        float nx  = le_ldf32(mem + f32 + 0x104u + k * 12u);
        float ny  = le_ldf32(mem + f32 + 0x108u + k * 12u);
        float nzp = le_ldf32(mem + f32 + 0x10cu + k * 12u);
        if (nx == 0.0f && ny == 0.0f && nzp == 0.0f) continue;
        float d = (((vx * nx) + (vy * ny)) + (vz * nzp)) -
                  le_ldf32(mem + f32 + 0x134u + (k << 2));
        float side_margin = full_side_margin;
        if (has_sun) {
            float dot_out = ((nx * l_vx) + (ny * l_vy)) + (nzp * l_vz);
            if (isfinite(dot_out) && dot_out >= 0.20f) {
                side_margin = tight_margin;
            }
        }
        float c_s = d - side_margin;
        if (isfinite(c_s) && c_s > best) {
            best = c_s;
        }
    }

    // Match want_q12 radial cam.at cutoff (prop_dense && prop_gov >= 2 && r < 9.0f under gov3)
    if (r < 9.0f && cam != NULL && isfinite(cam->cam_dist) &&
        __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) &&
        perf_prop_gov_level() >= 2u) {
        float dz = nz - cam->cam_dist;
        float dist_at_sq = (vx * vx + vy * vy) + (dz * dz);
        float q12_cut = (r < 5.0f) ? 22.0f : 36.0f;
        if (isfinite(dist_at_sq) && dist_at_sq > (q12_cut * q12_cut)) {
            float c_q12 = perf_sqrtf(dist_at_sq) - q12_cut;
            if (isfinite(c_q12) && c_q12 > best) {
                best = c_q12;
            }
        }
    }

    if (!isfinite(best)) {
        return false;
    }
    *out_off_clr = best;
    return true;
}

static bool perf_mcull_sphere_outside_both_frustums(const uint8_t *mem, uint32_t model32,
                                                    float min_margin, float *out_clr,
                                                    const PerfLiveCamSnap *cam, bool shd_off,
                                                    bool ev_closeup, bool offshd_ok,
                                                    uint32_t *out_proof_tag) {
    float main_clr = 0.0f, cx = 0.0f, cy = 0.0f, cz = 0.0f, sz = 0.0f, r = 0.0f;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    uint64_t mgr_sub = 0ull;
    if (out_proof_tag != NULL) {
        *out_proof_tag = 0u;
    }
    if (!perf_mcull_sphere_outside_main_frustum_ex(mem, model32, min_margin, &main_clr,
                                                   &mgr_sub, &cx, &cy, &cz, &sz, &r,
                                                   &vx, &vy, &vz)) {
        return false;
    }

    // Wave R2 C2: When Clean DepthShadow OFF is active (0 shadow draws, 1.0f white clear),
    // bypass the sun shadow frustum test completely (strictly tagged 0x80000000u)!
    if (shd_off) {
        if (out_clr != NULL) {
            *out_clr = main_clr;
        }
        if (out_proof_tag != NULL) {
            *out_proof_tag = 0x80000000u;
        }
        return true;
    }

    // Wave W2 + W.2: During close-up outdoor dialogue, off-screen models with r <= 16.0f and
    // dist_at > 48.0u (dist_at_sq > 2304.0f) bypass the sun shadow frustum test (strictly tagged
    // 0x40000000u and clearance-clamped by sqrtf(dist_at_sq) - 48.0f so moving toward 48u never leaks!).
    if (ev_closeup && r <= 16.0f && cam != NULL) {
        float dx = cx - cam->at_x;
        float dy = cy - cam->at_y;
        float dz = cz - cam->at_z;
        float dist_at_sq = ((dx * dx) + (dy * dy)) + (dz * dz);
        if (isfinite(dist_at_sq) && dist_at_sq > 2304.0f) {
            float ev_clr = perf_sqrtf(dist_at_sq) - 48.0f;
            if (ev_clr < 0.0f) ev_clr = 0.0f;
            if (ev_clr > main_clr) ev_clr = main_clr;
            if (out_clr != NULL) {
                *out_clr = ev_clr;
            }
            if (out_proof_tag != NULL) {
                *out_proof_tag = 0x40000000u;
            }
            return true;
        }
    }

    // 5. Live Shadow Frustum (0x01794f30 + 0x01795740 + 0x01045120..0x01045198)
    uint64_t shd_holder = le_ld64(mem + (uint32_t)mgr_sub + 0xe88u);
    if (!perf_va_ok(shd_holder, 0x1a80ull)) return false;
    uint32_t shd_cnt = le_ld32(mem + (uint32_t)shd_holder + 0x1a70u);
    uint64_t shd_arr = le_ld64(mem + (uint32_t)shd_holder + 0x1a78u);
    if (shd_cnt == 0u || shd_cnt > 16u || !perf_va_ok(shd_arr, (uint64_t)shd_cnt * 0x1010ull)) {
        return false;
    }
    // Always verify entry 0 (fallback when layer0 is not Layer3D or vidx == 0).
    bool  shd_outside = true;
    float shd_clr     = 0.0f;
    if (!perf_mcull_shadow_entry_clearance(mem, shd_arr, cx, cy, sz, r, &shd_clr) ||
        shd_clr < min_margin) {
        shd_outside = false;
    }
    // If multiple shadow views exist, also verify the active Layer3D view index ([layer0+0xd48]).
    if (shd_outside && shd_cnt > 1u) {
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
            float shd_clr_v = 0.0f;
            if (!perf_mcull_shadow_entry_clearance(mem, entry, cx, cy, sz, r, &shd_clr_v) ||
                shd_clr_v < min_margin) {
                shd_outside = false;
            } else if (shd_clr_v < shd_clr) {
                shd_clr = shd_clr_v;
            }
        }
    }
    if (shd_outside) {
        if (out_clr != NULL) {
            *out_clr = (main_clr < shd_clr) ? main_clr : shd_clr;
        }
        return true; // Universal proof tag 0x00000000u
    }

    // Wave W.6 Rank #1 + W7F-5: Sphere is inside sun shadow frustum, but off-screen shadow culling is
    // active (offshd_ok: !has_mbl && !shd_off && !in_ev && wao_skip && dense_heavy && gov>=3 && !Player/NPC/Parts).
    // Prove clearance past the exact off-screen shadow-cull boundary -> tag 0xc0000000u!
    if (offshd_ok) {
        float off_clr = 0.0f;
        uint32_t f32  = (uint32_t)(mgr_sub + 0x138ull);
        if (perf_offscreen_shadow_clearance(mem, f32, vx, vy, vz, r, cam, &off_clr) &&
            off_clr >= min_margin) {
            if (out_clr != NULL) {
                *out_clr = (main_clr < off_clr) ? main_clr : off_clr;
            }
            if (out_proof_tag != NULL) {
                *out_proof_tag = 0xc0000000u;
            }
            return true;
        }
    }
    return false;
}

ACNH_HOT void acnh_perf_gate_model_cull(Cpu *c) {
    perf_ensure_init();
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_01044e20;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_MODEL_COMP_CALC_CULL);
#endif
    if (!orig) return;

    uint64_t mc = c->x[0];
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        if (s_cfg.enabled && s_cfg.gate_model_cull &&
            c->mem != NULL && mc != 0ull && perf_va_ok(mc, 0x8b4ull) &&
            le_ld32(c->mem + (uint32_t)mc + 0x8b0u) == 0u) {
            c->x[0] = 0ull;
            s_stats.model_cull_skips++;
            return;
        }
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }
    PerfLiveCamSnap cam;
    bool dense_heavy  = perf_dense_island_heavy();
    float max_cam_mv  = dense_heavy ? 2.2f : 1.5f;
    if (!s_cfg.enabled || !s_cfg.gate_model_cull ||
        s_st.warmup_remaining > 0u ||
        !(s_st.last_frame_draws >= 250u || perf_interior_pressure(0.50f) ||
          acnh_perf_indoor_pressure_active()) ||
        !perf_read_live_camera(&cam) || cam.cut_cooldown > 0u ||
        cam.move_dist >= max_cam_mv ||
        c->mem == NULL || !perf_va_ok(mc, 0x940ull)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    const uint8_t *mem = c->mem;
    uint32_t mc32      = (uint32_t)mc;
    uint32_t mc_flags  = le_ld32(mem + mc32 + 0x8f8u);
    uint64_t mc_mdl64  = le_ld64(mem + mc32 + 0x8a8u);
    bool     has_mbl   = (mc_mdl64 != 0ull && (mc_mdl64 >> 32) == 0ull) &&
                         acnh_perf_model_has_bind_light((uint32_t)mc_mdl64);

    bool is_vis_fast = ((mc_flags & 0x202u) == 0x202u) && perf_phase3_dense_active();
    // W29 ARM64 proof (0x01044f60..0x010452fc): bit 3 (0x0008) only adds a read-only pre-frustum
    // clip-plane cull BEFORE WorldCurve + Main Frustum (0x01047660) + Shadow Frustum (0x01045144).
    // When Path B proves the sphere is outside BOTH frustums, 0x01044e20 is guaranteed to return 0
    // with main_vis=0 and shadow_vis=0 regardless of bit 3!
    bool is_cul_fast = ((mc_flags & 0x602u) == 0u);
    // Wave Q14.2 Cut #4 Path C + Wave W2 Rank #1 Path-C -> Path-B Promotion:
    // Stationary shadow-only visible (shadow_vis==1, main_vis==0). When DepthShadow clean-off AND
    // WorldAO skipped are BOTH active, disable Path C so one orig(c) call lets hle_game_01044e20
    // clear stale 0x400u and promote the model straight into Path B O(1) drift-epoch cache!
    // Wave W.4 Tent Light Fix 2B: shield active ModelBindLight owners (!has_mbl).
    bool promote_shd_to_b = !has_mbl &&
                            s_cfg.mcull_path_c_promote &&
                            acnh_perf_depth_shadow_clean_off_active() &&
                            acnh_perf_is_worldao_skipped();
    bool is_shd_fast = !promote_shd_to_b &&
                       ((mc_flags & 0x600u) == 0x400u) && (cam.move_dist < 1.5f);
    if (!is_vis_fast && !is_cul_fast && !is_shd_fast) {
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
    uint8_t xf_dirty = le_ld8(mem + xf32 + 0x2c8u);
    if (le_ldf32(mem + xf32 + 0x290u) != 0.0f ||
        (xf_dirty != 0u && !(dense_heavy && is_vis_fast))) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Per-core epoch-validated 4-way x 1024 LRU 8-frame warmup table
    uint32_t cur_frame = perf_cur_frame();
    uint32_t sc_ep     = perf_combined_scene_epoch();
    uint32_t cid       = perf_core_idx();
    if (!perf_mc_age_ready_4way(s_st.mc_age[cid], mc32, cur_frame, 8u, sc_ep)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    bool high_pressure = (s_st.last_frame_draws >= 600u && s_st.pressure >= 0.50f);
    bool static_cam    = (cam.move_dist < 0.05f);

    if (is_vis_fast) {
        float ax = le_ldf32(mem + xf32 + 0x278u);
        float ay = le_ldf32(mem + xf32 + 0x27cu);
        float az = le_ldf32(mem + xf32 + 0x280u);
        float nz = -(cam.r2[0] * ax +
                     cam.r2[1] * ay +
                     cam.r2[2] * az +
                     cam.r2[3]);
        if (!isfinite(nz) || nz <= 0.0f) {
            s_stats.model_cull_runs++;
            orig(c);
            return;
        }

        float dx = ax - cam.at_x;
        float dy = ay - cam.at_y;
        float dz = az - cam.at_z;
        float dist_at_sq = dx * dx + dy * dy + dz * dz;
        if (xf_dirty != 0u) {
            // Wave 71: Under high Island pressure (dense_heavy), enable safe static cache on
            // already-visible stationary non-talking NPC props / distant props (vel==0, bit-exact
            // unchanged position, dist > 14u so Player & talking NPC stay 100% 30 Hz!).
            // Returns x0=1 (keeps visible) -> 0 pop-in, 0 shadow flicker!
            uint32_t pxb    = le_ld32(mem + xf32 + 0x278u);
            uint32_t pyb    = le_ld32(mem + xf32 + 0x27cu);
            uint32_t pzb    = le_ld32(mem + xf32 + 0x280u);
            uint32_t cut_ep = perf_combined_cut_epoch();
            if (!isfinite(dist_at_sq) || dist_at_sq <= 196.0f ||
                !perf_mc_pos_match_or_update(cid, mc32, cur_frame, cut_ep, pxb, pyb, pzb, NULL)) {
                s_stats.model_cull_runs++;
                orig(c);
                return;
            }
        }

        // P2 + Wave 71 + Wave E gov>=2 Upgrade:
        //   High Island pressure (dense_island_latched && pres>=0.80):
        //     Static camera (< 0.05u/f): 3.75 Hz (1/8) for >14u under gov>=2, else 5 Hz (1/6)
        //     Walking distant props (> 14u): 3.75 Hz (gov>=3) / 5 Hz (gov==2) / 6 Hz (gov<2)
        //     Close props (<= 14u): 10 Hz (skip 2/3; xf_dirty==1 stays 100% 30 Hz!)
        //   Sustained Island pressure (draws>=600 && pres>=0.50):
        //     Static camera (< 0.05u/f): 6 Hz (skip 4/5); smooth walking (< 1.5u/f): 10 Hz (skip 2/3)
        //   Moderate load: 10 Hz static / 15 Hz walking.
        uint32_t phase = (mc32 >> 6) + cur_frame;
        uint32_t gov   = perf_cpu_gov_level();
        bool far_prop  = isfinite(dist_at_sq) && dist_at_sq > 196.0f;
        bool should_skip;
        if (dense_heavy) {
            if (static_cam) {
                uint32_t scad = (gov >= 2u && far_prop) ? 8u : 6u;
                should_skip = ((phase % scad) != 0u);
            } else if (far_prop) {
                uint32_t wcad = (gov >= 3u) ? 8u : ((gov >= 2u) ? 6u : 5u);
                should_skip = ((phase % wcad) != 0u);
            } else {
                should_skip = ((phase % 3u) != 0u);
            }
        } else if (high_pressure) {
            should_skip = static_cam ? ((phase % 5u) != 0u) : ((phase % 3u) != 0u);
        } else {
            should_skip = static_cam ? ((phase % 3u) != 0u) : ((phase & 1u) != 0u);
        }
        if (should_skip) {
            c->x[0] = 1ull;
            s_stats.model_cull_skips++;
            return;
        }

        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Path B & Path C share exact 1-ULP stationary position + cam_cut_epoch cache invalidation!
    uint32_t pxb    = le_ld32(mem + xf32 + 0x278u);
    uint32_t pyb    = le_ld32(mem + xf32 + 0x27cu);
    uint32_t pzb    = le_ld32(mem + xf32 + 0x280u);
    uint32_t cut_ep = perf_combined_cut_epoch();
    McCullPosEntry *pos_ent = NULL;
    if (!perf_mc_pos_match_or_update(cid, mc32, cur_frame, cut_ep, pxb, pyb, pzb, &pos_ent)) {
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    if (is_shd_fast) {
        // Wave Q14.2 Cut #4 Path C + E10: Stationary shadow-only visible (shadow_vis==1, main_vis==0).
        // Moving cam (< 1.5f): cadence 3 (10 Hz). Static cam (< 0.05f) w/ active exact rem_q8 frustum
        // clearance proof: cadence 6 (5 Hz), proving sphere remains strictly outside Main Frustum
        // (bit 15 = 0x8000u tags Path-C proof in proved_frame_margin so it can NEVER alias Path-B
        // dual-frustum proof!) and returning x0 = 1 (shadow casting stays 100% live!).
        uint32_t phase   = (mc32 >> 6) + cur_frame;
        bool     c_skip3 = ((phase % 3u) != 0u);
        bool     c_skip6 = static_cam && ((phase % 6u) != 0u);
        if (c_skip3 || c_skip6) {
            uint32_t cost_q8 = static_cam ? (uint32_t)(cam.move_dist * 512.0f)
                                          : (uint32_t)((cam.move_dist * 2.0f + 0.5f) * 256.0f);
            if (pos_ent != NULL && (pos_ent->proved_frame_margin & 0x8000u) != 0u) {
                uint32_t fm     = pos_ent->proved_frame_margin;
                uint32_t prev_f = (fm >> 16) & 0xffffu;
                uint32_t rem_q8 = fm & 0x7fffu;
                if (prev_f == ((cur_frame - 1u) & 0xffffu) && rem_q8 > cost_q8 + 256u) {
                    uint32_t next_q8 = rem_q8 - cost_q8;
                    pos_ent->proved_frame_margin = ((cur_frame & 0xffffu) << 16) | 0x8000u | next_q8;
                    c->x[0] = 1ull;
                    s_stats.model_cull_skips++;
                    return;
                }
            }
            if (c_skip3) {
                uint64_t model = le_ld64(mem + mc32 + 0x8a8u);
                if (model != 0ull && perf_va_ok(model, 0x2a0ull)) {
                    float min_margin = static_cam ? 1.0f : (cam.move_dist * 2.0f + 1.5f);
                    float main_clr   = 0.0f;
                    if (perf_mcull_sphere_outside_main_frustum_ex(mem, (uint32_t)model, min_margin,
                                                                  &main_clr, NULL, NULL, NULL, NULL, NULL, NULL,
                                                                  NULL, NULL, NULL)) {
                        if (pos_ent != NULL) {
                            float capped_clr = (main_clr > 127.0f) ? 127.0f : main_clr;
                            uint32_t clr_q8  = (uint32_t)(capped_clr * 256.0f) & 0x7fffu;
                            pos_ent->proved_drift_epoch  = 0u;
                            pos_ent->proved_frame_margin = ((cur_frame & 0xffffu) << 16) | 0x8000u | clr_q8;
                        }
                        c->x[0] = 1ull;
                        s_stats.model_cull_skips++;
                        return;
                    }
                }
            }
        }
        if (pos_ent != NULL) {
            pos_ent->proved_drift_epoch  = 0u;
            pos_ent->proved_frame_margin = 0u;
        }
        s_stats.model_cull_runs++;
        orig(c);
        return;
    }

    // Cadence check before frustum math:
    //   High Island pressure (dense_heavy):
    //     Static cam (< 0.05u/f): cadence 10 (3 Hz), margin 12.0u
    //     Moving cam (< 2.20u/f): cadence 6  (5 Hz), margin 24.0u (max drift 11.0u << 24.0u)
    //   Sustained Island pressure (draws>=600 && pres>=0.50):
    //     Static cam (< 0.05u/f): cadence 10 (3 Hz), margin 12.0u (max drift 0.5u << 12.0u)
    //     Moving cam (< 1.50u/f): cadence 5  (6 Hz), margin 22.0u (max drift 7.5u << 22.0u)
    //   Moderate load:
    //     Static cam (< 0.05u/f): cadence 6 (5 Hz), margin 10.0u
    //     Moving cam (< 1.50u/f): cadence 3 (10 Hz), margin 20.0u
    uint32_t phase    = (mc32 >> 6) + cur_frame;
    uint32_t gov_b    = perf_cpu_gov_level();
    bool     indoor_heavy_b = __atomic_load_n(&s_st.indoor_pressure_latched, __ATOMIC_RELAXED) &&
                              (s_st.c1_active_ema_ms > 35.0f);
    uint32_t cad      = dense_heavy ? (static_cam ? ((gov_b >= 2u) ? 12u : 10u)
                                                  : ((gov_b >= 2u) ? 8u : 6u))
                                    : ((high_pressure || indoor_heavy_b)
                                           ? (static_cam ? 10u : 5u)
                                           : (static_cam ? 6u : 3u));
    uint32_t drift_ep   = __atomic_load_n(&s_st.cam_drift_epoch, __ATOMIC_RELAXED);
    bool     shd_off    = !has_mbl && acnh_perf_depth_shadow_clean_off_active();
    bool     ev_closeup = perf_outdoor_dialogue_ev_active_mem(mem);
    bool     offshd_ok  = !has_mbl && !shd_off && !ev_closeup &&
                          s_cfg.enable_shadow_offscreen_cull &&
                          acnh_perf_is_worldao_skipped() &&
                          !perf_in_event_cutscene(mem) &&
                          perf_dense_island_heavy() &&
                          perf_cpu_gov_level() >= 3u &&
                          !perf_is_player_or_parts_actor(mem, actor) &&
                          !perf_is_npc_or_parts_actor(mem, actor);
    // Wave R2 C2 + Wave W2 + Wave W.2 + Wave W.6 Rank #1: Disjoint shadow-bypass proof tags in proved_drift_epoch[31:30]:
    //   - 0x00000000u: proved outside BOTH main & shadow frustums (valid in all modes; fm bit 14 = 0)
    //   - 0x80000000u: proved via shd_off bypass (valid ONLY while shd_off; fm bit 14 = 1)
    //   - 0x40000000u: proved via ev_closeup bypass (r<=16 && dist_at>48u, clr clamped by dist-48;
    //                  valid ONLY while ev_closeup; fm bit 14 = 1)
    //   - 0xc0000000u: proved via offscreen_shadow gov3 cull (valid ONLY while offshd_ok; fm bit 14 = 1)
    // Even when clr < margin (low 30b epoch == 0), proved_drift_epoch preserves the tag bits so
    // mode transitions NEVER leak a shadowed prop and proved_drift_epoch == 0u is NEVER
    // accepted as a shadow-bypassed proof!
    uint32_t drift_ep_lo = (drift_ep & 0x3fffffffu);
    if (drift_ep != 0u && drift_ep_lo == 0u) drift_ep_lo = 1u;
    if ((phase % cad) != 0u) {
        // Wave 71 O(1) fast-path: if already proven outside BOTH frustums (or with matching shadow-bypass
        // tag) within the current 3u camera-drift epoch, skip recompute!
        if (pos_ent != NULL && drift_ep_lo != 0u) {
            uint32_t ent_ep  = pos_ent->proved_drift_epoch;
            uint32_t ent_lo  = ent_ep & 0x3fffffffu;
            uint32_t ent_tag = ent_ep & 0xc0000000u;
            bool ep_tag_ok   = (ent_tag == 0u) ||
                               (shd_off    && ent_tag == 0x80000000u) ||
                               (ev_closeup && ent_tag == 0x40000000u) ||
                               (offshd_ok  && ent_tag == 0xc0000000u);
            if (ent_lo == drift_ep_lo && ep_tag_ok) {
                uint32_t fm = pos_ent->proved_frame_margin;
                if (fm != 0u && (fm & 0x8000u) == 0u &&
                    ((fm & 0x4000u) == 0u ||
                     (shd_off    && ent_tag == 0x80000000u) ||
                     (ev_closeup && ent_tag == 0x40000000u) ||
                     (offshd_ok  && ent_tag == 0xc0000000u))) {
                    uint32_t rem_q8  = fm & 0x3fffu;
                    uint32_t cost_q8 = (cam.move_dist < 0.05f) ? 0u : (uint32_t)((cam.move_dist * 2.0f + 0.5f) * 256.0f);
                    uint32_t next_q8 = (rem_q8 > cost_q8) ? (rem_q8 - cost_q8) : 0u;
                    uint32_t tag_shd = fm & 0x4000u;
                    pos_ent->proved_frame_margin = (next_q8 != 0u) ? (((cur_frame & 0xffffu) << 16) | tag_shd | next_q8) : 0u;
                }
                c->x[0] = 0ull;
                s_stats.model_cull_skips++;
                return;
            }
        }
        // Wave Q14 Rank 7 + Wave W.2 + Wave W.6: Previous-frame outside-both-frustums O(1) cache reuse when static
        // prop was proven outside BOTH frustums (or with matching disjoint shd_off/ev_closeup/offshd_ok tag) on
        // the previous frame AND camera moved < 2.0u (not cam_cut) with >= 4.0u remaining conservative clearance!
        uint32_t fm_tag = (pos_ent != NULL) ? (pos_ent->proved_drift_epoch & 0xc0000000u) : 0u;
        bool fm_shd_ok  = (pos_ent != NULL) &&
                          (((pos_ent->proved_frame_margin & 0x4000u) == 0u) ||
                           (shd_off    && fm_tag == 0x80000000u) ||
                           (ev_closeup && fm_tag == 0x40000000u) ||
                           (offshd_ok  && fm_tag == 0xc0000000u));
        if (pos_ent != NULL && cam.move_dist < 2.0f &&
            pos_ent->proved_frame_margin != 0u && (pos_ent->proved_frame_margin & 0x8000u) == 0u &&
            fm_shd_ok) {
            uint32_t fm      = pos_ent->proved_frame_margin;
            uint32_t prev_f  = (fm >> 16) & 0xffffu;
            uint32_t rem_q8  = fm & 0x3fffu;
            uint32_t cost_q8 = (cam.move_dist < 0.05f) ? 0u : (uint32_t)((cam.move_dist * 2.0f + 0.5f) * 256.0f);
            if (prev_f == ((cur_frame - 1u) & 0xffffu) && rem_q8 > cost_q8 + 1024u) {
                uint32_t next_q8 = rem_q8 - cost_q8;
                uint32_t tag_shd = fm & 0x4000u;
                pos_ent->proved_frame_margin = ((cur_frame & 0xffffu) << 16) | tag_shd | next_q8;
                c->x[0] = 0ull;
                s_stats.model_cull_skips++;
                return;
            }
        }
        uint64_t model = le_ld64(mem + mc32 + 0x8a8u);
        if (model != 0ull && perf_va_ok(model, 0x2a0ull)) {
            float margin = dense_heavy ? (static_cam ? 12.0f : ((gov_b >= 2u) ? 26.0f : 24.0f))
                                       : (high_pressure ? (static_cam ? 12.0f : 22.0f)
                                                        : (static_cam ? 10.0f : 20.0f));
            float min_margin = (cam.move_dist < 2.0f) ? 6.0f : margin;
            float clr = 0.0f;
            uint32_t proof_tag = 0u;
            if (perf_mcull_sphere_outside_both_frustums(mem, (uint32_t)model, min_margin, &clr,
                                                        &cam, shd_off, ev_closeup, offshd_ok, &proof_tag)) {
                if (pos_ent != NULL) {
                    uint32_t ep_lo = (clr >= margin) ? drift_ep_lo : 0u;
                    pos_ent->proved_drift_epoch = proof_tag | ep_lo;
                    float capped_clr = (clr > 63.0f) ? 63.0f : ((clr < 0.0f) ? 0.0f : clr);
                    uint32_t clr_q8  = (uint32_t)(capped_clr * 256.0f) & 0x3fffu;
                    uint32_t tag_shd = (proof_tag != 0u) ? 0x4000u : 0u;
                    pos_ent->proved_frame_margin = ((cur_frame & 0xffffu) << 16) | tag_shd | clr_q8;
                }
                c->x[0] = 0ull;
                s_stats.model_cull_skips++;
                return;
            }
        }
    }

    if (pos_ent != NULL) {
        pos_ent->proved_drift_epoch  = 0u;
        pos_ent->proved_frame_margin = 0u;
    }
    s_stats.model_cull_runs++;
    orig(c);
}

// 6B. Foliage / Field Wind Flow Solver Stagger (called by hle_game_0171abb0 in t5):
//     0x0171abb0 writes persistent per-particle flow vel/rot/uv/pos buffers (void, zero alloc).
//     Checkerboard 50/50 stagger cuts 50% of #1 hottest wind solver CPU at butter-smooth 15 Hz!
ACNH_HOT bool acnh_perf_should_stagger_foliage(uint64_t obj_va) {
    perf_ensure_init();
    if (!s_cfg.enabled || obj_va == 0ull) {
        return false;
    }
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        s_stats.foliage_skips++;
        return true;
    }
    if (!s_cfg.enable_foliage_stagger) {
        return false;
    }
    if (!perf_phase3_dense_active()) {
        return false;
    }
    if ((((uint32_t)(obj_va >> 6) ^ perf_cur_frame()) & 1u) != 0u) {
        s_stats.foliage_skips++;
        return true;
    }
    return false;
}

// 6C. Position-less skeleton stagger helper (legacy API):
//     P1 Hard Invariant: any actor/rig WITHOUT a known valid world position MUST stay 100% 30 Hz!
bool acnh_perf_should_stagger_distant_skel(uint64_t obj_va) {
    (void)obj_va;
    perf_ensure_init();
    return false;
}

ACNH_HOT void acnh_perf_skel_stagger_inhibit_push(void) {
    uint32_t cid = perf_core_idx();
    uint32_t cur = __atomic_load_n(&s_skel_stagger_inhibit[cid], __ATOMIC_RELAXED);
    __atomic_store_n(&s_skel_stagger_inhibit[cid], cur + 1u, __ATOMIC_RELAXED);
}

ACNH_HOT void acnh_perf_skel_stagger_inhibit_pop(void) {
    uint32_t cid = perf_core_idx();
    uint32_t cur = __atomic_load_n(&s_skel_stagger_inhibit[cid], __ATOMIC_RELAXED);
    if (cur > 0u) {
        __atomic_store_n(&s_skel_stagger_inhibit[cid], cur - 1u, __ATOMIC_RELAXED);
    }
}

// P1 Strictly Off-Camera Skeleton Stagger (called by hle_game_02960c30 in t3):
//   - Active under Island load (draws >= 400 && pres >= 0.35 && warmup == 0 && has_live_cam && no cam cut).
//   - 100% 30 Hz (NEVER staggered): ALL visible on-screen rigs (!off_cam) — zero body/garment desync & zero walk stutter!
//   - Moving off-cam rigs near screen edge (dist <= 20.0f) also stay 30 Hz for instant clean frustum entry.
//   - 15 Hz (cadence 2): strictly off-camera rigs (dist <= far_off).
//   - 7.5 Hz (cadence 4): far off-camera rigs (dist > far_off).
//   - 3.75 Hz (cadence 8): very far off-camera rigs (dist > 45.0f && gov >= 3).
//   - First-seen table guarantees frame 0 ALWAYS runs so world bone buffers are initialized.
ACNH_HOT bool acnh_perf_should_stagger_skel_distant_rig(uint64_t obj_va, float px, float py, float pz, bool stationary) {
    perf_ensure_init();
    if (__atomic_load_n(&s_skel_stagger_inhibit[perf_core_idx()], __ATOMIC_RELAXED) != 0u) {
        return false;
    }
    if (!s_cfg.enabled || !s_cfg.enable_skel_stagger || obj_va == 0ull) {
        return false;
    }
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        uint32_t key = (uint32_t)obj_va;
        uint32_t ep  = perf_combined_scene_epoch();
        uint32_t cid = perf_core_idx();
        if (!perf_mark_seen_u32(s_st.skel_seen_inst[cid], ACNH_SEEN_256_SLOTS - 1u, key, ep)) {
            return false;
        }
        s_stats.skel_skips++;
        return true;
    }
    if (!perf_stagger_island_active() ||
        !isfinite(px) || !isfinite(py) || !isfinite(pz) ||
        fabsf(px) >= 1e6f || fabsf(py) >= 1e6f || fabsf(pz) >= 1e6f) {
        return false;
    }
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) {
        return false;
    }
    float dx = px - cam.at_x;
    float dy = py - cam.at_y;
    float dz = pz - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    float vx = cam.r0[0] * px +
               cam.r0[1] * py +
               cam.r0[2] * pz +
               cam.r0[3];
    float nz = -(cam.r2[0] * px +
                 cam.r2[1] * py +
                 cam.r2[2] * pz +
                 cam.r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
        return false;
    }
    bool dense_heavy = perf_dense_island_heavy();
    // Wave W.6 Rank #7: Tighten off_cam lateral pad (0.85*nz+18 -> 0.68*nz+8; main_vis==1,
    // Player, PlayerParts, and UI previews are already 100% shielded via acnh_perf_model_forbids_skel_stagger!).
    bool off_cam = (nz < -10.0f) || (fabsf(vx) > 0.68f * nz + 8.0f);
    // HARD VISUAL INVARIANT: Never stagger ANY visible on-screen skeleton!
    // (Prevents body vs attached-clothing skeleton desync and character limb stutter.)
    if (!off_cam) {
        return false;
    }
    if (!stationary && dist_at_sq <= 400.0f) {
        return false;
    }
    float far_off_sq = dense_heavy ? 400.0f : 1225.0f;
    uint32_t key = (uint32_t)obj_va;
    uint32_t ep  = perf_combined_scene_epoch();
    uint32_t cid = perf_core_idx();
    if (!perf_mark_seen_u32(s_st.skel_seen_inst[cid], ACNH_SEEN_256_SLOTS - 1u, key, ep)) {
        return false;
    }
    uint32_t gov = perf_prop_gov_level();
    uint32_t mask;
    if (dist_at_sq > 2025.0f && gov >= 3u) {
        mask = 7u; // Wave C gov==3 (>46.5ms sustained): strictly off-cam > 45u -> 3.75 Hz
    } else if (dist_at_sq > far_off_sq) {
        mask = 3u; // 7.5 Hz
    } else {
        mask = 1u; // 15 Hz
    }
    if ((((key >> 6) ^ perf_cur_frame()) & mask) != 0u) {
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
#ifndef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = hle_game_02055e70;
#else
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SOUND_MGR_CALC);
#endif
    if (!orig) return;

    // Wave 21 + Wave J1-A: Sync any deferred SoundUpdate & Doubutsugo voice synth from the previous frame
    // RIGHT BEFORE enqueuing the next frame's SoundUpdate (full-frame overlap across calc + draw + GX2 swap!),
    // strictly preserving incoming argument registers c->x[0..2].
    {
        uint64_t saved_x0 = c->x[0];
        uint64_t saved_x1 = c->x[1];
        uint64_t saved_x2 = c->x[2];
#ifndef ACNH_PERF_HOOKS_STANDALONE
        game_hot_hle_t14_sync_deferred_sound(c);
#endif
        game_hot_hle_t14_sync_deferred_doubutsugo(c);
        c->x[0] = saved_x0;
        c->x[1] = saved_x1;
        c->x[2] = saved_x2;
    }

    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    bool skipped = false;
    // Wave W.6 Rank #8: Sync Core-1-local parity toggle on scene epoch change so frame 0 after
    // any scene transition ALWAYS runs full SoundUpdate, then strictly alternates RUN/SKIP (exact
    // 50% skip, stale=0, 100% ocean/ambient voices!) independent of Core 0/1 frame-counter jitter!
    uint32_t snd_ep = perf_combined_scene_epoch();
    if (s_st.sound_update_epoch != snd_ep) {
        s_st.sound_update_epoch        = snd_ep;
        s_st.sound_update_last_skipped = true;
    }
    // Wave Q16 B#10 + Wave R1 B1 + Wave W.6 Rank #8: Toggle Nintendo's built-in 1-frame SoundUpdate skip
    // flag [SoundMgr+0x1a96d8] on dense outdoor Island (gov>=3), Indoor Tent Pressure, or opaque 2D menus
    // (still guarded by [SoundMgr+0x1a96d4]==0 && [+0x215eb]==0 && !cam_cut; speech runs on DoubutsugoC2!).
    // Keeps Boot, Title, Airport, CharaMake, and light Interiors 100% 30 Hz!
    bool in_ev_snd    = (c->mem != NULL) ? perf_in_event_cutscene(c->mem) : false;
    bool allow_ev_snd = acnh_perf_indoor_pressure_active() ||
                        acnh_perf_opaque_2d_overlay_active() ||
                        (__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) &&
                         (acnh_perf_cpu_gov_level() >= 3u));
    if (acnh_perf_q16_sound_15hz_active() &&
        !s_st.sound_update_last_skipped &&
        c->mem != NULL && x0 != 0ull && x1 != 0ull &&
        (!in_ev_snd || allow_ev_snd) &&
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
    s_st.sound_update_last_skipped = skipped;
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

// Audit #4: Bucket-locked + epoch-validated snapshot copy of MsyncEntry.
// Never holds any lock across guest_call() or orig(c)!
static inline bool perf_msync_snapshot(uint32_t mc32, uint32_t cur_frame,
                                       uint32_t *out_epoch, MsyncEntry *out_snap) {
    uint32_t set = perf_msync_set_hash(mc32);
    perf_bucket_lock(set & 63u);
    uint32_t ep = perf_combined_cut_epoch();
    *out_epoch = ep;
    MsyncEntry *ways = s_st.msync_cache[set];
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].epoch == ep && ways[w].mc_va == mc32) {
            ways[w].last_frame = cur_frame;
            *out_snap = ways[w];
            perf_bucket_unlock(set & 63u);
            return true;
        }
    }
    perf_bucket_unlock(set & 63u);
    return false;
}

static inline void perf_msync_commit(uint32_t mc32, uint32_t xf32, uint32_t model32,
                                     uint32_t cur_frame, uint32_t expected_epoch,
                                     const uint8_t rot[24], const uint8_t scale_sec[12],
                                     uint32_t mtx_sig, bool preserve_first_frame) {
    uint32_t set = perf_msync_set_hash(mc32);
    perf_bucket_lock(set & 63u);
    uint32_t ep = perf_combined_cut_epoch();
    if (ep != expected_epoch) {
        perf_bucket_unlock(set & 63u);
        return;
    }
    MsyncEntry *ways = s_st.msync_cache[set];
    MsyncEntry *ent  = NULL;
    MsyncEntry *evict = &ways[0];
    uint32_t worst_idle = 0u;
    for (uint32_t w = 0u; w < 4u; w++) {
        if (ways[w].epoch == ep && ways[w].mc_va == mc32) {
            ent = &ways[w];
            break;
        }
        if (ways[w].epoch != ep || ways[w].mc_va == 0u) {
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
    if (ent == NULL) {
        ent = evict;
        ent->mc_va       = mc32;
        ent->first_frame = cur_frame;
        ent->xf_va       = xf32;
        ent->model_va    = model32;
        ent->epoch       = ep;
    } else if (!preserve_first_frame && (ent->xf_va != xf32 || ent->model_va != model32)) {
        ent->first_frame = cur_frame;
        ent->xf_va       = xf32;
        ent->model_va    = model32;
    } else {
        ent->xf_va       = xf32;
        ent->model_va    = model32;
    }
    ent->last_frame = cur_frame;
    memcpy(ent->rot,       rot,       24u);
    memcpy(ent->scale_sec, scale_sec, 12u);
    ent->mtx_sig = mtx_sig;
    perf_bucket_unlock(set & 63u);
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

// Wave M V1 + Wave W4.8 Opt 1: Lock-free 64-entry (mc_va, cur_frame) hash helpers (noinline to avoid barrier bloat!).
static __attribute__((noinline)) void perf_record_mc_skipped(uint32_t mc32, uint32_t cur_frame) {
    if (mc32 == 0u) return;
    uint32_t tag  = perf_mc_skip_tag(cur_frame);
    uint32_t slot = ((mc32 >> 6) ^ (mc32 >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    PerfMcSkipEntry *e = &s_mc_skip_hash[slot];
    uint32_t t0 = __atomic_load_n(&e->tag, __ATOMIC_RELAXED);
    uint32_t v0 = __atomic_load_n(&e->mc_va, __ATOMIC_RELAXED);
    if (t0 == tag && v0 == mc32) return;
    if (t0 == tag && v0 != mc32) {
        PerfMcSkipEntry *e1 = &s_mc_skip_hash[(slot + 1u) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        uint32_t t1 = __atomic_load_n(&e1->tag, __ATOMIC_RELAXED);
        uint32_t v1 = __atomic_load_n(&e1->mc_va, __ATOMIC_RELAXED);
        if (t1 == tag && v1 == mc32) return;
        if (t1 != tag) e = e1;
    }
    __atomic_store_n(&e->tag,   0u,   __ATOMIC_RELEASE);
    __atomic_store_n(&e->mc_va, mc32, __ATOMIC_RELEASE);
    __atomic_store_n(&e->tag,   tag,  __ATOMIC_RELEASE);
}

static __attribute__((noinline)) void perf_clear_mc_skipped(uint32_t mc32, uint32_t cur_frame) {
    if (mc32 == 0u) return;
    uint32_t tag  = perf_mc_skip_tag(cur_frame);
    uint32_t slot = ((mc32 >> 6) ^ (mc32 >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    for (uint32_t p = 0u; p < 2u; p++) {
        PerfMcSkipEntry *e = &s_mc_skip_hash[(slot + p) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        if (__atomic_load_n(&e->tag, __ATOMIC_RELAXED) == tag &&
            __atomic_load_n(&e->mc_va, __ATOMIC_RELAXED) == mc32) {
            __atomic_store_n(&e->tag, 0u, __ATOMIC_RELEASE);
        }
    }
}

ACNH_HOT int acnh_perf_was_mc_skipped_this_frame(uint32_t mc_va) {
    if (mc_va == 0u || !__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return 0;
    uint32_t tag  = perf_mc_skip_tag(perf_cur_frame());
    uint32_t slot = ((mc_va >> 6) ^ (mc_va >> 12)) & (ACNH_MC_SKIP_HASH_SIZE - 1u);
    for (uint32_t p = 0u; p < 2u; p++) {
        const PerfMcSkipEntry *e = &s_mc_skip_hash[(slot + p) & (ACNH_MC_SKIP_HASH_SIZE - 1u)];
        uint32_t t1 = __atomic_load_n(&e->tag, __ATOMIC_ACQUIRE);
        if (t1 != tag) continue;
        uint32_t v  = __atomic_load_n(&e->mc_va, __ATOMIC_ACQUIRE);
        uint32_t t2 = __atomic_load_n(&e->tag, __ATOMIC_ACQUIRE);
        if (t1 == t2 && v == mc_va) return 1;
    }
    return 0;
}

// Wave N N2: Strong cross-TU helper to record a skipped ModelComponent into s_mc_skip_hash
// so child AttachModelComp (NpcPartsTops 040dd428) skips in exact lockstep!
ACNH_HOT void acnh_perf_record_mc_skipped(uint32_t mc_va) {
    if (mc_va == 0u || !__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return;
    perf_record_mc_skipped(mc_va, perf_cur_frame());
}

// Wave M M4 + Wave N N4a: Static offscreen prop calcCull (0x010455a0) 6 Hz skip predicate.
// Stationary camera (move_dist < 0.02f): skips offscreen culled static models ((mc_flags & 0x706u) == 0x104u).
// Walking camera (0.02f <= move_dist < 0.60f): stays active for strictly off_cam && dist > 30u && (mc_flags & 0x1602u) == 0u!
ACNH_HOT bool acnh_perf_should_skip_static_offscreen_cull(const uint8_t *mem, uint32_t mc_va) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || !s_cfg.gate_model_cull || s_st.warmup_remaining > 0u) return false;
    if (!__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED)) return false;
    if (mem == NULL || mc_va == 0u || !perf_va_ok((uint64_t)mc_va, 0x900ull)) return false;

    uint32_t mc_flags = le_ld32(mem + mc_va + 0x8f8u);
    if ((mc_flags & 0x706u) != 0x104u) return false; // Must be active+frustum-culled and offscreen (vis/shadow/prev==0)
    if (le_ld32(mem + mc_va + 0x8b0u) != 0u) return false; // Main view only
    uint64_t mbl_mdl = le_ld64(mem + mc_va + 0x8a8u);
    if (mbl_mdl != 0ull && (mbl_mdl >> 32) == 0ull &&
        acnh_perf_model_has_bind_light((uint32_t)mbl_mdl)) {
        return false; // Wave W.4 Tent Light Fix 2B: active ModelBindLight owner -> never skip static offscreen cull!
    }

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) {
        return false;
    }
    if (cam.move_dist >= 0.02f) {
        if (cam.move_dist >= 0.60f || (mc_flags & 0x1602u) != 0u) {
            return false;
        }
        uint64_t model = le_ld64(mem + mc_va + 0x8a8u);
        if (model == 0ull || !perf_va_ok(model, 0x268ull)) {
            return false;
        }
        uint32_t m32 = (uint32_t)model;
        float mx = le_ldf32(mem + m32 + 0x244u);
        float my = le_ldf32(mem + m32 + 0x254u);
        float mz = le_ldf32(mem + m32 + 0x264u);
        if (!isfinite(mx) || !isfinite(my) || !isfinite(mz) ||
            fabsf(mx) >= 1e6f || fabsf(my) >= 1e6f || fabsf(mz) >= 1e6f) {
            return false;
        }
        float dx = mx - cam.at_x;
        float dy = my - cam.at_y;
        float dz = mz - cam.at_z;
        float dist_at_sq = dx * dx + dy * dy + dz * dz;
        float vx = cam.r0[0] * mx + cam.r0[1] * my + cam.r0[2] * mz + cam.r0[3];
        float nz = -(cam.r2[0] * mx + cam.r2[1] * my + cam.r2[2] * mz + cam.r2[3]);
        if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
            return false;
        }
        bool off_cam = (nz < -10.0f) || (fabsf(vx) > 0.85f * nz + 18.0f);
        if (!off_cam || dist_at_sq <= 900.0f) { // strictly off_cam && dist > 30.0f
            return false;
        }
    }
    uint32_t cur_frame = perf_cur_frame();
    return ((((mc_va >> 6) + cur_frame) % 5u) != 0u);
}

// Wave Q14 Rank 7 + Wave Q17: Culled-static 0x010455a0 skip predicate for proven-static
// vt == 0x04061de8u || vt == 0x040f4030u actors when acnh_perf_try_t1_static_mc_fast hit,
// (mc_flags & 0x600u) == 0u on previous frame, camera moved < 4.0u (not cam_cut),
// under dense outdoor gov >= 3!
//   - dist_at_sq > 625.0f (> 25.0u) && cam.move_dist < 2.0f && gov >= 3 && dense_island: 10 Hz (% 3 != 0)
//   - <= 25.0u OR 2.0f <= cam.move_dist < 4.0f: 15 Hz (& 1 != 0)
// Instant 30 Hz wake when entering frustum or fast turn (move_dist >= 4.0f).
ACNH_HOT bool acnh_perf_should_skip_culled_static_cull_15hz(const uint8_t *mem, uint32_t mc_va) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || !s_cfg.gate_model_cull || s_st.warmup_remaining > 0u) return false;
    bool ev_closeup = perf_outdoor_dialogue_ev_active_mem(mem);
    if (!__atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) && !ev_closeup) return false;
    uint32_t cgov = perf_cpu_gov_level();
    if (cgov < 3u && perf_prop_gov_level() < 3u) return false;
    if (mem == NULL || mc_va == 0u || !perf_va_ok((uint64_t)mc_va, 0x940ull)) return false;

    uint32_t mc_flags  = le_ld32(mem + mc_va + 0x8f8u);
    uint32_t vis_mask  = acnh_perf_depth_shadow_clean_off_active() ? 0x200u : 0x600u;
    bool     vis_clear = ((mc_flags & vis_mask) == 0u);
    bool     ev_shd_only = (!vis_clear && ev_closeup && (mc_flags & 0x200u) == 0u);
    if (!vis_clear && !ev_shd_only) return false; // Visible in main (or shadow when shadows ON) -> ALWAYS 30 Hz!
    if (le_ld32(mem + mc_va + 0x8b0u) != 0u ||
        (mc_flags & 0x1000u) != 0u ||
        le_ld64(mem + mc_va + 0x938u) != 0ull) {
        return false;
    }

    uint64_t act = le_ld64(mem + mc_va + 0x48u);
    if (act == 0ull || !perf_va_ok(act, 8ull)) return false;
    uint64_t avt = le_ld64(mem + (uint32_t)act);
    if (avt != 0x04061de8ull && avt != 0x040f4030ull) {
        return false;
    }

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u || cam.move_dist >= 4.0f) {
        return false;
    }

    float dist_at_sq = 0.0f;
    bool  has_dist   = false;
    if (ev_shd_only || (cgov >= 3u && acnh_perf_dense_island_active() && cam.move_dist < 2.0f)) {
        uint64_t model = le_ld64(mem + mc_va + 0x8a8u);
        if (model != 0ull && perf_va_ok(model, 0x268ull)) {
            uint32_t m32 = (uint32_t)model;
            float mx = le_ldf32(mem + m32 + 0x244u);
            float my = le_ldf32(mem + m32 + 0x254u);
            float mz = le_ldf32(mem + m32 + 0x264u);
            if (isfinite(mx) && isfinite(my) && isfinite(mz) &&
                fabsf(mx) < 1e6f && fabsf(my) < 1e6f && fabsf(mz) < 1e6f) {
                float dx = mx - cam.at_x;
                float dy = my - cam.at_y;
                float dz = mz - cam.at_z;
                dist_at_sq = dx * dx + dy * dy + dz * dz;
                if (isfinite(dist_at_sq)) {
                    has_dist = true;
                }
            }
        }
    }
    if (ev_shd_only && (!has_dist || dist_at_sq <= 2025.0f)) {
        return false; // Wave W2: <= 45u shadow-only stays 30 Hz in close-up outdoor dialogue!
    }

    uint32_t cur_frame = perf_cur_frame();
    uint32_t hash      = mc_va >> 6;
    if (cgov >= 3u &&
        acnh_perf_dense_island_active() &&
        cam.move_dist < 2.0f &&
        has_dist && dist_at_sq > 625.0f) {
        return (((cur_frame + hash) % 3u) != 0u);
    }
    return (((hash + cur_frame) & 1u) != 0u);
}

// Wave M M4 + Wave N N4b: Insect P2/P3 cadence:
//   - Offscreen ((mc_flags & 0x600) == 0, dist > 14u): 6 Hz (cad 5), active in BOTH ev=0 and ev=1!
//   - Distant perched/stationary on-screen (dist > 14u, !ev): 10 Hz (cad 3)!
//   - Foreground flying / close insects (<= 14u): ALWAYS 30 Hz!
bool acnh_perf_should_throttle_insect_p2(const uint8_t *mem, uint32_t actor_va,
                                         uint32_t mc_flags, bool stationary) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || s_st.warmup_remaining > 0u) return false;
    if (!__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) || perf_cpu_gov_level() < 2u) return false;
    if (mem == NULL || actor_va == 0u || !perf_va_ok((uint64_t)actor_va, 0x70ull)) return false;
    bool offscreen = ((mc_flags & 0x600u) == 0u);
    // Wave Q5 Arch A Rank 2: Unlock perched on-screen insects (> 14u, stationary) in ev=1 too!

    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) return false;

    uint64_t xf = le_ld64(mem + actor_va + 0x68u);
    if (!perf_va_ok(xf, 0x294ull)) return false;
    uint32_t xf32 = (uint32_t)xf;
    float ax = le_ldf32(mem + xf32 + 0x278u);
    float ay = le_ldf32(mem + xf32 + 0x27cu);
    float az = le_ldf32(mem + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az)) return false;
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_sq)) return false;

    uint32_t cad = 1u;
    if (offscreen && dist_sq > 196.0f) {
        cad = 5u; // Offscreen > 14u: 6 Hz (also active during ev=1!)
    } else if (stationary && dist_sq > 196.0f) {
        cad = 3u; // Wave N N4b: Distant perched/stationary > 14u -> 10 Hz (cadence 3)
    } else {
        return false; // Foreground flying / close insects stay 30 Hz!
    }
    uint32_t cur_frame = perf_cur_frame();
    return ((((actor_va >> 6) + cur_frame) % cad) != 0u);
}

// Wave Q12: Hash ModelComponent+0x890 (asys::Model / asys::ASModel) state so any anim/model
// state transition immediately invalidates the 512-entry per-core T1-static fast bypass!
static inline uint32_t perf_t1_p890_hash(const uint8_t *m, uint32_t mc32, uint32_t model32) {
    uint32_t h = 0x811c9dc5u;
    if (!perf_va_ok((uint64_t)mc32, 0x900ull)) return h;
    uint64_t p890 = le_ld64(m + mc32 + 0x890u);
    uint8_t  f898 = le_ld8(m + mc32 + 0x898u);
    h ^= (uint32_t)p890 ^ ((uint32_t)f898 << 24);
    h *= 0x01000193u;
    if (p890 != 0ull && perf_va_ok(p890, 8ull)) {
        uint32_t p32 = (uint32_t)p890;
        h ^= le_ld32(m + p32);
        h *= 0x01000193u;
        // When p890 is the exact outer asys::ASModel owning cb = p890 + 0xb8, also hash its
        // AS controller ptr (+0x70) and state flags (+0xa4, +0xa6, +0xac).
        uint64_t cb = le_ld64(m + model32 + 0x58u);
        if (cb != 0ull && cb == p890 + 0xb8ull && perf_va_ok(p890, 0xb0ull)) {
            h ^= le_ld32(m + p32 + 0x70u);
            h *= 0x01000193u;
            uint32_t st_bits = ((uint32_t)le_ld8(m + p32 + 0xa4u) << 16) |
                               ((uint32_t)le_ld8(m + p32 + 0xa6u) << 8)  |
                               (uint32_t)le_ld8(m + p32 + 0xacu);
            h ^= st_bits;
            h *= 0x01000193u;
        }
    }
    return h;
}

static inline uint32_t perf_t1_static_slot_idx(uint32_t mc32) {
    return ((mc32 >> 6) ^ (mc32 >> 13)) & (ACNH_T1_STATIC_CACHE_SIZE - 1u);
}

static inline void perf_t1_static_cache_invalidate(uint32_t cid, uint32_t mc32) {
    PerfT1StaticMcEntry *e = &s_t1_static_mc_cache[cid][perf_t1_static_slot_idx(mc32)];
    if (e->mc_va == mc32) {
        e->mc_va = 0u;
    }
}

static inline void perf_t1_static_cache_store(const uint8_t *m, uint32_t cid, uint32_t mc32,
                                              uint32_t xf32, uint32_t model32, int pure_kind) {
    if (pure_kind == 0) return;
    PerfT1StaticMcEntry *e = &s_t1_static_mc_cache[cid][perf_t1_static_slot_idx(mc32)];
    e->mc_va        = mc32;
    e->scene_epoch  = perf_combined_cut_epoch();
    e->xf_va        = xf32;
    e->mdl_va       = model32;
    e->px           = le_ld32(m + xf32 + 0x278u);
    e->py           = le_ld32(m + xf32 + 0x27cu);
    e->pz           = le_ld32(m + xf32 + 0x280u);
    e->rx           = le_ld32(m + xf32 + 0x2b0u);
    e->ry           = le_ld32(m + xf32 + 0x2b4u);
    e->rz           = le_ld32(m + xf32 + 0x2b8u);
    e->rx2          = le_ld32(m + xf32 + 0x2bcu);
    e->ry2          = le_ld32(m + xf32 + 0x2c0u);
    e->rz2          = le_ld32(m + xf32 + 0x2c4u);
    e->sx           = le_ld32(m + xf32 + 0x2a0u);
    e->sy           = le_ld32(m + xf32 + 0x2a4u);
    e->sz           = le_ld32(m + xf32 + 0x2a8u);
    e->scale_sec[0] = le_ld32(m + model32 + 0x274u);
    e->scale_sec[1] = le_ld32(m + model32 + 0x278u);
    e->scale_sec[2] = le_ld32(m + model32 + 0x27cu);
    e->p890_st_hash = perf_t1_p890_hash(m, mc32, model32);
    e->mtx_sig      = perf_mtx_sig_48(m + model32 + 0x238u);
    e->pure_kind    = (uint8_t)pure_kind;
}

// Shared ARM64-proven Tier-1 static callback & empty-slot anim_idle check (0x02abd050 skl,
// 0x02abdb20 mat, 0x02abd760 vis, 0x0415a640 / 0x0415a4a0 / 0x040225f0 ModelCalcCallback).
// Used by BOTH perf_msync_try_skip() and acnh_perf_try_t1_static_mc_fast() for 0-ULP parity!
static inline bool perf_msync_check_t1_static_idle(const uint8_t *m, uint32_t model32,
                                                   bool *out_cb_std_ok, uint64_t *out_cb) {
    uint64_t cb = le_ld64(m + model32 + 0x58u);
    if (out_cb) *out_cb = cb;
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
    if (out_cb_std_ok) *out_cb_std_ok = cb_std_ok;
    if (!cb_static_idle) {
        return false;
    }

    uint64_t anim_mgr = le_ld64(m + model32 + 0x50u);
    if (anim_mgr == 0ull) {
        return true;
    }
    if (!perf_va_ok(anim_mgr, 0xf0ull)) {
        return false;
    }
    uint32_t a32 = (uint32_t)anim_mgr;
    if (le_ld8(m + a32 + 0xedu) != 0u) {
        return false;
    }

    int32_t skl = (int32_t)le_ld32(m + a32 + 0x80u);
    if (skl > 0) {
        uint32_t num_units = le_ld32(m + a32 + 0x08u);
        uint64_t uarr      = le_ld64(m + a32 + 0x10u);
        if (num_units < 1u || num_units > 32u || uarr == 0ull ||
            !perf_va_ok(uarr, (uint64_t)num_units * 0x18ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < num_units; i++) {
            if (le_ld16(m + (uint32_t)uarr + i * 0x18u + 0x10u) != 0u) {
                return false;
            }
        }
    }

    uint32_t mat = le_ld32(m + a32 + 0x48u);
    if (mat != 0u) {
        uint64_t marr = le_ld64(m + a32 + 0x50u);
        if (mat > 64u || marr == 0ull || !perf_va_ok(marr, (uint64_t)mat * 0x30ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < mat; i++) {
            uint32_t sl = (uint32_t)marr + i * 0x30u;
            if ((int16_t)le_ld16(m + sl + 0x00u) != -1 &&
                (int16_t)le_ld16(m + sl + 0x02u) != -1 &&
                (int16_t)le_ld16(m + sl + 0x18u) != -1) {
                return false;
            }
        }
    }

    int32_t vis = (int32_t)le_ld32(m + a32 + 0xb0u);
    if (vis > 0) {
        uint32_t vis_cnt = le_ld32(m + a32 + 0x58u);
        uint64_t varr    = le_ld64(m + a32 + 0x60u);
        uint64_t vsub    = le_ld64(m + a32 + 0xb8u);
        if (vis_cnt < 1u || vis_cnt > 64u || varr == 0ull ||
            !perf_va_ok(varr, (uint64_t)vis_cnt * 0x98ull)) {
            return false;
        }
        for (uint32_t i = 0u; i < vis_cnt; i++) {
            uint32_t sl = (uint32_t)varr + i * 0x98u;
            int16_t s0 = (int16_t)le_ld16(m + sl + 0x00u);
            int16_t s2 = (int16_t)le_ld16(m + sl + 0x02u);
            if (s0 != -1 && s2 != -1) {
                bool sub_empty = false;
                if (vsub != 0ull && s2 >= 0 && (int32_t)s2 < vis &&
                    perf_va_ok(vsub + ((uint64_t)(uint32_t)s2 << 5), 0x10ull)) {
                    if ((int32_t)le_ld32(m + (uint32_t)vsub + ((uint32_t)s2 << 5) + 8u) < 1) {
                        sub_empty = true;
                    }
                }
                if (!sub_empty) {
                    return false;
                }
            }
        }
    }

    return true;
}

// (perf_is_bug_or_fish_pid hoisted above acnh_perf_b1_should_skip_midrange_actor)

// Wave W2 Rank #6 helper: verifies mc32 is either a standalone non-actor model (actor == 0)
// or a static/wind prop (NEVER Player/PlayerParts, Villager/NPC/NpcParts, Bug/Fish/SeaCreature/Bird,
// UnitIcon/Tool/UI/Camera/Door/EventFlow, or active shaking/chopped FgActor tree!).
static inline bool perf_msync_is_offscreen_safe_prop(const uint8_t *m, uint32_t mc32) {
    uint64_t actor = le_ld64(m + mc32 + 0x48u);
    if (actor == 0ull) {
        return true;
    }
    if (!perf_va_ok(actor, 0x24cull)) {
        return false;
    }
    uint32_t a32 = (uint32_t)actor;
    if (le_ld32(m + a32 + 0x150u) != 1u ||
        (le_ld32(m + a32 + 0x248u) & 0x3882u) != 0u ||
        perf_is_player_or_parts_actor(m, actor) ||
        perf_is_active_fg_tree_actor(m, actor)) {
        return false;
    }
    uint64_t avt = le_ld64(m + a32);
    uint32_t pid = le_ld32(m + a32 + 0x15cu);
    bool is_char_or_critter =
        (avt == 0x040d58a0ull || avt == 0x040dd428ull ||
         perf_is_villager_npc_pid(pid) ||
         (pid >= 126u && pid <= 130u) ||
         perf_is_bug_or_fish_pid(pid) ||
         pid == 137u || pid == 140u);
    if (is_char_or_critter) {
        return false;
    }
    return (avt == 0x04061de8ull || avt == 0x040f4030ull) ||
           (pid < 158u && (k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) == 0u);
}

static inline bool perf_msync_try_skip(uint8_t *m, uint32_t mc32, uint32_t xf32,
                                       uint32_t model32, int pure_kind, uint32_t cur_frame) {
    bool     cb_std_ok = false;
    uint64_t cb        = 0ull;
    bool     t1_idle   = perf_msync_check_t1_static_idle(m, model32, &cb_std_ok, &cb);

    // Tier 1: 100% visually exact static skip (even in foreground!)
    if (t1_idle) {
        if (cb != 0ull && le_ld32(m + (uint32_t)cb + 0x174u) != 0u) {
            le_st32(m + (uint32_t)cb + 0x174u, 0u);
        }
        uint32_t cid = perf_core_idx();
        s_last_msync_t1_static_mc[cid & 3u] = mc32;
        s_last_msync_t1_static_ep[cid & 3u] = perf_heap_destroy_epoch_relaxed();
        if (pure_kind != 0) {
            perf_t1_static_cache_store(m, cid, mc32, xf32, model32, pure_kind);
        }
        perf_record_mc_skipped(mc32, cur_frame);
        s_stats.msync_skips++;
        return true;
    }

    if (!s_gate_model_sync_t2 || !cb_std_ok) {
        return false;
    }

    if (perf_va_ok((uint64_t)mc32, 0x50ull) &&
        perf_is_active_fg_tree_actor(m, le_ld64(m + mc32 + 0x48u))) {
        return false; // Active shaking/chopped tree FgActor: 100% 30 Hz syncTransform
    }

    // Wave W4.8 Opt 1: Share a single camera snapshot across Tier 2 & Tier 2B (0 duplicate reads!).
    PerfLiveCamSnap cam;
    bool cam_queried = false;
    bool has_cam     = false;

    // Tier 2: Off-camera & distant invisible animated models -> 6 Hz (cadence 5) .. 1.25 Hz (cadence 24).
    // Strictly shields EVERY visible model (main_vis==1) AND (when shadows are ON) EVERY
    // shadow-casting model (shadow_vis==1); Wave R2 C2 bypasses shadow_vis (0x400) whenever
    // acnh_perf_depth_shadow_clean_off_active() is TRUE, and Wave W2 bypasses shadow_vis (0x400)
    // strictly > 45u during close-up outdoor dialogue!
    uint32_t t2_vis_mask = acnh_perf_depth_shadow_clean_off_active() ? 0x200u : 0x600u;
    if (s_gate_model_sync_t2 && cb_std_ok &&
        perf_phase3_dense_active() && perf_va_ok((uint64_t)mc32, 0x900ull) &&
        le_ld32(m + mc32 + 0x8b0u) == 0u) {
        uint32_t mc_flags    = le_ld32(m + mc32 + 0x8f8u);
        bool     t2_vis_ok   = ((mc_flags & t2_vis_mask) == 0u);
        bool     shd_only_ok = (!t2_vis_ok && (mc_flags & 0x200u) == 0u);
        bool     ev_closeup  = shd_only_ok ? perf_outdoor_dialogue_ev_active_mem(m) : false;
        bool     far_shd_ok  = shd_only_ok && !ev_closeup &&
                               perf_dense_island_heavy() && perf_cpu_gov_level() >= 3u;
        if (t2_vis_ok || ev_closeup || far_shd_ok) {
            if (!cam_queried) {
                cam_queried = true;
                has_cam     = perf_read_live_camera(&cam);
            }
            if (has_cam) {
                float mx = le_ldf32(m + model32 + 0x244u);
                float my = le_ldf32(m + model32 + 0x254u);
                float mz = le_ldf32(m + model32 + 0x264u);
                float dx = mx - cam.at_x;
                float dy = my - cam.at_y;
                float dz = mz - cam.at_z;
                float dist_at_sq = dx * dx + dy * dy + dz * dz;
                float vx = cam.r0[0] * mx +
                           cam.r0[1] * my +
                           cam.r0[2] * mz +
                           cam.r0[3];
                float nz = -(cam.r2[0] * mx +
                             cam.r2[1] * my +
                             cam.r2[2] * mz +
                             cam.r2[3]);
                if (isfinite(dist_at_sq) && isfinite(vx) && isfinite(nz) &&
                    (t2_vis_ok || (ev_closeup && dist_at_sq > 2025.0f) ||
                     (far_shd_ok &&
                      (dist_at_sq > 1296.0f ||
                       (dist_at_sq > 484.0f &&
                        perf_msync_is_offscreen_safe_prop(m, mc32)))))) {
                    bool off_cam = (nz < -12.0f || fabsf(vx) > 0.85f * nz + 18.0f);
                    if (perf_dense_island_heavy()) {
                        // Wave 71 + Wave C gov>=2 + Wave M M4 + Wave W2 Rank #6 + Wave W4.8 Opt 2:
                        // strictly invisible (main_vis==0 && (shadow_vis==0 || shd_off || ev_closeup>45u)):
                        //   - off-cam >= 14u -> 2.5/3/3.75 Hz (> 45u safe prop @ gov>=3 (!in_ev || outdoor_dlg_ev) -> cad 24!)
                        //   - culled > 14u -> 3/3.75/6 Hz (> 45u safe prop @ gov>=3 (!in_ev || outdoor_dlg_ev) -> cad 24!)
                        //   - near off-screen (<= 14u) safe static wind prop @ gov>=3 !in_ev -> 7.5 Hz (cad 4)!
                        uint32_t gov = perf_cpu_gov_level();
                        uint32_t cad = 1u;
                        bool in_ev_t2   = perf_in_event_cutscene(m);
                        bool out_dlg_t2 = in_ev_t2 && acnh_perf_outdoor_dialogue_ev_active();
                        bool w2_t2_base = s_cfg.msync_far_trim && gov >= 3u &&
                                          cam.cut_cooldown == 0u &&
                                          perf_msync_is_offscreen_safe_prop(m, mc32);
                        bool w2_t2_far  = w2_t2_base && (!in_ev_t2 || out_dlg_t2);
                        bool w2_t2_near = w2_t2_base && !in_ev_t2;
                        if (off_cam && dist_at_sq >= 196.0f) {
                            cad = (w2_t2_far && dist_at_sq > 2025.0f)
                                  ? 24u
                                  : ((gov >= 3u) ? 12u : ((gov >= 2u) ? 10u : 8u));
                        } else if (dist_at_sq > 196.0f) {
                            cad = (w2_t2_far && dist_at_sq > 2025.0f)
                                  ? 24u
                                  : ((gov >= 3u) ? 10u : ((gov >= 2u) ? 8u : 5u));
                        } else if (w2_t2_near && (off_cam || nz <= 0.0f || (mc_flags & 0x200u) == 0u)) {
                            cad = 4u; // Near off-screen (<= 14u, main_vis==0) static wind prop: 7.5 Hz!
                        }
                        if (cad > 1u) {
                            if ((((mc32 >> 6) + cur_frame) % cad) != 0u) {
                                uint32_t cid = perf_core_idx() & 3u;
                                s_last_msync_t1_static_mc[cid] = mc32;
                                s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
                                perf_record_mc_skipped(mc32, cur_frame);
                                s_stats.msync_skips++;
                                s_stats.msync_t2_skips++;
                                return true;
                            }
                            return false; // Tier-2 refresh frame: never double-gate in Tier-2B!
                        }
                    } else if (off_cam && dist_at_sq >= 324.0f) {
                        if ((((mc32 >> 6) + cur_frame) % 5u) != 0u) {
                            uint32_t cid = perf_core_idx() & 3u;
                            s_last_msync_t1_static_mc[cid] = mc32;
                            s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
                            perf_record_mc_skipped(mc32, cur_frame);
                            s_stats.msync_skips++;
                            s_stats.msync_t2_skips++;
                            return true;
                        }
                        return false; // Tier-2 refresh frame: never double-gate in Tier-2B!
                    }
                }
            }
        }
    }

    // Wave Q13 + Wave Q15 + Wave W2 Rank #6 + Wave W4.8 Opt 2 Tier-2B: Distant visible static-root wind-swaying props
    // (weeds/flowers/plants vt=0x04061de8, 0x040f4030, and unshielded non-character/non-insect static-root props).
    // Strictly requires xf_unchanged (guaranteed by caller!), cb_std_ok, prop_dense_latched,
    // gov >= 3, and !cam_cut:
    //   - dist_at > 40.0f (!in_ev) or > 45.0f (outdoor_dlg_ev), gov >= 3, msync_far_trim: 6 Hz (% 5)
    //   - dist_at > 24.0f (dist_sq > 576.0f): 10 Hz (every 3rd frame, staggered by (act_va >> 4) % 3)
    //   - dist_at > 14.0f (dist_sq > 196.0f): 15 Hz (every 2nd frame, staggered by (act_va >> 4) & 1)
    //   - dist_at <= 14.0f:                   100% 30 Hz
    // Hard shields: NEVER Player/PlayerParts, Villager/NPC/NpcParts, Insect/Fish/SeaCreatures,
    // UnitIcon/Tool, active FgActor, or CharaMake/UI preview (mc+0x8b0 != 0)!
    if (s_gate_model_sync_t2 && cb_std_ok &&
        __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED) &&
        (perf_cpu_gov_level() >= 3u || perf_prop_gov_level() >= 3u) &&
        perf_va_ok((uint64_t)mc32, 0x900ull) &&
        le_ld32(m + mc32 + 0x8b0u) == 0u) {
        uint64_t actor = le_ld64(m + mc32 + 0x48u);
        if (actor != 0ull && perf_va_ok(actor, 0x24cull)) {
            uint32_t a32 = (uint32_t)actor;
            if (le_ld32(m + a32 + 0x150u) == 1u &&
                (le_ld32(m + a32 + 0x248u) & 0x3882u) == 0u &&
                !perf_is_player_or_parts_actor(m, actor)) {
                uint64_t avt = le_ld64(m + a32);
                uint32_t pid = le_ld32(m + a32 + 0x15cu);
                bool is_char_or_critter =
                    (avt == 0x040d58a0ull || avt == 0x040dd428ull ||
                     perf_is_villager_npc_pid(pid) ||
                     (pid >= 126u && pid <= 130u) ||
                     perf_is_bug_or_fish_pid(pid) ||
                     pid == 137u || pid == 140u);
                bool is_wind_prop =
                    (avt == 0x04061de8ull || avt == 0x040f4030ull) ||
                    (pid < 158u && (k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) == 0u);
                if (!is_char_or_critter && is_wind_prop) {
                    if (!cam_queried) {
                        cam_queried = true;
                        has_cam     = perf_read_live_camera(&cam);
                    }
                    if (has_cam && cam.cut_cooldown == 0u) {
                        float mx = le_ldf32(m + model32 + 0x244u);
                        float my = le_ldf32(m + model32 + 0x254u);
                        float mz = le_ldf32(m + model32 + 0x264u);
                        float dx = mx - cam.at_x;
                        float dy = my - cam.at_y;
                        float dz = mz - cam.at_z;
                        float dist_at_sq = dx * dx + dy * dy + dz * dz;
                        if (isfinite(dist_at_sq)) {
                            bool skip_t2b = false;
                            bool in_ev_t2b   = perf_in_event_cutscene(m);
                            bool out_dlg_t2b = in_ev_t2b && acnh_perf_outdoor_dialogue_ev_active();
                            if (s_cfg.msync_far_trim && perf_cpu_gov_level() >= 3u &&
                                ((!in_ev_t2b && dist_at_sq > 1600.0f) ||
                                 (out_dlg_t2b && dist_at_sq > 2025.0f))) {
                                // Wave W2 Rank #6 + W4.8 Opt 2: > 40u (!in_ev) / > 45u (outdoor_dlg_ev) -> 6 Hz (% 5)
                                skip_t2b = ((((a32 >> 4) + cur_frame) % 5u) != 0u);
                            } else if (dist_at_sq > 576.0f) {  // > 24.0u..40.0u: 10 Hz
                                skip_t2b = ((((a32 >> 4) + cur_frame) % 3u) != 0u);
                            } else if (dist_at_sq > 196.0f) {  // > 14.0u..24.0u: 15 Hz
                                skip_t2b = ((((a32 >> 4) + cur_frame) & 1u) != 0u);
                            }
                            if (skip_t2b) {
                                // Record mc32 in per-core slot + skip hash so 0x02ab7f90 skips cleanly
                                // while 0x010455a0 still renders at 30 Hz (do NOT cache in T1 static cache!).
                                uint32_t cid = perf_core_idx() & 3u;
                                s_last_msync_t1_static_mc[cid] = mc32;
                                s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
                                perf_record_mc_skipped(mc32, cur_frame);
                                s_stats.msync_skips++;
                                s_stats.msync_t2_skips++;
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }

    return false;
}

// Wave H: Direct weak C call target for 0x02ab7c60 (gsys::Model::calcMtx in game_hot_hle_t23_gsys.c).
// Weak fallback body guarantees ZERO undefined weak relocs on Real Wii U & standalone unit tests!
__attribute__((weak)) void hle_game_02ab7c60(Cpu *c) {
    GuestFn fn = dispatch_lookup(0x02ab7c60ull);
    if (!fn) fn = dispatch_lookup(ACNH_PERF_VA_MODEL_CALC_MTX);
    if (fn) fn(c);
}

// Wave H + Wave L WL-P23-2a + Wave N N4b: Off-screen Bug/Fish & Moving Villager visual ASModel/skeletal
// calc throttle, plus distant on-screen Fish shadow 15 Hz at gov >= 2:
//   - Bug/Fish (pids {84, 134, 135, 136, 139}):
//       * Offscreen ((mc_flags & 0x600u) == 0u, active in BOTH ev=0 and ev=1!):
//           gov >= 2 && dense_island -> dist > 16u: 6 Hz (cadence 5); else dist > 25u: 10 Hz (cadence 3).
//       * Distant on-screen Fish shadows (pid == 135, gov >= 2, dense_island, !ev, dist > 20u): 15 Hz (cad 2).
//   - Villager/NPC (pids {5, 6, 25}, NEVER Player pid==1!): offscreen, dense_island_latched, !ev,
//     dist_at > 16.0f -> cadence 5 (> 28u) / cadence 3 (16..28u), lockstepped with acnh_perf_villager_as_conserved_dt!
// Also sets s_last_msync_t1_static_mc[core] = mc32 so hle_game_01044020 skips hle_game_02ab7f90 cleanly!
static int perf_msync_bug_fish_offscreen_skip(const uint8_t *m, uint32_t mc32, uint32_t xf32,
                                              uint32_t model32, uint32_t cur_frame) {
    if (!s_gate_model_sync_t2 || !perf_phase3_dense_active() ||
        !perf_va_ok((uint64_t)mc32, 0x900ull)) {
        return 0;
    }
    uint32_t mc_flags    = le_ld32(m + mc32 + 0x8f8u);
    uint32_t vis_mask    = acnh_perf_depth_shadow_clean_off_active() ? 0x200u : 0x600u;
    bool     offscreen   = ((mc_flags & vis_mask) == 0u);
    bool     ev_shd_only = (!offscreen && (mc_flags & 0x200u) == 0u &&
                            perf_outdoor_dialogue_ev_active_mem(m));
    uint64_t actor = le_ld64(m + mc32 + 0x48u);
    if (actor == 0ull || !perf_va_ok(actor, 0x278ull)) {
        return 0;
    }
    uint32_t a32 = (uint32_t)actor;
    if (le_ld32(m + a32 + 0x150u) != 1u ||
        (le_ld32(m + a32 + 0x248u) & 0x3882u) != 0u) {
        return 0;
    }
    uint32_t pid         = le_ld32(m + a32 + 0x15cu);
    bool     is_bug_fish = perf_is_bug_or_fish_pid(pid);
    bool     is_villager = perf_is_villager_npc_pid(pid);
    if (!is_bug_fish && !is_villager) {
        return 0;
    }
    bool     dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    uint32_t gov          = perf_cpu_gov_level();
    // Wave Q5 Arch A Rank 2 + Wave W5.10: Unlock distant on-screen fish shadows (pid == 135),
    // strict off-cam Villagers in ev=1, and far off-screen (>36u, outside gov3 shadow radius) shadow-only actors!
    bool     onscreen_fish = (!offscreen && pid == 135u && gov >= 2u && dense_island);
    bool     far_shd_only  = (!offscreen && !ev_shd_only && (mc_flags & 0x200u) == 0u &&
                              gov >= 3u && dense_island);
    if (!offscreen && !onscreen_fish && !ev_shd_only && !far_shd_only) {
        return 0;
    }
    if (is_villager && !dense_island) {
        return 0;
    }
    uint64_t cb = le_ld64(m + model32 + 0x58u);
    if (cb != 0ull) {
        if (!perf_va_ok(cb, 8ull)) return 0;
        uint64_t cb_vtbl = le_ld64(m + (uint32_t)cb);
        if (cb_vtbl != 0x0415a640ull && cb_vtbl != 0x0415a4a0ull && cb_vtbl != 0x040225f0ull) {
            return 0;
        }
    }
    PerfLiveCamSnap cam;
    if (!perf_read_live_camera(&cam) || cam.cut_cooldown > 0u) {
        return 0;
    }
    float ax = le_ldf32(m + xf32 + 0x278u);
    float ay = le_ldf32(m + xf32 + 0x27cu);
    float az = le_ldf32(m + xf32 + 0x280u);
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az)) {
        return 0;
    }
    float dx = ax - cam.at_x;
    float dy = ay - cam.at_y;
    float dz = az - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    if (!isfinite(dist_at_sq)) {
        return 0;
    }
    if (ev_shd_only) {
        if (dist_at_sq > 2025.0f) {
            offscreen     = true;
            onscreen_fish = false; // Wave W2: > 45u shadow-only ignores 0x400u in close-up outdoor dialogue!
        } else if (!onscreen_fish) {
            return 0;
        }
    } else if (far_shd_only) {
        if (dist_at_sq > 1296.0f) {
            offscreen     = true;
            onscreen_fish = false; // Wave W5.10: > 36u off-screen (outside gov3 shadow radius) ignores 0x400u!
        } else if (!onscreen_fish) {
            return 0;
        }
    }
    bool should_skip = false;
    if (is_villager) {
        if (dist_at_sq <= 256.0f) { // strictly dist_at > 16.0f
            return 0;
        }
        if (perf_in_event_cutscene(m) && !perf_is_strict_off_cam(&cam, ax, ay, az)) {
            return 0;
        }
        uint32_t cad = (dist_at_sq > 784.0f) ? 5u : 3u; // > 28u: 6 Hz (5), 16..28u: 10 Hz (3)
        should_skip = ((((a32 >> 6) + cur_frame) % cad) != 0u);
    } else if (onscreen_fish) {
        if (dist_at_sq <= 400.0f) { // strictly dist_at > 20.0f
            return 0;
        }
        should_skip = ((((mc32 >> 6) + cur_frame) & 1u) != 0u); // 15 Hz (cad 2)
    } else if (dense_island && gov >= 2u) {
        if (dist_at_sq <= 256.0f) { // Wave N N4b: strictly dist_at > 16.0f
            return 0;
        }
        should_skip = ((((mc32 >> 6) + cur_frame) % 5u) != 0u); // 6 Hz (cad 5), active in ev=1 too!
    } else {
        if (dist_at_sq <= 625.0f) { // strictly dist_at > 25.0f
            return 0;
        }
        should_skip = ((((mc32 >> 6) + cur_frame) % 3u) != 0u);
    }
    if (should_skip) {
        uint32_t cid = perf_core_idx() & 3u;
        s_last_msync_t1_static_mc[cid] = mc32;
        s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
        perf_record_mc_skipped(mc32, cur_frame);
        s_stats.msync_skips++;
        s_stats.msync_t2_skips++;
        return 1;
    }
    return -1; // Owned lockstep refresh frame: do NOT double-gate in Tier-2 or stationary villager!
}

// Wave M V1 + Wave N N2: Lockstepped stationary/idling background Villager msync skip (15 Hz).
// Uses unified acnh_perf_villager_bg_15hz_skip(..., allow_moving=false):
//   - ev=0 (> 5u) OR ev=1 (> 6u) strictly stationary silent BG Villagers (NEVER Player!).
//   - Moving distant Villagers KEEP 30 Hz root transforms (ZERO 15 Hz translation judder!).
//   - Offscreen !ev > 16u remains owned by perf_msync_bug_fish_offscreen_skip (10/6 Hz lockstep).
//   - Records mc32 in s_mc_skip_hash so AttachModel (040dd428) skips in exact lockstep!
static bool perf_msync_stationary_distant_villager_skip(const uint8_t *m, uint32_t mc32, uint32_t xf32,
                                                        uint32_t model32, const MsyncEntry *snap,
                                                        uint32_t cur_frame) {
    if (!s_gate_model_sync_t2 || !perf_phase3_dense_active() ||
        !__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
        perf_cpu_gov_level() < 2u ||
        !perf_va_ok((uint64_t)mc32, 0x900ull)) {
        return false;
    }
    uint32_t mc_flags    = le_ld32(m + mc32 + 0x8f8u);
    uint32_t vis_mask    = acnh_perf_depth_shadow_clean_off_active() ? 0x200u : 0x600u;
    bool     offscreen   = ((mc_flags & vis_mask) == 0u);
    bool     ev_shd_only = (!offscreen && (mc_flags & 0x200u) == 0u &&
                            perf_outdoor_dialogue_ev_active_mem(m));
    // Strictly stationary/idling transform check (moving Villagers keep 30 Hz root transform!)
    if (le_ldf32(m + xf32 + 0x290u) != 0.0f || le_ld8(m + xf32 + 0x2c8u) != 0u) {
        return false;
    }
    if (le_ld32(m + xf32 + 0x278u) != le_ld32(m + model32 + 0x244u) ||
        le_ld32(m + xf32 + 0x27cu) != le_ld32(m + model32 + 0x254u) ||
        le_ld32(m + xf32 + 0x280u) != le_ld32(m + model32 + 0x264u) ||
        memcmp(m + xf32 + 0x2a0u, m + model32 + 0x268u, 12u) != 0 ||
        memcmp(m + xf32 + 0x2b0u, snap->rot, 24u) != 0) {
        return false;
    }
    uint64_t actor = le_ld64(m + mc32 + 0x48u);
    if (actor == 0ull || !perf_va_ok(actor, 0x318ull)) {
        return false;
    }
    uint64_t cb = le_ld64(m + model32 + 0x58u);
    if (cb != 0ull) {
        if (!perf_va_ok(cb, 8ull)) return false;
        uint64_t cb_vtbl = le_ld64(m + (uint32_t)cb);
        if (cb_vtbl != 0x0415a640ull && cb_vtbl != 0x0415a4a0ull && cb_vtbl != 0x040225f0ull) {
            return false;
        }
    }
    if (offscreen || ev_shd_only) {
        // Offscreen > 16u (!ev OR strict_off_cam in ev=1; Wave W2 ignores 0x400u > 45u in close-up dialogue)
        // is already owned by perf_msync_bug_fish_offscreen_skip (10/6 Hz lockstep); do NOT double-gate!
        PerfLiveCamSnap cam;
        if (perf_read_live_camera(&cam)) {
            float ax = le_ldf32(m + xf32 + 0x278u);
            float ay = le_ldf32(m + xf32 + 0x27cu);
            float az = le_ldf32(m + xf32 + 0x280u);
            float dx = ax - cam.at_x;
            float dy = ay - cam.at_y;
            float dz = az - cam.at_z;
            float dist_at_sq = dx * dx + dy * dy + dz * dz;
            bool eff_offscreen = offscreen || (ev_shd_only && isfinite(dist_at_sq) && dist_at_sq > 2025.0f);
            if (eff_offscreen && isfinite(dist_at_sq) && dist_at_sq > 256.0f &&
                (!perf_in_event_cutscene(m) || perf_is_strict_off_cam(&cam, ax, ay, az))) {
                return false;
            }
        }
    }
    if (acnh_perf_villager_bg_15hz_skip(m, actor, mc_flags, false)) {
        uint32_t cid = perf_core_idx() & 3u;
        s_last_msync_t1_static_mc[cid] = mc32;
        s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
        perf_record_mc_skipped(mc32, cur_frame);
        perf_record_mode_a_actor_skipped((uint32_t)actor, cur_frame);
        s_stats.msync_skips++;
        s_stats.msync_t2_skips++;
        return true;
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

// Wave I + Wave R0: Per-core (ZERO TLS!) query for whether the immediately preceding ModelComponent::syncTransform
// on this core took a Tier-1 exact static skip for `mc_va` (tagged with heap destroy epoch).
ACNH_HOT bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    if (mc_va == 0u) return false;
    uint32_t cid = perf_core_idx() & 3u;
    return s_last_msync_t1_static_mc[cid] == mc_va &&
           s_last_msync_t1_static_ep[cid] == perf_heap_destroy_epoch_relaxed();
}

// Wave J + Wave R0: Record static AttachModelComp `mc_va` into the same per-core slot so hle_game_01044020
// skips 0x02ab7f90 cleanly on static AttachModelComp hits.
ACNH_HOT void acnh_perf_mark_attach_model_static(uint32_t mc_va) {
    uint32_t cid = perf_core_idx() & 3u;
    s_last_msync_t1_static_mc[cid] = mc_va;
    s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
}

// Wave I: ARM64-proven pure-xf TransformComponent::vfn_188 classifier (15 of 22 ACNH vtables!).
// Returns:
//   1 = pure function of xf (pos/scale/rot) -> safe for zero-call stationary check BEFORE guest_call(vfn_188)
//   2 = AttachTransform (0x0105a5c0) unattached -> writes constant identity 3x4 matrix
//   0 = camera billboard / side-effect / external-state / unknown override -> MUST call guest_call(vfn_188)
static inline int perf_msync_vfn188_pure_kind(const uint8_t *m, uint32_t xf32, uint64_t vfn_188) {
    switch (vfn_188) {
    case 0x0102e580ull: // Base TransformComponent (5 vtables)
    case 0x01025a10ull: // Thunk -> 0x0102e580 (1 vtable)
    case 0x01059d80ull: // Pure Euler * scale (1 vtable)
    case 0x018db430ull: // Pure Euler (1 vtable)
    case 0x019f65f0ull: // Pure 0x01032300 (ignored) + 0x0102e580 (1 vtable)
        return 1;
    case 0x01c5f400ull: // Pure when offset [xf+0x2e4..0x2ec] == {0,0,0} (1 vtable)
        if (perf_va_ok((uint64_t)xf32, 0x2f0ull) &&
            le_ld32(m + xf32 + 0x2e4u) == 0u &&
            le_ld32(m + xf32 + 0x2e8u) == 0u &&
            le_ld32(m + xf32 + 0x2ecu) == 0u) {
            return 1;
        }
        return 0;
    case 0x01c8a2f0ull: // Pure when [xf+0x2e4..0x2ec] == {0,0,0} && [xf+0x300] == 0 (1 vtable)
        if (perf_va_ok((uint64_t)xf32, 0x304ull) &&
            le_ld32(m + xf32 + 0x2e4u) == 0u &&
            le_ld32(m + xf32 + 0x2e8u) == 0u &&
            le_ld32(m + xf32 + 0x2ecu) == 0u &&
            le_ld32(m + xf32 + 0x300u) == 0u) {
            return 1;
        }
        return 0;
    case 0x01604e80ull: // FtrTransform: pure 0x0102e580 when unattached ([xf+0x2e8]==0 && [xf+0x2f0]==-1) (1 vtable)
        if (perf_va_ok((uint64_t)xf32, 0x2f4ull) &&
            le_ld64(m + xf32 + 0x2e8u) == 0ull &&
            le_ld32(m + xf32 + 0x2f0u) == 0xFFFFFFFFu) {
            return 1;
        }
        return 0;
    case 0x0187fce0ull: // Tail-calls pure 0x01059d80 when ([actor+0x248] & 0x10) == 0 (1 vtable)
        if (perf_va_ok((uint64_t)xf32, 0x50ull)) {
            uint64_t act = le_ld64(m + xf32 + 0x48u);
            if (act != 0ull && perf_va_ok(act, 0x24cull) &&
                (le_ld32(m + (uint32_t)act + 0x248u) & 0x10u) == 0u) {
                return 1;
            }
        }
        return 0;
    case 0x0105a5c0ull: // AttachTransform (2 vtables): unattached ([xf+0x2e8]==0) writes constant identity matrix
        if (perf_va_ok((uint64_t)xf32, 0x2f0ull) &&
            le_ld64(m + xf32 + 0x2e8u) == 0ull) {
            return 2;
        }
        return 0;
    default:
        return 0;
    }
}

static inline bool perf_mtx_is_identity_48(const uint8_t *p) {
    static const uint32_t k_id[12] = {
        0x3f800000u, 0u, 0u, 0u,
        0u, 0x3f800000u, 0u, 0u,
        0u, 0u, 0x3f800000u, 0u
    };
    for (uint32_t i = 0u; i < 12u; i++) {
        if (le_ld32(p + (i << 2)) != k_id[i]) return false;
    }
    return true;
}

// Wave Q12 + Wave Q13: Lock-free 512-entry per-core T1-static ModelComponent fast bypass for hle_game_01044020
// (t23_p1.c:1680). Validates cache hit (mc_va, cam_cut_epoch), (mc_flags & 0x2u) != 0u (allows off-screen static
// models too while still excluding culled 0x104!), standard ModelComponent vtable {0x01044c70, 0x01044d00, 0x010455a0},
// (mdl+0x280 & 1) == 0, xf pos/rot/scale/pure_kind exact match, p890_st_hash, anim_idle && cb_static_idle -> returns
// true so hle_game_01044020 jumps directly to 0x010455a0 (0-ULP bit-exact!).
ACNH_HOT bool acnh_perf_try_t1_static_mc_fast(Cpu *c, uint64_t self) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || !s_cfg.gate_model_sync) {
        return false;
    }
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u) {
        if (c == NULL || c->mem == NULL || self == 0ull || !perf_va_ok(self, 0x8b4ull)) {
            return false;
        }
        uint32_t mc32 = (uint32_t)self;
        if (le_ld32(c->mem + mc32 + 0x8b0u) != 0u) {
            return false; // Non-main-view UI preview model stays 100% 30 Hz!
        }
        uint32_t cid = perf_core_idx() & 3u;
        s_last_msync_t1_static_mc[cid] = mc32;
        s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
        perf_record_mc_skipped(mc32, perf_cur_frame());
        s_stats.msync_skips++;
        return true;
    }
    if (s_st.warmup_remaining > 0u ||
        !(s_st.last_frame_draws >= 250u || perf_interior_pressure(0.45f) ||
          acnh_perf_indoor_pressure_active()) ||
        perf_cam_cut_active()) {
        return false;
    }
    if (c == NULL || c->mem == NULL || self == 0ull || !perf_va_ok(self, 0x900ull)) {
        return false;
    }
    uint32_t mc32 = (uint32_t)self;
    uint32_t cid  = perf_core_idx();
    PerfT1StaticMcEntry *e = &s_t1_static_mc_cache[cid][perf_t1_static_slot_idx(mc32)];
    uint32_t ep = perf_combined_cut_epoch();
    if (e->mc_va != mc32 || e->scene_epoch != ep) {
        return false;
    }

    uint8_t *m = c->mem;
    uint32_t mc_flags = le_ld32(m + mc32 + 0x8f8u);
    if ((mc_flags & 0x2u) == 0u) {
        // Wave Q14 Rank 7 + E10: Admit culled frustum-static ((mc_flags & 0x706u) == 0x104u)
        // stationary unshielded static actors (0x04061de8/0x040f4030, idle PutItem 0x04073948
        // with [act+0x8e8]==0, fences, flowers/weeds, static FgActors) so 0x01044020 bypasses
        // 0x01044c70/0x01044d00/0x02ab7f90 (exact bit-for-bit pos/rot/scale/dirty + p890_st_hash +
        // anim_idle && cb_static_idle checks still run below!).
        // Strictly excludes non-main-view UI previews, has_mbl, Player/PlayerParts, NPC/NpcParts,
        // Critters (insects/fish/sea creatures/birds), active FgTree, and shielded system actors!
        if ((mc_flags & 0x706u) != 0x104u || le_ld32(m + mc32 + 0x8b0u) != 0u) {
            return false;
        }
        uint64_t mbl_mdl = le_ld64(m + mc32 + 0x8a8u);
        if (mbl_mdl != 0ull && (mbl_mdl >> 32) == 0ull &&
            acnh_perf_model_has_bind_light((uint32_t)mbl_mdl)) {
            return false;
        }
        uint64_t act_chk = le_ld64(m + mc32 + 0x48u);
        if (act_chk == 0ull || !perf_va_ok(act_chk, 8ull)) {
            return false;
        }
        uint32_t a32_chk = (uint32_t)act_chk;
        uint64_t avt_chk = le_ld64(m + a32_chk);
        if (avt_chk != 0x04061de8ull && avt_chk != 0x040f4030ull) {
            if (!perf_va_ok(act_chk, 0x24cull)) {
                return false;
            }
            if (le_ld32(m + a32_chk + 0x150u) != 1u ||
                (le_ld32(m + a32_chk + 0x248u) & 0x3882u) != 0u) {
                return false;
            }
            if (perf_is_player_or_parts_actor(m, act_chk) ||
                perf_is_npc_or_parts_actor(m, act_chk) ||
                perf_is_active_fg_tree_actor(m, act_chk)) {
                return false;
            }
            uint32_t pid_chk = le_ld32(m + a32_chk + 0x15cu);
            if (pid_chk >= 158u ||
                perf_is_bug_or_fish_pid(pid_chk) ||
                pid_chk == 137u || pid_chk == 140u) {
                return false;
            }
            if (avt_chk == 0x04073948ull) {
                if (!perf_va_ok(act_chk, 0x8ecu) || le_ld32(m + a32_chk + 0x8e8u) != 0u) {
                    return false;
                }
            } else if ((k_comp_shield_actor_mask[pid_chk >> 5] & (1u << (pid_chk & 31u))) != 0u) {
                return false;
            }
        }
    }
    if (le_ld32(m + mc32 + 0x170u) != 0xffffffffu) {
        return false;
    }

    uint64_t vt = le_ld64(m + mc32);
    if (!perf_va_ok(vt, 0x1d8ull)) return false;
    uint32_t vt32 = (uint32_t)vt;
    if (le_ld64(m + vt32 + 0x1b8u) != 0x01044c70ull ||
        le_ld64(m + vt32 + 0x1c0u) != 0x01044d00ull ||
        le_ld64(m + vt32 + 0x1d0u) != 0x010455a0ull) {
        return false;
    }

    uint64_t act64 = le_ld64(m + mc32 + 0x48u);
    uint64_t mdl64 = le_ld64(m + mc32 + 0x8a8u);
    if (!perf_va_ok(act64, 0x70ull) || !perf_va_ok(mdl64, 0x284ull)) {
        e->mc_va = 0u;
        return false;
    }
    uint32_t mdl32 = (uint32_t)mdl64;
    if (mdl32 != e->mdl_va) {
        e->mc_va = 0u;
        return false;
    }
    uint64_t xf64 = le_ld64(m + (uint32_t)act64 + 0x68u);
    if (!perf_va_ok(xf64, 0x2d0ull)) {
        e->mc_va = 0u;
        return false;
    }
    uint32_t xf32 = (uint32_t)xf64;
    if (xf32 != e->xf_va) {
        e->mc_va = 0u;
        return false;
    }

    // Dirty model transform or moving transform -> instant invalidation & fallback!
    if ((le_ld8(m + mdl32 + 0x280u) & 1u) != 0u ||
        le_ldf32(m + xf32 + 0x290u) != 0.0f ||
        le_ld8(m + xf32 + 0x2c8u) != 0u) {
        e->mc_va = 0u;
        return false;
    }

    uint64_t xf_vtbl = le_ld64(m + xf32);
    if (!perf_va_ok(xf_vtbl, 0x198ull)) {
        e->mc_va = 0u;
        return false;
    }
    uint64_t vfn_188 = le_ld64(m + (uint32_t)xf_vtbl + 0x188u);
    uint64_t vfn_190 = le_ld64(m + (uint32_t)xf_vtbl + 0x190u);
    int pk = (vfn_190 == 0x010262f0ull) ? perf_msync_vfn188_pure_kind(m, xf32, vfn_188) : 0;
    if (pk == 0 || pk != (int)e->pure_kind) {
        e->mc_va = 0u;
        return false;
    }

    // Exact bit-for-bit pos / rot / secondary rot / scale / scale_sec / matrix / p890 validation!
    uint32_t px = le_ld32(m + xf32 + 0x278u);
    uint32_t py = le_ld32(m + xf32 + 0x27cu);
    uint32_t pz = le_ld32(m + xf32 + 0x280u);
    if (px != e->px || py != e->py || pz != e->pz ||
        le_ld32(m + xf32 + 0x2b0u) != e->rx  ||
        le_ld32(m + xf32 + 0x2b4u) != e->ry  ||
        le_ld32(m + xf32 + 0x2b8u) != e->rz  ||
        le_ld32(m + xf32 + 0x2bcu) != e->rx2 ||
        le_ld32(m + xf32 + 0x2c0u) != e->ry2 ||
        le_ld32(m + xf32 + 0x2c4u) != e->rz2 ||
        le_ld32(m + xf32 + 0x2a0u) != e->sx  ||
        le_ld32(m + xf32 + 0x2a4u) != e->sy  ||
        le_ld32(m + xf32 + 0x2a8u) != e->sz  ||
        le_ld32(m + mdl32 + 0x268u) != e->sx ||
        le_ld32(m + mdl32 + 0x26cu) != e->sy ||
        le_ld32(m + mdl32 + 0x270u) != e->sz ||
        le_ld32(m + mdl32 + 0x274u) != e->scale_sec[0] ||
        le_ld32(m + mdl32 + 0x278u) != e->scale_sec[1] ||
        le_ld32(m + mdl32 + 0x27cu) != e->scale_sec[2]) {
        e->mc_va = 0u;
        return false;
    }
    if (pk == 1) {
        if (le_ld32(m + mdl32 + 0x244u) != px ||
            le_ld32(m + mdl32 + 0x254u) != py ||
            le_ld32(m + mdl32 + 0x264u) != pz ||
            perf_mtx_sig_48(m + mdl32 + 0x238u) != e->mtx_sig) {
            e->mc_va = 0u;
            return false;
        }
    } else {
        if (!perf_mtx_is_identity_48(m + mdl32 + 0x238u)) {
            e->mc_va = 0u;
            return false;
        }
    }
    if (perf_t1_p890_hash(m, mc32, mdl32) != e->p890_st_hash) {
        e->mc_va = 0u;
        return false;
    }

    uint64_t cb = 0ull;
    if (!perf_msync_check_t1_static_idle(m, mdl32, NULL, &cb)) {
        e->mc_va = 0u;
        return false;
    }
    if (cb != 0ull && le_ld32(m + (uint32_t)cb + 0x174u) != 0u) {
        le_st32(m + (uint32_t)cb + 0x174u, 0u);
    }

    s_last_msync_t1_static_mc[cid & 3u] = mc32;
    s_last_msync_t1_static_ep[cid & 3u] = perf_heap_destroy_epoch_relaxed();
    perf_record_mc_skipped(mc32, perf_cur_frame());
    s_stats.msync_skips++;
    return true;
}

static inline float perf_canon_zero(float x) {
    return (f32_bits(x) == 0x80000000u) ? 0.0f : x;
}

// Wave J2-D.2: 0-ULP bit-exact native C 3x4 TRS matrix builder for all pure_kind == 1
// TransformComponent::vfn_188 overrides (verified instruction-by-instruction against main NSO
// under FP_CONTRACT OFF). Returns false (falling back cleanly to orig(c)) when
// sead::Mathf::cSinCosTbl is unavailable, secondary Euler [xf+0x2bc..0x2c4] != 0, or offset
// translation is non-finite.
static bool perf_msync_build_pure_mtx34(const uint8_t *m, uint32_t xf32, uint64_t vfn_188,
                                        uint8_t *dst) {
    if (!perf_va_ok(ACNH_PERF_SINCOS_GOT_VA, 8ull)) return false;
    uint64_t tbl_va = le_ld64(m + (uint32_t)ACNH_PERF_SINCOS_GOT_VA);
    if (tbl_va == 0ull || !perf_va_ok(tbl_va, 4096ull)) return false;
    uint32_t tbl32 = (uint32_t)tbl_va;

    const float inv24 = f32_from_bits(0x33800000u); // 2^-24 (main NSO 0x039d5c7c)
    uint32_t rx = le_ld32(m + xf32 + 0x2b0u);
    uint32_t ry = le_ld32(m + xf32 + 0x2b4u);
    uint32_t rz = le_ld32(m + xf32 + 0x2b8u);

    if (vfn_188 == 0x018db430ull) {
        // Exact 0x018db430 (ignores [xf+0x2bc..0x2c4]; pure primary Euler + translation)
        uint32_t px = tbl32 + ((rx >> 20) & 0xff0u);
        uint32_t py = tbl32 + ((ry >> 20) & 0xff0u);
        uint32_t pz = tbl32 + ((rz >> 20) & 0xff0u);
        float tx = (float)(rx & 0xffffffu) * inv24;
        float ty = (float)(ry & 0xffffffu) * inv24;
        float tz = (float)(rz & 0xffffffu) * inv24;
        float sx = le_ldf32(m + px + 0u) + tx * le_ldf32(m + px + 4u);
        float cx = le_ldf32(m + px + 8u) + tx * le_ldf32(m + px + 12u);
        float sy = le_ldf32(m + py + 0u) + ty * le_ldf32(m + py + 4u);
        float cy = le_ldf32(m + py + 8u) + ty * le_ldf32(m + py + 12u);
        float sz = le_ldf32(m + pz + 0u) + tz * le_ldf32(m + pz + 4u);
        float cz = le_ldf32(m + pz + 8u) + tz * le_ldf32(m + pz + 12u);

        float s7     = sx * sy;
        float s16    = cx * sz;
        float m01    = (s7 * cz) - s16;
        float s6     = cx * cz;
        float m00    = cy * cz;
        float s1     = sx * cz;
        float m22    = cx * cy;
        float m11    = (s7 * sz) + s6;
        float m10    = cy * sz;
        float s5     = sx * sz;
        float m20    = f32_from_bits(f32_bits(sy) ^ 0x80000000u);
        float m02    = s5 + (sy * s6);
        float m12    = (sy * s16) - s1;
        float m21    = sx * cy;

        le_stf32(dst + 0x00u, m00);
        le_stf32(dst + 0x04u, m01);
        le_stf32(dst + 0x08u, m02);
        le_st32 (dst + 0x0cu, le_ld32(m + xf32 + 0x278u));
        le_stf32(dst + 0x10u, m10);
        le_stf32(dst + 0x14u, m11);
        le_stf32(dst + 0x18u, m12);
        le_st32 (dst + 0x1cu, le_ld32(m + xf32 + 0x27cu));
        le_stf32(dst + 0x20u, m20);
        le_stf32(dst + 0x24u, m21);
        le_stf32(dst + 0x28u, m22);
        le_st32 (dst + 0x2cu, le_ld32(m + xf32 + 0x280u));
        return true;
    }

    // All other pure_kind == 1 overrides call 0x0102e580; fall back to orig(c) if secondary Euler != 0.
    if ((le_ld32(m + xf32 + 0x2bcu) | le_ld32(m + xf32 + 0x2c0u) | le_ld32(m + xf32 + 0x2c4u)) != 0u) {
        return false;
    }

    uint32_t px = tbl32 + ((rx >> 20) & 0xff0u);
    uint32_t py = tbl32 + ((ry >> 20) & 0xff0u);
    uint32_t pz = tbl32 + ((rz >> 20) & 0xff0u);
    float tx = (float)(rx & 0xffffffu) * inv24;
    float ty = (float)(ry & 0xffffffu) * inv24;
    float tz = (float)(rz & 0xffffffu) * inv24;
    float sx = le_ldf32(m + px + 0u) + tx * le_ldf32(m + px + 4u);
    float cx = le_ldf32(m + px + 8u) + tx * le_ldf32(m + px + 12u);
    float sy = le_ldf32(m + py + 0u) + ty * le_ldf32(m + py + 4u);
    float cy = le_ldf32(m + py + 8u) + ty * le_ldf32(m + py + 12u);
    float sz = le_ldf32(m + pz + 0u) + tz * le_ldf32(m + pz + 4u);
    float cz = le_ldf32(m + pz + 8u) + tz * le_ldf32(m + pz + 12u);

    // Exact 0x0102e9e8..0x0102ea40 (separate fmul/fadd/fsub matching ARM64 0-ULP)
    float cy_cz   = cy * cz;
    float cy_sz   = cy * sz;
    float sy_cz   = sy * cz;
    float sy_sz   = sy * sz;
    float m11     = cx * cz;
    float m22     = cx * cy;
    float m12     = f32_from_bits(f32_bits(sx) ^ 0x80000000u);
    float m10     = cx * sz;
    float m02     = cx * sy;
    float sx_sysz = sx * sy_sz;
    float sx_cysz = sx * cy_sz;
    float sx_sycz = sx * sy_cz;
    float sx_cycz = sx * cy_cz;
    float m00     = sx_sysz + cy_cz;
    float m20     = sx_cysz - sy_cz;
    float m01     = sx_sycz - cy_sz;
    float m21     = sy_sz + sx_cycz;

    uint32_t tx_u = le_ld32(m + xf32 + 0x278u);
    uint32_t ty_u = le_ld32(m + xf32 + 0x27cu);
    uint32_t tz_u = le_ld32(m + xf32 + 0x280u);

    if (vfn_188 == 0x01059d80ull || vfn_188 == 0x0187fce0ull) {
        // Exact 0x01059d80: scale rotation columns 0..2 by [xf+0x2a0..0x2a8]
        float scx = le_ldf32(m + xf32 + 0x2a0u);
        float scy = le_ldf32(m + xf32 + 0x2a4u);
        float scz = le_ldf32(m + xf32 + 0x2a8u);
        m00 = m00 * scx; m10 = scx * m10; m20 = scx * m20;
        m01 = m01 * scy; m11 = scy * m11; m21 = scy * m21;
        m02 = m02 * scz; m12 = scz * m12; m22 = scz * m22;
    } else if (vfn_188 == 0x01c5f400ull || vfn_188 == 0x01c8a2f0ull) {
        // Exact 0x01c5f400 (offset {0,0,0}) / 0x01c8a2f0 (+0.0f): canonicalizes -0.0f -> +0.0f
        float ftx = f32_from_bits(tx_u);
        float fty = f32_from_bits(ty_u);
        float ftz = f32_from_bits(tz_u);
        if (!isfinite(ftx) || !isfinite(fty) || !isfinite(ftz)) {
            return false;
        }
        m00 = perf_canon_zero(m00); m01 = perf_canon_zero(m01); m02 = perf_canon_zero(m02);
        m10 = perf_canon_zero(m10); m11 = perf_canon_zero(m11); m12 = perf_canon_zero(m12);
        m20 = perf_canon_zero(m20); m21 = perf_canon_zero(m21); m22 = perf_canon_zero(m22);
        tx_u = f32_bits(perf_canon_zero(ftx));
        ty_u = f32_bits(perf_canon_zero(fty));
        tz_u = f32_bits(perf_canon_zero(ftz));
    } else if (vfn_188 != 0x0102e580ull && vfn_188 != 0x01025a10ull &&
               vfn_188 != 0x019f65f0ull && vfn_188 != 0x01604e80ull) {
        return false;
    }

    le_stf32(dst + 0x00u, m00);
    le_stf32(dst + 0x04u, m01);
    le_stf32(dst + 0x08u, m02);
    le_st32 (dst + 0x0cu, tx_u);
    le_stf32(dst + 0x10u, m10);
    le_stf32(dst + 0x14u, m11);
    le_stf32(dst + 0x18u, m12);
    le_st32 (dst + 0x1cu, ty_u);
    le_stf32(dst + 0x20u, m20);
    le_stf32(dst + 0x24u, m21);
    le_stf32(dst + 0x28u, m22);
    le_st32 (dst + 0x2cu, tz_u);
    return true;
}

// Wave W4.8 Opt 2 Rank #8: Verified 0-ULP native C HLE for 0x01044d00 (ModelComponent::syncTransform),
// replacing the lifted f_1044d00 orig(c) fallback with direct hle_game_02ab7c60(model_post, 7).
// Verified instruction-by-instruction against build/gen_turbo/main/hot_0/hot_0_t0_000.c:723-800.
static bool perf_msync_try_native_f1044d00(Cpu *c, uint64_t mc, uint64_t xf, bool clear_dirty) {
    if (c == NULL || c->mem == NULL || mc == 0ull || !perf_va_ok(mc, 0x8b0ull)) {
        return false;
    }
    uint8_t *m     = c->mem;
    uint32_t mc32  = (uint32_t)mc;
    uint64_t model = le_ld64(m + mc32 + 0x8a8u);

    // Branch A (f_1044d00:735 -> L_1044dcc): xf == 0 copies identity Matrix34f from GOT 0x042d17b0,
    // sets [model+0x280] |= 1 (does NOT touch scale), and tail-calls 0x02ab7c60(model_post, 7).
    if (xf == 0ull) {
        if (model == 0ull || !perf_va_ok(model, 0x284ull) ||
            !perf_va_ok(ACNH_PERF_MTX34_ID_GOT_VA, 8ull)) {
            return false;
        }
        uint64_t id_va = le_ld64(m + (uint32_t)ACNH_PERF_MTX34_ID_GOT_VA);
        if (id_va == 0ull || !perf_va_ok(id_va, 48ull)) {
            return false;
        }
        uint32_t m32 = (uint32_t)model;
        le_st8(m + m32 + 0x280u, (uint8_t)(le_ld8(m + m32 + 0x280u) | 1u));
        memcpy(m + m32 + 0x238u, m + (uint32_t)id_va, 48u);
        uint64_t model_post = le_ld64(m + mc32 + 0x8a8u);
        if (model_post != 0ull && perf_va_ok(model_post, 0x284ull)) {
            bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model_post, mc);
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
            c->x[0] = model_post;
            c->x[1] = 7ull;
            hle_game_02ab7c60(c);
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
            if (clear_dirty) perf_msync_post_clear_dirty(m, (uint32_t)model_post);
        }
        return true;
    }

    // Branch B (f_1044d00:736): xf != 0 && model == 0 -> pure no-op return!
    if (model == 0ull) {
        return true;
    }
    if (!perf_va_ok(model, 0x284ull) || !perf_va_ok(xf, 0x2d0ull)) {
        return false;
    }

    uint32_t xf32    = (uint32_t)xf;
    uint64_t xf_vtbl = le_ld64(m + xf32);
    if (!perf_va_ok(xf_vtbl, 0x198ull)) {
        return false;
    }
    uint64_t vfn_190 = le_ld64(m + (uint32_t)xf_vtbl + 0x190u);
    if (vfn_190 == 0ull) {
        return false;
    }
    if (vfn_190 != 0x010262f0ull) {
#ifdef ACNH_PERF_HOOKS_STANDALONE
        return false;
#else
        uint64_t saved_lr = c->x[30];
        c->x[0]  = xf;
        c->x[30] = 0x01044d38ull;
        guest_call(c, vfn_190);
        c->x[30] = saved_lr;
        if ((c->x[0] & 1ull) == 0ull) {
            return true;
        }
        xf_vtbl = le_ld64(m + xf32);
        if (!perf_va_ok(xf_vtbl, 0x190ull)) {
            return false;
        }
#endif
    }

    uint64_t vfn_188 = le_ld64(m + (uint32_t)xf_vtbl + 0x188u);
    uint64_t model1  = le_ld64(m + mc32 + 0x8a8u);
    if (vfn_188 == 0ull || model1 == 0ull || !perf_va_ok(model1, 0x284ull)) {
        return false;
    }
    uint32_t m1_32 = (uint32_t)model1;
    int pure_kind  = perf_msync_vfn188_pure_kind(m, xf32, vfn_188);

    if (pure_kind == 1 && perf_msync_build_pure_mtx34(m, xf32, vfn_188, m + m1_32 + 0x238u)) {
        le_st8(m + m1_32 + 0x280u, (uint8_t)(le_ld8(m + m1_32 + 0x280u) | 1u));
        memcpy(m + m1_32 + 0x268u, m + xf32 + 0x2a0u, 12u);
        bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model1, mc);
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
        uint64_t saved_lr = c->x[30];
        c->x[0]  = model1;
        c->x[1]  = 7ull;
        c->x[30] = 0x01044db8ull;
        hle_game_02ab7c60(c);
        c->x[30] = saved_lr;
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
        if (clear_dirty) perf_msync_post_clear_dirty(m, m1_32);
        return true;
    }

    if (pure_kind == 2) {
        static const uint32_t k_id[12] = {
            0x3f800000u, 0u, 0u, 0u,
            0u, 0x3f800000u, 0u, 0u,
            0u, 0u, 0x3f800000u, 0u
        };
        for (uint32_t i = 0u; i < 12u; i++) {
            le_st32(m + m1_32 + 0x238u + (i << 2), k_id[i]);
        }
        le_st8(m + m1_32 + 0x280u, (uint8_t)(le_ld8(m + m1_32 + 0x280u) | 1u));
        memcpy(m + m1_32 + 0x268u, m + xf32 + 0x2a0u, 12u);
        bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model1, mc);
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
        uint64_t saved_lr = c->x[30];
        c->x[0]  = model1;
        c->x[1]  = 7ull;
        c->x[30] = 0x01044db8ull;
        hle_game_02ab7c60(c);
        c->x[30] = saved_lr;
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
        if (clear_dirty) perf_msync_post_clear_dirty(m, m1_32);
        return true;
    }

#ifdef ACNH_PERF_HOOKS_STANDALONE
    if (vfn_188 != 0x01555550ull && vfn_188 != 0x01604e80ull && vfn_188 != 0x0105a5c0ull) {
        return false;
    }
#endif
    if (c->sp < PERF_VA_LO + 0x30ull || !perf_va_ok(c->sp - 0x30ull, 0x30ull)) {
        return false;
    }
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t tmp_va   = saved_sp - 0x30ull;
    uint32_t tmp_mtx  = (uint32_t)tmp_va;
    c->sp    = tmp_va;
    c->x[0]  = xf;
    c->x[1]  = tmp_va;
    c->x[8]  = tmp_va;
    c->x[30] = 0x01044d54ull;
    guest_call(c, vfn_188);

    // Exact f_1044d00:749..773: write 48B matrix to model1, reload model_post = [mc+0x8a8] for scale & calcMtx
    le_st8(m + m1_32 + 0x280u, (uint8_t)(le_ld8(m + m1_32 + 0x280u) | 1u));
    memcpy(m + m1_32 + 0x238u, m + tmp_mtx, 48u);
    uint64_t model_post = le_ld64(m + mc32 + 0x8a8u);
    c->sp = saved_sp;
    if (model_post != 0ull && perf_va_ok(model_post, 0x284ull)) {
        uint32_t mp32 = (uint32_t)model_post;
        le_st8(m + mp32 + 0x280u, (uint8_t)(le_ld8(m + mp32 + 0x280u) | 1u));
        memcpy(m + mp32 + 0x268u, m + xf32 + 0x2a0u, 12u);
        bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model_post, mc);
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
        c->x[0]  = model_post;
        c->x[1]  = 7ull;
        c->x[30] = 0x01044db8ull;
        hle_game_02ab7c60(c);
        c->x[30] = saved_lr;
        if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
        if (clear_dirty) perf_msync_post_clear_dirty(m, mp32);
    } else {
        c->x[30] = saved_lr;
    }
    return true;
}

static void perf_msync_call_orig_fallback(Cpu *c, uint64_t model, uint64_t mc) {
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_MODEL_SYNC_TRANSFORM);
    if (!orig) return;
    bool inhibit_stagger = (c->mem != NULL && mc != 0ull) &&
                           acnh_perf_model_forbids_skel_stagger(c->mem, model, mc);
    if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
    orig(c);
    if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
}

ACNH_HOT void hle_perf_model_sync_transform(Cpu *c) {
    perf_ensure_init();
    s_last_msync_t1_static_mc[perf_core_idx() & 3u] = 0u;

    uint64_t mc = c->x[0];
    uint64_t xf = c->x[1];
    // Wave W4.8 Opt 4: Pause main-view (mc+0x8b0 == 0) msync during opaque 2D overlays (keeps UI previews 30 Hz!)
    if ((acnh_perf_fast_flags() & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u &&
        s_cfg.enabled && s_cfg.gate_model_sync &&
        c->mem != NULL && mc != 0ull && perf_va_ok(mc, 0x8b4ull) &&
        le_ld32(c->mem + (uint32_t)mc + 0x8b0u) == 0u) {
        uint32_t mc32 = (uint32_t)mc;
        uint32_t cid  = perf_core_idx() & 3u;
        s_last_msync_t1_static_mc[cid] = mc32;
        s_last_msync_t1_static_ep[cid] = perf_heap_destroy_epoch_relaxed();
        perf_record_mc_skipped(mc32, perf_cur_frame());
        s_stats.msync_skips++;
        return;
    }
    if (!s_cfg.enabled || !s_cfg.gate_model_sync ||
        s_st.warmup_remaining > 0u ||
        !(s_st.last_frame_draws >= 250u || perf_interior_pressure(0.45f) ||
          acnh_perf_indoor_pressure_active()) ||
        perf_cam_cut_active() ||
        c->mem == NULL || mc == 0ull || xf == 0ull ||
        !perf_va_ok(mc, 0x8b0ull) || !perf_va_ok(xf, 0x2d0ull)) {
        s_stats.msync_runs++;
        if (!perf_msync_try_native_f1044d00(c, mc, xf, false)) {
            perf_msync_call_orig_fallback(c, 0ull, mc);
        }
        return;
    }

    uint8_t *m     = c->mem;
    uint32_t mc32  = (uint32_t)mc;
    uint32_t xf32  = (uint32_t)xf;
    uint64_t model = le_ld64(m + mc32 + 0x8a8u);
    if (model == 0ull || !perf_va_ok(model, 0x284ull)) {
        s_stats.msync_runs++;
        if (!perf_msync_try_native_f1044d00(c, mc, xf, false)) {
            perf_msync_call_orig_fallback(c, 0ull, mc);
        }
        return;
    }

    uint64_t xf_vtbl = le_ld64(m + xf32);
    if (!perf_va_ok(xf_vtbl, 0x198ull)) {
        s_stats.msync_runs++;
        perf_msync_call_orig_fallback(c, model, mc);
        return;
    }
    uint64_t vfn_188 = le_ld64(m + (uint32_t)xf_vtbl + 0x188u);
    uint64_t vfn_190 = le_ld64(m + (uint32_t)xf_vtbl + 0x190u);
    if (vfn_190 != 0x010262f0ull) {
        s_stats.msync_runs++;
        if (!perf_msync_try_native_f1044d00(c, mc, xf, false)) {
            perf_msync_call_orig_fallback(c, model, mc);
        }
        return;
    }

    uint32_t   model32   = (uint32_t)model;
    uint32_t   cur_frame = perf_cur_frame();
    uint32_t   cut_ep    = 0u;
    MsyncEntry snap;
    bool found  = perf_msync_snapshot(mc32, cur_frame, &cut_ep, &snap);
    bool warmed = (found && snap.xf_va == xf32 && snap.model_va == model32 &&
                   ((cur_frame - snap.first_frame) >= 8u) &&
                   ((cur_frame - snap.first_frame) <= 0x80000000u));

    int bf_rc = warmed ? perf_msync_bug_fish_offscreen_skip(m, mc32, xf32, model32, cur_frame) : 0;
    if (bf_rc > 0) {
        return;
    }
    if (bf_rc == 0 && warmed &&
        perf_msync_stationary_distant_villager_skip(m, mc32, xf32, model32, &snap, cur_frame)) {
        return;
    }

    int pure_kind = perf_msync_vfn188_pure_kind(m, xf32, vfn_188);
    if (bf_rc == 0 && warmed && pure_kind != 0) {
        // Wave I: Zero-call stationary check BEFORE guest_call(vfn_188) for all 10 ARM64-proven pure-xf overrides!
        bool xf_unchanged;
        if (pure_kind == 1) {
            xf_unchanged =
                (le_ld32(m + xf32 + 0x278u) == le_ld32(m + model32 + 0x244u)) &&
                (le_ld32(m + xf32 + 0x27cu) == le_ld32(m + model32 + 0x254u)) &&
                (le_ld32(m + xf32 + 0x280u) == le_ld32(m + model32 + 0x264u)) &&
                (memcmp(m + xf32 + 0x2a0u, m + model32 + 0x268u, 12u) == 0) &&
                (memcmp(m + xf32 + 0x2b0u, snap.rot, 24u) == 0) &&
                (memcmp(m + model32 + 0x274u, snap.scale_sec, 12u) == 0) &&
                (perf_mtx_sig_48(m + model32 + 0x238u) == snap.mtx_sig);
        } else {
            xf_unchanged =
                perf_mtx_is_identity_48(m + model32 + 0x238u) &&
                (memcmp(m + xf32 + 0x2a0u, m + model32 + 0x268u, 12u) == 0) &&
                (memcmp(m + model32 + 0x274u, snap.scale_sec, 12u) == 0);
        }
        bool dirty_clean = ((le_ld8(m + model32 + 0x280u) & 1u) == 0u);
        if (xf_unchanged && dirty_clean &&
            perf_msync_try_skip(m, mc32, xf32, model32, pure_kind, cur_frame)) {
            return;
        }
    }

    if (pure_kind == 1) {
        // Wave J2-D.2: Native C 3x4 TRS matrix build + direct hle_game_02ab7c60(model, 7) on pure_kind == 1
        // misses (moving Player, NPCs, Fish, wind trees), bypassing lifted 0x01044d00 -> vfn_188 -> 0x02ab7c50!
        if (perf_msync_build_pure_mtx34(m, xf32, vfn_188, m + model32 + 0x238u)) {
            perf_t1_static_cache_invalidate(perf_core_idx(), mc32);
            perf_clear_mc_skipped(mc32, cur_frame);
            {
                uint64_t act = le_ld64(m + mc32 + 0x48u);
                if (act != 0ull) perf_clear_mode_a_actor_skipped((uint32_t)act, cur_frame);
            }
            s_stats.msync_runs++;
            memcpy(m + model32 + 0x268u, m + xf32 + 0x2a0u, 12u);
            le_st8(m + model32 + 0x280u, (uint8_t)(le_ld8(m + model32 + 0x280u) | 1u));
            bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model, mc);
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
            uint64_t saved_lr = c->x[30];
            c->x[0]  = model;
            c->x[1]  = 7ull;
            c->x[30] = 0x01044db8ull;
            hle_game_02ab7c60(c);
            c->x[30] = saved_lr;
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
            perf_msync_post_clear_dirty(m, model32);
            uint32_t sig = perf_mtx_sig_48(m + model32 + 0x238u);
            perf_msync_commit(mc32, xf32, model32, cur_frame, cut_ep,
                              m + xf32 + 0x2b0u, m + model32 + 0x274u, sig, false);
            return;
        }
    } else if (pure_kind == 0 && warmed && vfn_188 != 0ull &&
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
                (memcmp(m + model32 + 0x274u, snap.scale_sec, 12u) == 0) &&
                ((le_ld8(m + model32 + 0x280u) & 1u) == 0u);
            if (sub_unchanged && perf_msync_try_skip(m, mc32, xf32, model32, 0, cur_frame)) {
                c->sp = saved_sp;
                return;
            }
        }

        // Not skipped: mirror f_1044d00:3738..3762 and direct-call hle_game_02ab7c60(model, 7)
        // (zero rt_dispatch/guest_call overhead; weak fallback body preserves standalone builds!)
        s_stats.msync_runs++;
        perf_t1_static_cache_invalidate(perf_core_idx(), mc32);
        perf_clear_mc_skipped(mc32, cur_frame);
        {
            uint64_t act = le_ld64(m + mc32 + 0x48u);
            if (act != 0ull) perf_clear_mode_a_actor_skipped((uint32_t)act, cur_frame);
        }
        if (model_post != 0ull && perf_va_ok(model_post, 0x284ull)) {
            uint32_t mp32 = (uint32_t)model_post;
            memcpy(m + mp32 + 0x238u, m + tmp_mtx,        48u);
            memcpy(m + mp32 + 0x268u, m + xf32 + 0x2a0u,  12u);
            le_st8(m + mp32 + 0x280u, (uint8_t)(le_ld8(m + mp32 + 0x280u) | 1u));
            uint64_t saved_lr = c->x[30];
            c->sp    = saved_sp;
            bool inhibit_stagger = acnh_perf_model_forbids_skel_stagger(m, model_post, mc);
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_push();
            c->x[0]  = model_post;
            c->x[1]  = 7ull;
            c->x[30] = 0x01044d68ull;
            hle_game_02ab7c60(c);
            c->x[30] = saved_lr;
            if (inhibit_stagger) acnh_perf_skel_stagger_inhibit_pop();
            perf_msync_post_clear_dirty(m, mp32);
            uint32_t sig = perf_mtx_sig_48(m + mp32 + 0x238u);
            perf_msync_commit(mc32, xf32, mp32, cur_frame, cut_ep,
                              m + xf32 + 0x2b0u, m + mp32 + 0x274u, sig, true);
        } else {
            c->sp = saved_sp;
        }
        return;
    }

    perf_t1_static_cache_invalidate(perf_core_idx(), mc32);
    perf_clear_mc_skipped(mc32, cur_frame);
    {
        uint64_t act = le_ld64(m + mc32 + 0x48u);
        if (act != 0ull) perf_clear_mode_a_actor_skipped((uint32_t)act, cur_frame);
    }
    s_stats.msync_runs++;
    if (!perf_msync_try_native_f1044d00(c, mc, xf, true)) {
        perf_msync_call_orig_fallback(c, model, mc);
        perf_msync_post_clear_dirty(m, model32);
    }

    {
        uint32_t sig = perf_mtx_sig_48(m + model32 + 0x238u);
        perf_msync_commit(mc32, xf32, model32, cur_frame, cut_ep,
                          m + xf32 + 0x2b0u, m + model32 + 0x274u, sig, false);
    }
}

// 7C. Phive Cloth Manager Gate (0x02f5fb80 -> b 0x02f5ec70, sole caller ClothComponent 0x010319d0):
// Disassembly proof (main_p0_003.c:2349..2366, main_p8_012.c:675, main_p8_011.c:36606):
//   - Returns void; args: x0=cloth, x1=model ([ModelComp+0x8a8]), x2=wind, x3=parent, s0=dt.
//   - Audit #4: Shared table protected by perf_bucket_lock(63u) + atomic scene_epoch (NEVER memset
//     from Core 0!) so pending_dt is 100% conserved even when actors migrate across Core 0/1/2!
//   - Lock is released strictly BEFORE calling orig(c) (zero deadlock risk!).
static inline PhiveClothEntry *perf_phive_cloth_slot_locked(uint32_t cloth32, uint32_t ep, bool create) {
    uint32_t mask = ACNH_PHIVE_CLOTH_SLOTS - 1u;
    uint32_t slot = ((cloth32 >> 6) ^ (cloth32 >> 12)) & mask;
    PhiveClothEntry *first_free = NULL;
    for (uint32_t probe = 0u; probe < 8u; probe++) {
        PhiveClothEntry *e = &s_st.phive_cloth[(slot + probe) & mask];
        if (e->epoch == ep && e->cloth_va == cloth32) return e;
        if (first_free == NULL && (e->epoch != ep || e->cloth_va == 0u)) {
            first_free = e;
        }
    }
    if (!create) return NULL;
    return first_free ? first_free : &s_st.phive_cloth[slot];
}

// Resolve owning ModelComponent* for a PhiveCloth gsys::Model* (from per-core hint or
// exact model -> anim_mgr(+0x50) -> mc_cb(+0xc0, vt=0x04022558) -> mc(+0x08, [mc+0x8a8]==model) chain).
static inline uint32_t perf_phive_cloth_resolve_mc(const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    if (mc_hint != 0ull && perf_va_ok(mc_hint, 0x900ull)) {
        uint32_t mc32 = (uint32_t)mc_hint;
        if (model == 0ull || le_ld64(m + mc32 + 0x8a8u) == model) {
            return mc32;
        }
    }
    if (model != 0ull && perf_va_ok(model, 0x58ull)) {
        uint64_t anim_mgr = le_ld64(m + (uint32_t)model + 0x50u);
        if (anim_mgr != 0ull && perf_va_ok(anim_mgr, 0xc8ull)) {
            uint64_t mc_cb = le_ld64(m + (uint32_t)anim_mgr + 0xc0u);
            if (mc_cb != 0ull && perf_va_ok(mc_cb, 0x10ull) &&
                le_ld64(m + (uint32_t)mc_cb) == 0x04022558ull) {
                uint64_t mc = le_ld64(m + (uint32_t)mc_cb + 0x08u);
                if (mc != 0ull && perf_va_ok(mc, 0x900ull) &&
                    le_ld64(m + (uint32_t)mc + 0x8a8u) == model) {
                    return (uint32_t)mc;
                }
            }
        }
    }
    return 0u;
}

// Shield non-main-view (UI preview: CharaMake/Wardrobe/Mirror), engine-proven main-visible,
// Player, PlayerParts*, and shielded UI/Preview/Demo actors from 0x02960c30 skeleton stagger
// while keeping distant off-camera Island Villagers, NpcParts, and unshielded props staggerable.
ACNH_HOT bool acnh_perf_model_forbids_skel_stagger(const uint8_t *m, uint64_t model, uint64_t mc_hint) {
    if (m == NULL) {
        return false;
    }
    uint32_t mc32 = perf_phive_cloth_resolve_mc(m, model, mc_hint);
    if (mc32 == 0u) {
        return false;
    }
    if (le_ld32(m + mc32 + 0x8b0u) != 0u) {
        return true; // Non-main view / UI preview (CharaMake, Wardrobe, Mirror, etc.)
    }
    if ((le_ld32(m + mc32 + 0x8f8u) & 0x200u) != 0u) {
        return true; // Engine-proven main_vis == 1
    }
    uint64_t act = le_ld64(m + mc32 + 0x48u);
    if (act != 0ull && perf_va_ok(act, 0x160ull)) {
        if (perf_is_player_or_parts_actor(m, act)) {
            return true;
        }
        uint32_t pid = le_ld32(m + (uint32_t)act + 0x15cu);
        if (pid < 158u &&
            (k_comp_shield_actor_mask[pid >> 5] & (1u << (pid & 31u))) != 0u &&
            !perf_is_villager_npc_pid(pid) &&
            !(pid >= 126u && pid <= 130u)) {
            return true;
        }
    }
    return false;
}

// Wave N N3b: Check strict stationarity of a cloth actor (and attached parent Player via AttachModelComp)
// so stationary PlayerPartsHair/PlayerPartsTops cloth steps at 10 Hz (conserved 3*dt) with instant wake on move!
static inline bool perf_cloth_actor_stationary(const uint8_t *m, uint32_t mc32, uint64_t act,
                                               const PerfLiveCamSnap *cam) __attribute__((unused));
static inline bool perf_cloth_actor_stationary(const uint8_t *m, uint32_t mc32, uint64_t act,
                                               const PerfLiveCamSnap *cam) {
    if (cam->move_dist >= 0.05f) return false;
    if (act != 0ull && perf_va_ok(act, 0x70ull)) {
        uint64_t xf = le_ld64(m + (uint32_t)act + 0x68u);
        if (xf != 0ull) {
            if (!perf_va_ok(xf, 0x2d0ull)) return false;
            uint32_t xf32 = (uint32_t)xf;
            if (le_ldf32(m + xf32 + 0x290u) != 0.0f || le_ld8(m + xf32 + 0x2c8u) != 0u) {
                return false;
            }
            uint32_t px_b = le_ld32(m + xf32 + 0x278u);
            uint32_t py_b = le_ld32(m + xf32 + 0x27cu);
            uint32_t pz_b = le_ld32(m + xf32 + 0x280u);
            uint32_t qx_b = le_ld32(m + xf32 + 0x284u);
            uint32_t qy_b = le_ld32(m + xf32 + 0x288u);
            uint32_t qz_b = le_ld32(m + xf32 + 0x28cu);
            if ((qx_b | qy_b | qz_b) != 0u &&
                (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                return false;
            }
        }
    }
    if (mc32 != 0u && perf_va_ok((uint64_t)mc32, 0xdd4ull) && le_ld8(m + mc32 + 0xdd0u) != 0u) {
        uint64_t parent_mdl = le_ld64(m + mc32 + 0xdc0u);
        if (parent_mdl != 0ull && perf_va_ok(parent_mdl, 0x268ull)) {
            uint64_t anim_mgr = le_ld64(m + (uint32_t)parent_mdl + 0x50u);
            if (anim_mgr != 0ull && perf_va_ok(anim_mgr, 0xc8ull)) {
                uint64_t mc_cb = le_ld64(m + (uint32_t)anim_mgr + 0xc0u);
                if (mc_cb != 0ull && perf_va_ok(mc_cb, 0x10ull) &&
                    le_ld64(m + (uint32_t)mc_cb) == 0x04022558ull) {
                    uint64_t pmc = le_ld64(m + (uint32_t)mc_cb + 0x08u);
                    if (pmc != 0ull && perf_va_ok(pmc, 0x900ull) &&
                        le_ld64(m + (uint32_t)pmc + 0x8a8u) == parent_mdl) {
                        uint64_t pact = le_ld64(m + (uint32_t)pmc + 0x48u);
                        if (pact != 0ull && perf_va_ok(pact, 0x70ull)) {
                            uint64_t pxf = le_ld64(m + (uint32_t)pact + 0x68u);
                            if (pxf != 0ull) {
                                if (!perf_va_ok(pxf, 0x2d0ull)) return false;
                                uint32_t pxf32 = (uint32_t)pxf;
                                if (le_ldf32(m + pxf32 + 0x290u) != 0.0f ||
                                    le_ld8(m + pxf32 + 0x2c8u) != 0u) {
                                    return false;
                                }
                                uint32_t px_b = le_ld32(m + pxf32 + 0x278u);
                                uint32_t py_b = le_ld32(m + pxf32 + 0x27cu);
                                uint32_t pz_b = le_ld32(m + pxf32 + 0x280u);
                                uint32_t qx_b = le_ld32(m + pxf32 + 0x284u);
                                uint32_t qy_b = le_ld32(m + pxf32 + 0x288u);
                                uint32_t qz_b = le_ld32(m + pxf32 + 0x28cu);
                                if ((qx_b | qy_b | qz_b) != 0u &&
                                    (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                                    return false;
                                }
                                uint32_t pmdl32 = (uint32_t)parent_mdl;
                                uint32_t mx_b = le_ld32(m + pmdl32 + 0x244u);
                                uint32_t my_b = le_ld32(m + pmdl32 + 0x254u);
                                uint32_t mz_b = le_ld32(m + pmdl32 + 0x264u);
                                if ((mx_b | my_b | mz_b) != 0u &&
                                    (px_b != mx_b || py_b != my_b || pz_b != mz_b)) {
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

// Wave Q5 Arch A Rank 4 + Wave T Fix #3: Per-core (ZERO TLS!) 2-bit Havok cloth LOD query/setter
// for t17_cloth.c / t20_cloth2.c (keeps Core 2 worker threads in sync with Core 1!):
//   - 0: Full solver (2x-dt banking or CharaMake/UI preview cloth)
//   - 1: Global 3D scene LOD 1 -> sub=1, iter<=2 (BendLink/BendStiffness stays active; no ear-edge jitter!)
ACNH_HOT uint32_t acnh_perf_get_cloth_lod(uint32_t core_idx) {
    if (core_idx >= ACNH_PERF_CORES) core_idx %= ACNH_PERF_CORES;
    return __atomic_load_n(&s_cloth_lod_core[core_idx], __ATOMIC_RELAXED);
}

ACNH_HOT void acnh_perf_set_cloth_lod(uint32_t core_idx, uint32_t lod) {
    uint32_t idx = (core_idx < ACNH_PERF_CORES) ? core_idx : 0u;
    __atomic_store_n(&s_cloth_lod_core[idx], lod, __ATOMIC_RELAXED);
}

static inline bool perf_cloth_npc_root_stationary(const uint8_t *m, uint32_t mc32, uint64_t act) {
    if (act != 0ull && perf_va_ok(act, 0x70ull)) {
        uint64_t xf = le_ld64(m + (uint32_t)act + 0x68u);
        if (xf != 0ull) {
            if (!perf_va_ok(xf, 0x2d0ull)) return false;
            uint32_t xf32 = (uint32_t)xf;
            if (le_ldf32(m + xf32 + 0x290u) != 0.0f || le_ld8(m + xf32 + 0x2c8u) != 0u ||
                le_ldf32(m + xf32 + 0x2bcu) != 0.0f || le_ldf32(m + xf32 + 0x2c0u) != 0.0f ||
                le_ldf32(m + xf32 + 0x2c4u) != 0.0f) {
                return false;
            }
            uint32_t px_b = le_ld32(m + xf32 + 0x278u);
            uint32_t py_b = le_ld32(m + xf32 + 0x27cu);
            uint32_t pz_b = le_ld32(m + xf32 + 0x280u);
            uint32_t qx_b = le_ld32(m + xf32 + 0x284u);
            uint32_t qy_b = le_ld32(m + xf32 + 0x288u);
            uint32_t qz_b = le_ld32(m + xf32 + 0x28cu);
            if ((qx_b | qy_b | qz_b) != 0u &&
                (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                return false;
            }
        }
    }
    if (mc32 != 0u && perf_va_ok((uint64_t)mc32, 0xdd4ull) && le_ld8(m + mc32 + 0xdd0u) != 0u) {
        uint64_t parent_mdl = le_ld64(m + mc32 + 0xdc0u);
        if (parent_mdl != 0ull && perf_va_ok(parent_mdl, 0x268ull)) {
            uint64_t anim_mgr = le_ld64(m + (uint32_t)parent_mdl + 0x50u);
            if (anim_mgr != 0ull && perf_va_ok(anim_mgr, 0xc8ull)) {
                uint64_t mc_cb = le_ld64(m + (uint32_t)anim_mgr + 0xc0u);
                if (mc_cb != 0ull && perf_va_ok(mc_cb, 0x10ull) &&
                    le_ld64(m + (uint32_t)mc_cb) == 0x04022558ull) {
                    uint64_t pmc = le_ld64(m + (uint32_t)mc_cb + 0x08u);
                    if (pmc != 0ull && perf_va_ok(pmc, 0x900ull) &&
                        le_ld64(m + (uint32_t)pmc + 0x8a8u) == parent_mdl) {
                        uint64_t pact = le_ld64(m + (uint32_t)pmc + 0x48u);
                        if (pact != 0ull && perf_va_ok(pact, 0x70ull)) {
                            // Wave Q6: If parent is Player (vt == 0x040e3578), also verify zero PlayerActor velocity vector!
                            if (perf_va_ok(pact, 0x2c8ull) &&
                                le_ld64(m + (uint32_t)pact) == 0x040e3578ull &&
                                (le_ldf32(m + (uint32_t)pact + 0x2bcu) != 0.0f ||
                                 le_ldf32(m + (uint32_t)pact + 0x2c0u) != 0.0f ||
                                 le_ldf32(m + (uint32_t)pact + 0x2c4u) != 0.0f)) {
                                return false;
                            }
                            uint64_t pxf = le_ld64(m + (uint32_t)pact + 0x68u);
                            if (pxf != 0ull) {
                                if (!perf_va_ok(pxf, 0x2d0ull)) return false;
                                uint32_t pxf32 = (uint32_t)pxf;
                                if (le_ldf32(m + pxf32 + 0x290u) != 0.0f ||
                                    le_ld8(m + pxf32 + 0x2c8u) != 0u ||
                                    le_ldf32(m + pxf32 + 0x2bcu) != 0.0f ||
                                    le_ldf32(m + pxf32 + 0x2c0u) != 0.0f ||
                                    le_ldf32(m + pxf32 + 0x2c4u) != 0.0f) {
                                    return false;
                                }
                                uint32_t px_b = le_ld32(m + pxf32 + 0x278u);
                                uint32_t py_b = le_ld32(m + pxf32 + 0x27cu);
                                uint32_t pz_b = le_ld32(m + pxf32 + 0x280u);
                                uint32_t qx_b = le_ld32(m + pxf32 + 0x284u);
                                uint32_t qy_b = le_ld32(m + pxf32 + 0x288u);
                                uint32_t qz_b = le_ld32(m + pxf32 + 0x28cu);
                                if ((qx_b | qy_b | qz_b) != 0u &&
                                    (px_b != qx_b || py_b != qy_b || pz_b != qz_b)) {
                                    return false;
                                }
                                uint32_t pmdl32 = (uint32_t)parent_mdl;
                                uint32_t mx_b = le_ld32(m + pmdl32 + 0x244u);
                                uint32_t my_b = le_ld32(m + pmdl32 + 0x254u);
                                uint32_t mz_b = le_ld32(m + pmdl32 + 0x264u);
                                if ((mx_b | my_b | mz_b) != 0u &&
                                    (px_b != mx_b || py_b != my_b || pz_b != mz_b)) {
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

typedef struct PerfClothPolicy {
    uint32_t cadence;
    bool     offscreen_pause;
    uint32_t stationary_cadence;      // Wave Q8: 0=off, 2=15Hz (<=8u NPC / PlayerParts), 3=10Hz (>8u NPC); ZERO pending_dt!
    bool     stationary_use_eps;      // Wave Q8: true=0.002f element-wise eps (NPC), false=exact memcmp (PlayerParts)
    bool     player_reproject_15hz;   // Wave Q9-2C/Q15: 15 Hz Havok sim w/ 30 Hz rigid root-bone reprojection!
    bool     player_reproject_no_bank;// Wave Q15: Under gov >= 3, step at exact 1/30s (cloth_lod=1: 1 substep, <=2 iters) w/ ZERO Verlet dt^2 banking!
    bool     npc_rigid_reproject;     // Wave Q10.5/Q14.2: Distant visible NPC/prop cloth uses 30 Hz rigid root-bone reproject (zero Havok solve!)
    uint32_t npc_rigid_mask;          // Wave Q14.2 Cut #3: 3u (7.5 Hz) or 7u (3.75 Hz for >14u NPC/prop cloth on gov >= 3)
    bool     npc_far_160;             // Wave Q11 Cut #11b: Very far (>=160u) visible non-player NPC cloth -> 100% rigid reproject (or pause if unavailable)
    bool     q16_rigid_always;        // Wave Q16 A#2: Dense outdoor Island gov>=3 !ev !cam_cut PlayerParts & ALL NPCs -> 100% 30 Hz rigid root-bone reproject (0 Havok solves; falls back cleanly if !can_reproject!)
    bool     q16_fallback_stat_15hz;  // E10 Hole A: Stationary (mtx_same) <=12u non-Player !can_reproject conserved-dt 15 Hz fallback
    bool     lod_eligible;            // Wave Q5/Q8: active cloth LOD tier eligibility (all 3D scenes!)
    uint32_t actor_kind;              // 0=other, 1=Player/PlayerParts, 2=NPC/NpcParts
    uint32_t mc32;                    // Resolved owning ModelComponent VA (for parent_mdl scale validation)
    float    dist_at_sq;
    bool     has_pos;                 // True when world pos resolved (model+0x244 or Transform/parent_mdl fallback)
    bool     has_mtx;                 // True ONLY when model+0x238..0x267 has live non-zero translation
    float    cur_mtx[12];
} PerfClothPolicy;

static inline bool perf_cloth_mtx_within_eps(const float a[12], const float b[12], float eps) {
    for (uint32_t i = 0u; i < 12u; i++) {
        float d = fabsf(a[i] - b[i]);
        if (!isfinite(d) || d > eps) {
            return false;
        }
    }
    return true;
}

static inline bool perf_cloth_mtx_match(const PhiveClothEntry *e, const PerfClothPolicy *pol) {
    if (!pol->has_mtx || !e->has_last_state) return false;
    if (pol->stationary_use_eps) {
        return perf_cloth_mtx_within_eps(e->last_mtx, pol->cur_mtx, 0.002f);
    }
    return (memcmp(e->last_mtx, pol->cur_mtx, sizeof e->last_mtx) == 0);
}

static inline bool perf_phive_cloth_has_partial_fade(const uint8_t *m, uint32_t cloth32) {
    if (m == NULL || cloth32 == 0u || !perf_va_ok((uint64_t)cloth32, 0x20ull)) return false;
    int32_t cnt = (int32_t)le_ld32(m + cloth32 + 0x10u);
    if (cnt < 1 || cnt > 16) return false;
    uint32_t arr = le_ld32(m + cloth32 + 0x18u);
    if (arr == 0u || !perf_va_ok((uint64_t)arr, (uint64_t)(uint32_t)cnt * 72ull)) return false;
    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t elem  = arr + i * 72u;
        uint32_t flags = le_ld32(m + elem + 24u);
        if ((flags & 8u) != 0u || (flags & 3u) == 0u || (flags & (1u << 10)) != 0u) continue;
        if (le_ld32(m + elem + 32u) == 0u) continue;
        uint32_t blend_u = le_ld32(m + elem + 28u);
        if ((blend_u & 0x7fffffffu) != 0u && blend_u != 0x3f800000u) {
            return true;
        }
    }
    return false;
}

// Shared PhiveCloth cadence, LOD & strict off-screen pause policy (used by hle_perf_phive_cloth_calc,
// acnh_perf_will_skip_phive_cloth, and acnh_perf_try_skip_phive_cloth_fast so all 3 match 100%!).
static void perf_phive_cloth_eval_policy(const uint8_t *m, uint32_t cloth32, uint64_t model,
                                         uint64_t mc_hint, float incoming_dt,
                                         PerfClothPolicy *pol) {
    memset(pol, 0, sizeof *pol);
    pol->cadence        = 1u;
    pol->npc_rigid_mask = 3u;

    bool gate_active = (s_cfg.enabled && s_cfg.gate_phive_cloth);
    if (!gate_active || s_st.warmup_remaining > 0u || cloth32 == 0u || m == NULL) {
        return;
    }

    uint32_t pf    = acnh_perf_fast_flags();
    bool opaque_2d = (pf & ACNH_PF_OPAQUE_2D_OVERLAY) != 0u;
    if (opaque_2d) {
        if (!perf_cam_cut_active() &&
            isfinite(incoming_dt) && incoming_dt > 0.0f &&
            incoming_dt <= (1.0f / 30.0f + 1e-6f)) {
            uint32_t mc32_2d = perf_phive_cloth_resolve_mc(m, model, mc_hint);
            pol->mc32 = mc32_2d;
            if (mc32_2d != 0u && perf_va_ok((uint64_t)mc32_2d, 0x8b4ull) &&
                le_ld32(m + mc32_2d + 0x8b0u) != 0u) {
                pol->lod_eligible = false; // Full stock solver for close-up UI preview cloth
                return;
            }
            // Wave W4.8 Opt 4: Pause main-view cloth cleanly while opaque 2D overlay covers 3D world;
            // wake clamps eff_dt = 1/30s (ZERO skirt collapse / Verlet explosion!).
            pol->offscreen_pause = true;
        }
        return;
    }

    PerfLiveCamSnap cam;
    memset(&cam, 0, sizeof cam);
    bool has_cam       = perf_read_live_camera(&cam);
    bool cam_cut       = has_cam && (cam.cut_cooldown > 0u);
    bool dense_latched = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    bool dense_draws   = __atomic_load_n(&s_st.dense_draws_latched,  __ATOMIC_RELAXED);
    bool prop_dense    = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    bool indoor_pres   = (pf & ACNH_PF_INDOOR_PRESSURE) != 0u;
    uint32_t gov_lvl   = acnh_perf_cpu_gov_level();
    bool cloth_pressure_ok = (((perf_effective_draws() >= 350u || dense_latched) &&
                               (s_st.pressure >= 0.45f || (dense_latched && gov_lvl >= 2u))) ||
                              perf_interior_pressure(0.60f) ||
                              indoor_pres);
    bool cloth_3d_ok = (s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold) ||
                       dense_draws || prop_dense || dense_latched || indoor_pres;
    if (cam_cut ||
        (!cloth_pressure_ok && !cloth_3d_ok) ||
        !isfinite(incoming_dt) || incoming_dt <= 0.0f ||
        incoming_dt > (1.0f / 30.0f + 1e-6f)) {
        return;
    }
    // Wave Q8 Rank 2.3: Enable Cloth LOD 1 globally on ALL 3D scenes (incl. CharaMake, Airport,
    // and walking Player; exact 1/30s dt -> zero detachment!), even at origin (0,0,0) in CharaMake!
    pol->lod_eligible = true;

    if (!has_cam || !perf_va_ok(model, 0x268ull)) {
        return;
    }

    // Resolve owning ModelComponent & Actor first so BoneCopyModelComponent (0x010345a0) /
    // AttachModelComponent (0x017cbe60) parts whose child gsys::Model+0x244..0x264 stays (0,0,0)
    // still resolve their live world position from TransformComponent (+0x278..+0x280) or parent_mdl!
    uint32_t mc32 = perf_phive_cloth_resolve_mc(m, model, mc_hint);
    pol->mc32 = mc32;
    if (mc32 != 0u && perf_va_ok((uint64_t)mc32, 0x8b4ull) &&
        le_ld32(m + mc32 + 0x8b0u) != 0u) {
        pol->lod_eligible = false; // Full stock solver for close-up UI preview cloth
        return;
    }
    uint64_t act = 0ull;
    if (mc32 != 0u) {
        act = le_ld64(m + mc32 + 0x48u);
    }

    uint32_t m32 = (uint32_t)model;
    float mx = le_ldf32(m + m32 + 0x244u);
    float my = le_ldf32(m + m32 + 0x254u);
    float mz = le_ldf32(m + m32 + 0x264u);
    bool model_pos_ok = isfinite(mx) && isfinite(my) && isfinite(mz) &&
                        (fabsf(mx) + fabsf(my) + fabsf(mz) > 1e-3f);
    if (model_pos_ok) {
        // Endian-safe decode of 12 LE floats from guest model+0x238..+0x267 (PPC32 Big-Endian safe!)
        for (uint32_t i = 0u; i < 12u; i++) {
            pol->cur_mtx[i] = le_ldf32(m + m32 + 0x238u + (i << 2));
        }
        pol->has_mtx = true;
        pol->has_pos = true;
    } else {
        // Wave Q15: Fallback to Actor->TransformComponent (+0x278/27c/280, written by 0x010345a0)
        // or AttachModelComponent parent_mdl (+0x244/254/264). Keep has_mtx=false so stationary_cadence
        // never treats an un-updated child model+0x238 matrix as stationary!
        bool fb_ok = false;
        if (act != 0ull && perf_va_ok(act, 0x70ull)) {
            uint64_t xf = le_ld64(m + (uint32_t)act + 0x68u);
            if (xf != 0ull && perf_va_ok(xf, 0x284ull)) {
                uint32_t xf32 = (uint32_t)xf;
                float tx = le_ldf32(m + xf32 + 0x278u);
                float ty = le_ldf32(m + xf32 + 0x27cu);
                float tz = le_ldf32(m + xf32 + 0x280u);
                if (isfinite(tx) && isfinite(ty) && isfinite(tz) &&
                    fabsf(tx) < 1e6f && fabsf(ty) < 1e6f && fabsf(tz) < 1e6f &&
                    (fabsf(tx) + fabsf(ty) + fabsf(tz) > 1e-3f)) {
                    mx = tx; my = ty; mz = tz;
                    fb_ok = true;
                }
            }
        }
        if (!fb_ok && mc32 != 0u && perf_va_ok((uint64_t)mc32, 8ull)) {
            uint64_t mc_vt = le_ld64(m + mc32);
            if (perf_va_ok(mc_vt, 0x1c8ull) &&
                le_ld64(m + (uint32_t)mc_vt + 0x1c0u) == 0x017cbe60ull &&
                perf_va_ok((uint64_t)mc32, 0xdc8ull)) {
                uint64_t pmdl = le_ld64(m + mc32 + 0xdc0u);
                if (pmdl != 0ull && perf_va_ok(pmdl, 0x268ull)) {
                    uint32_t p32 = (uint32_t)pmdl;
                    float px = le_ldf32(m + p32 + 0x244u);
                    float py = le_ldf32(m + p32 + 0x254u);
                    float pz = le_ldf32(m + p32 + 0x264u);
                    if (isfinite(px) && isfinite(py) && isfinite(pz) &&
                        fabsf(px) < 1e6f && fabsf(py) < 1e6f && fabsf(pz) < 1e6f &&
                        (fabsf(px) + fabsf(py) + fabsf(pz) > 1e-3f)) {
                        mx = px; my = py; mz = pz;
                        fb_ok = true;
                    }
                }
            }
        }
        if (!fb_ok) {
            return; // True origin (e.g. CharaMake at 0,0,0) -> preserve LOD 1 only!
        }
        pol->has_pos = true;
    }

    float dx = mx - cam.at_x;
    float dy = my - cam.at_y;
    float dz = mz - cam.at_z;
    float dist_at_sq = dx * dx + dy * dy + dz * dz;
    float vx = cam.r0[0] * mx + cam.r0[1] * my + cam.r0[2] * mz + cam.r0[3];
    float nz = -(cam.r2[0] * mx + cam.r2[1] * my + cam.r2[2] * mz + cam.r2[3]);
    if (!isfinite(dist_at_sq) || !isfinite(vx) || !isfinite(nz)) {
        return;
    }
    pol->dist_at_sq = dist_at_sq;

    // Wave L WL-P23-2b + Wave Q4 Arch 2 Rank 8 + Wave Q5 Arch A Rank 4 + Wave Q8 Rank 2.3:
    // Resolve owning actor for off-screen pause Player shield, NpcParts (pid 126..130 / vt 0x040dd428)
    // ev=1 off-screen pause, and Havok cloth LOD tier (1/2).
    bool is_player       = false;
    bool is_player_parts = false;
    bool is_npc_actor    = false;
    if (act != 0ull && perf_va_ok(act, 0x160ull)) {
        uint32_t pid = le_ld32(m + (uint32_t)act + 0x15cu);
        uint64_t vt  = le_ld64(m + (uint32_t)act);
        if (pid == 1u || vt == 0x040e3578ull) {
            is_player = true;
        } else if ((pid >= 101u && pid <= 125u) ||
                   vt == 0x040e6488ull || vt == 0x040e6920ull) {
            is_player_parts = true; // PlayerPartsHair (124/040e6488), PlayerPartsTops (116/040e6920), etc.
        } else if (vt == 0x040d58a0ull || perf_is_villager_npc_pid(pid) ||
                   (pid >= 126u && pid <= 130u) || vt == 0x040dd428ull) {
            is_npc_actor = true;    // NpcActor + NpcParts (126..130 / NpcPartsTops 0x040dd428)
        }
    }
    pol->actor_kind = (is_player || is_player_parts) ? 1u : (is_npc_actor ? 2u : 0u);

    float nz_pos = (nz > 0.0f) ? nz : 0.0f;
    bool in_ev          = perf_in_event_cutscene(m);
    pf                  = acnh_perf_fast_flags(); // Reload after possible mid-frame EventFlow sync
    bool outdoor_dlg_ev = in_ev && ((pf & ACNH_PF_OUTDOOR_DLG_EV) != 0u);
    bool strict_off_cam = (nz < -12.0f) || (fabsf(vx) > 0.85f * nz_pos + 16.0f);
    uint32_t vis_mask   = ((pf & ACNH_PF_CLEAN_SHD_OFF) != 0u) ? 0x200u : 0x600u;
    bool mc_culled      = (mc32 != 0u && (le_ld32(m + mc32 + 0x8f8u) & vis_mask) == 0u);
    bool mc_culled_both = (mc32 != 0u && (le_ld32(m + mc32 + 0x8f8u) & 0x600u) == 0u);
    bool mc_not_main    = (mc32 != 0u && (le_ld32(m + mc32 + 0x8f8u) & 0x200u) == 0u);
    bool far_non_player = (!(is_player || is_player_parts) && dist_at_sq >= 25600.0f); // dist >= 160.0u
    if (mc_culled &&
        dist_at_sq > 400.0f &&
        !(is_player || is_player_parts)) {
        if (is_npc_actor && strict_off_cam) {
            pol->offscreen_pause = true;
            return;
        }
        if (cloth_pressure_ok && (!in_ev || outdoor_dlg_ev)) {
            pol->offscreen_pause = true;
            return;
        }
    }
    // Wave W5.6: Skip invisible do_root_reproject on non-player NPCs at dist > 28.0u (784.0f)
    // whose model was already culled in BOTH main & shadow passes ((mc_flags & 0x600u) == 0u ->
    // zero pixels rendered anywhere!). Keeps 100% 30 Hz do_root_reproject for Player, PlayerParts,
    // UI previews (returned early at mc+0x8b0!=0), and every visible (0x200) or shadow-casting (0x400) NPC!
    if (is_npc_actor && !(is_player || is_player_parts) &&
        mc_culled_both && dist_at_sq > 784.0f) {
        pol->offscreen_pause = true;
        return;
    }
    // Wave Q11 Cut #11b + Wave W4.8 Opt 2: Gate distant (>= 160u) or strictly off-camera non-main-visible
    // non-player PhiveCloth cleanly (incl. outdoor_dlg_ev; Player, PlayerParts & <=20u talking NPC stay shielded!).
    if (!(is_player || is_player_parts) && cloth_pressure_ok && (!in_ev || outdoor_dlg_ev)) {
        if (is_npc_actor && strict_off_cam && mc_not_main && dist_at_sq > 400.0f) {
            pol->offscreen_pause = true;
            return;
        }
        if (far_non_player && (strict_off_cam || mc_not_main || !is_npc_actor)) {
            pol->offscreen_pause = true;
            return;
        }
    }
    if (!cloth_pressure_ok) {
        return;
    }

    // Wave Q16 A#2 + Wave R1 B1 + Wave R2 C3 + Wave W4.8 Opt 3 T1-6:
    // Active on dense outdoor Island (gov>=3, prop_dense && dense_latched, !cam_cut) OR Indoor Tent Pressure!
    // NEVER active in CharaMake, Airport, light Interiors, cam cuts, or when q16_rigid_cloth=0!
    bool q16_rigid_active = s_cfg.q16_rigid_cloth &&
                            !cam_cut &&
                            ((gov_lvl >= 3u && prop_dense && dense_latched) || indoor_pres);
    bool real_wiiu_c3     = (perf_is_real_wiiu_policy() && q16_rigid_active) ||
                            (indoor_pres && s_cfg.q16_rigid_cloth && !cam_cut);

    bool off_cam       = (nz < -12.0f) || (fabsf(vx) > 0.85f * nz + 16.0f);
    // Wave W.6 Rank #4: For off-screen ((mc_flags & 0x200u) == 0u && dist > 24u) non-Player cloth,
    // treat as off-cam so !can_reproject falls back to conserved-dt cadence (3-5 Hz) instead of
    // running 30 Hz Havok (keeping visible NPCs, Player, PlayerParts, and UI previews 100% shielded!).
    bool treat_off_cam = off_cam ||
                         (mc_not_main && dist_at_sq > 576.0f &&
                          !(is_player || is_player_parts) &&
                          (!in_ev || outdoor_dlg_ev));
    if (!treat_off_cam) {
        pol->cadence = 1u;
        if ((is_npc_actor || is_player_parts) && !is_player &&
            ((dense_latched && gov_lvl >= 2u) || indoor_pres) &&
            perf_cloth_npc_root_stationary(m, mc32, act)) {
            if (is_npc_actor) {
                pol->stationary_cadence = (dist_at_sq > 64.0f) ? 3u : 2u; // > 8u: 10 Hz, <= 8u: 15 Hz
                pol->stationary_use_eps = true;                           // 0.002f max-abs epsilon
            } else {
                pol->stationary_cadence = 2u;                             // PlayerParts settled: 15 Hz
                pol->stationary_use_eps = false;                          // bit-exact wake on turn/walk
            }
        }
        if (q16_rigid_active &&
            (is_player_parts || is_npc_actor || (real_wiiu_c3 && pol->actor_kind == 0u)) &&
            !is_player) {
            pol->q16_rigid_always = true;
            // E10 Hole A: When !can_reproject on non-Player cloth (is_npc_actor / actor_kind == 0,
            // excluding partial blend fades), fall back cleanly to conserved-dt 15 Hz (>12u or
            // stationary mtx_same) / 10 Hz (>24u) instead of leaking to 30 Hz Havok, while strictly
            // keeping cloth_lod = 1 (NEVER cloth_lod = 2!).
            if ((is_npc_actor || pol->actor_kind == 0u) &&
                !perf_phive_cloth_has_partial_fade(m, cloth32)) {
                if (dist_at_sq > 576.0f) {
                    pol->cadence = 3u;
                } else if (dist_at_sq > 144.0f) {
                    pol->cadence = 2u;
                } else {
                    pol->q16_fallback_stat_15hz = true;
                }
            }
            if (is_npc_actor && far_non_player && !in_ev) {
                pol->npc_far_160 = true;
            }
            return;
        }
        if (is_player && (real_wiiu_c3 || indoor_pres)) {
            // Wave R2 C3 + Wave W4.8 Opt 3 T1-6 + E10 Hole B:
            // Moving Player body cloth runs 15 Hz non-banked 1/30s (cloth_lod=1: 1 substep, <=2 iters)
            // + 30 Hz unity-scale root-bone reprojection on odd frames!
            // Strictly stationary Player (bit-exact mtx_same && idle_solves >= 4 && can_reproject)
            // uses 30 Hz do_root_reproject on 3/4 frames (cadence = 4u -> 7.5 Hz Havok) with instant
            // 15 Hz wake on any transform change!
            if (perf_cloth_npc_root_stationary(m, mc32, act)) {
                pol->stationary_cadence = 4u;
                pol->stationary_use_eps = false;
            }
            pol->player_reproject_15hz    = true;
            pol->player_reproject_no_bank = true;
            return;
        }
        float npc_reproj_dist_sq = (gov_lvl >= 3u && prop_dense) ? 36.0f : 144.0f;
        if (is_player_parts && !is_player &&
            (indoor_pres || (dense_latched && (gov_lvl >= 2u || s_st.pressure >= 0.50f)))) {
            pol->player_reproject_15hz    = true;
            pol->player_reproject_no_bank = (gov_lvl >= 3u || indoor_pres);
        } else if (is_npc_actor && !is_player && !is_player_parts &&
                   dist_at_sq > npc_reproj_dist_sq && dense_latched &&
                   (gov_lvl >= 2u || s_st.pressure >= 0.50f)) {
            pol->npc_rigid_reproject = true;
            pol->npc_rigid_mask      = (gov_lvl >= 3u && prop_dense && dist_at_sq > 196.0f) ? 7u : 3u;
            if (far_non_player && !in_ev) {
                pol->npc_far_160 = true;
            }
        } else if (gov_lvl >= 3u && dense_latched && prop_dense && pol->actor_kind == 0u) {
            if (dist_at_sq > 196.0f) {
                pol->npc_rigid_reproject = true;
                pol->npc_rigid_mask      = 7u;
            } else {
                pol->player_reproject_15hz    = true;
                pol->player_reproject_no_bank = true;
            }
        } else if ((indoor_pres || (gov_lvl >= 3u && dense_latched && cam.move_dist < 0.80f)) && is_npc_actor) {
            pol->player_reproject_15hz    = true;
            pol->player_reproject_no_bank = true;
        }
        return;
    }
    if (q16_rigid_active &&
        (is_player_parts || is_npc_actor || (real_wiiu_c3 && pol->actor_kind == 0u)) &&
        !is_player) {
        // Off-cam non-paused (e.g. shadow-only or <=20u behind cam) NPC/PlayerParts/props:
        // prefer 30 Hz rigid reproject when can_reproject (0 Havok solves); fall back to off-cam cadence if !can_reproject!
        pol->q16_rigid_always = true;
    }
    if (is_player || is_player_parts) {
        return;
    }
    if ((gov_lvl >= 2u || s_st.pressure >= 0.75f) && dense_latched && prop_dense) {
        uint32_t gov = gov_lvl;
        if (dist_at_sq > 2025.0f && gov >= 2u) {
            pol->cadence = (gov >= 3u) ? 10u : 8u;
        } else {
            pol->cadence = 6u;
        }
    } else {
        if (dist_at_sq > 3025.0f) {
            pol->cadence = 5u; // Very far off-camera (> 55u): 6 Hz
        } else {
            pol->cadence = 3u; // Off-camera (<= 55u): 10 Hz
        }
    }
}

ACNH_HOT void acnh_perf_set_phive_cloth_mc_hint(uint32_t mc_va) {
    uint32_t cid = perf_core_idx() & 3u;
    s_phive_cloth_mc_hint[cid]    = mc_va;
    s_phive_cloth_mc_hint_ep[cid] = perf_heap_destroy_epoch_relaxed();
}

// Wave Q13: Verify gsys::Model has unity total scale (scale1*scale2 == 1 and unit world 3x3 column norms)
// so coupled-cloth 0x02f614b0 outputs exact Identity -> 0x02f5fa00(flag_w2=1) (do_pmat==0) is 100% bit-exact!
static inline bool perf_model_has_unity_scale(const uint8_t *m, uint64_t mdl_va) {
    if (mdl_va == 0ull || !perf_va_ok(mdl_va, 0x280ull)) return false;
    uint32_t m32 = (uint32_t)mdl_va;
    for (uint32_t i = 0u; i < 3u; i++) {
        float s1 = le_ldf32(m + m32 + 0x268u + (i << 2));
        float s2 = le_ldf32(m + m32 + 0x274u + (i << 2));
        float st = s1 * s2;
        if (!isfinite(s1) || !isfinite(s2) || !isfinite(st) || fabsf(st - 1.0f) > 1e-3f) {
            return false;
        }
    }
    for (uint32_t col = 0u; col < 3u; col++) {
        float c0 = le_ldf32(m + m32 + 0x238u + (col << 2));
        float c1 = le_ldf32(m + m32 + 0x248u + (col << 2));
        float c2 = le_ldf32(m + m32 + 0x258u + (col << 2));
        float lsq = c0 * c0 + c1 * c1 + c2 * c2;
        if (!isfinite(lsq) || fabsf(lsq - 1.0f) > 2.5e-3f) {
            return false;
        }
    }
    return true;
}

// Wave Q15: Inspect root bone 0 of a gsys::Model* directly via ModelUnitNW::getBoneWorldMtx (0x02ad78f0),
// matching the EXACT matrix read by 0x02f614b0 (t20_cloth2.c:6084-6126 -> 0x02f63040)!
// Returns: +1 = proven unity scale (0x02f63040 == 0), -1 = proven non-unity (MUST reject!), 0 = unavailable.
static inline int perf_model_root_bone0_unity(const uint8_t *m, uint64_t mdl_va) {
    if (mdl_va == 0ull || !perf_va_ok(mdl_va, 0x40ull)) return 0;
    uint64_t u_arr = le_ld64(m + (uint32_t)mdl_va + 0x38u);
    if (u_arr == 0ull || !perf_va_ok(u_arr, 8ull)) return 0;
    uint64_t u_ent = le_ld64(m + (uint32_t)u_arr);
    if (u_ent == 0ull || !perf_va_ok(u_ent, 8ull)) return 0;
    uint64_t unit = le_ld64(m + (uint32_t)u_ent);
    if (unit == 0ull || !perf_va_ok(unit, 0x118ull)) return 0;
    uint64_t u_vt = le_ld64(m + (uint32_t)unit);
    if (u_vt == 0ull || !perf_va_ok(u_vt, 0x78ull)) return 0;
    if (le_ld64(m + (uint32_t)u_vt + 0x70u) != 0x02ad78f0ull) return 0;
    uint64_t skel = le_ld64(m + (uint32_t)unit + 0x110u);
    if (skel == 0ull || !perf_va_ok(skel, 0x28ull)) return 0;
    uint64_t mtx = le_ld64(m + (uint32_t)skel + 0x20u);
    if (mtx == 0ull || !perf_va_ok(mtx, 0x30ull)) return 0;
    uint32_t m32 = (uint32_t)mtx;
    for (uint32_t col = 0u; col < 3u; col++) {
        uint32_t off = col << 4;
        float c0 = le_ldf32(m + m32 + off + 0u);
        float c1 = le_ldf32(m + m32 + off + 4u);
        float c2 = le_ldf32(m + m32 + off + 8u);
        float lsq = c0 * c0 + c1 * c1 + c2 * c2;
        if (!isfinite(lsq) || fabsf(lsq - 1.0f) > 2.5e-3f) {
            return -1;
        }
    }
    return 1;
}

static inline int perf_cloth_check_bone0_unity(const uint8_t *m, uint64_t cloth_va, uint64_t *out_mdl) {
    if (out_mdl) *out_mdl = 0ull;
    if (cloth_va == 0ull || !perf_va_ok(cloth_va, 0x58ull)) return 0;
    uint64_t x22 = le_ld64(m + (uint32_t)cloth_va + 0x50u);
    if (x22 == 0ull || !perf_va_ok(x22, 0x30ull)) return 0;
    uint64_t mdl = le_ld64(m + (uint32_t)x22 + 0x28u);
    if (out_mdl) *out_mdl = mdl;
    return perf_model_root_bone0_unity(m, mdl);
}

// Wave Q9-2C + Wave Q13 + Wave Q14 Rank 1 + Wave Q15: Verify a PhiveCloth object has valid skeleton +
// populated invertible root-bone matrices (R_N saved by 0x02f5fe70) + unity scale + step_cnt>=4 +
// blend in {0.0f (animation-only skip via hle_game_02f5fa00_reproject), 1.0f (rigid reprojection)}
// (strictly rejecting (0,1) fade transitions!) so skipped frames have ZERO hair/shirt detachment,
// ZERO fade popping, and ZERO scale mismatch!
static bool perf_phive_cloth_can_root_reproject_ex(const uint8_t *m, uint32_t cloth32,
                                                   uint64_t model, uint64_t parent_cloth,
                                                   bool parent_known, uint32_t mc32,
                                                   uint64_t sp, bool check_sp,
                                                   bool *out_need_fa00,
                                                   bool *out_has_world_off) {
    if (out_need_fa00)     *out_need_fa00     = true;
    if (out_has_world_off) *out_has_world_off = false;
    if (m == NULL || cloth32 == 0u) return false;
    if (!perf_va_ok((uint64_t)cloth32, 0x58ull)) {
        return false;
    }
    uint32_t x22 = le_ld32(m + cloth32 + 0x50u);
    if (x22 == 0u || !perf_va_ok((uint64_t)x22, 0x30ull)) return false;
    uint32_t skel = le_ld32(m + x22 + 0x28u);
    if (skel == 0u || !perf_va_ok((uint64_t)skel, 0x40ull)) return false;
    uint32_t skel_56 = le_ld32(m + skel + 56u);
    if (skel_56 == 0u || !perf_va_ok((uint64_t)skel_56, 8ull)) return false;

    int32_t cnt = (int32_t)le_ld32(m + cloth32 + 0x10u);
    if (cnt < 1 || cnt > 16) return false;
    uint32_t arr = le_ld32(m + cloth32 + 0x18u);
    if (arr == 0u || !perf_va_ok((uint64_t)arr, (uint64_t)(uint32_t)cnt * 72ull)) return false;

    uint32_t r_cnt  = le_ld32(m + x22 + 24u);
    uint32_t r_arr  = le_ld32(m + x22 + 32u);
    uint32_t l1_cnt = le_ld32(m + x22 + 8u);
    uint32_t l1_arr = le_ld32(m + x22 + 16u);

    bool any_active    = false;
    bool need_fa00     = false;
    bool has_world_off = false;
    for (uint32_t i = 0u; i < (uint32_t)cnt; i++) {
        uint32_t elem  = arr + i * 72u;
        uint32_t flags = le_ld32(m + elem + 24u);
        if ((flags & 8u) != 0u) continue;
        if ((flags & 3u) == 0u) {
            if ((flags & (1u << 12)) == 0u) {
                need_fa00 = true; // 0x02f5fa00 calls 0x02f645e0
            }
            continue;
        }
        uint32_t step_cnt = le_ld32(m + elem + 32u);
        if (step_cnt == 0u) continue;
        if ((flags & (1u << 10)) != 0u) {
            if ((le_ld8(m + elem + 25u) & 0x10u) != 0u) {
                need_fa00 = true; // 0x02f5fa00 calls 0x02f64320
            }
            continue;
        }

        // Require settled past init frames (step_cnt >= 4)
        if (step_cnt < 4u) {
            return false;
        }

        // Wave Q15: Active element with blend == 0.0f (animation-only) writes ZERO bones in
        // normal 0x02f61700 (flag_w5==0); hle_game_02f5fa00_reproject skips it cleanly so it
        // never overwrites animation bones and needs no R_N / rb0 / rb1 validation!
        // Partial fades (0 < blend < 1) are STRICTLY rejected so fades stay 100% 30 Hz!
        uint32_t blend_u = le_ld32(m + elem + 28u);
        if ((blend_u & 0x7fffffffu) == 0u) {
            if ((le_ld8(m + elem + 25u) & 0x10u) != 0u) {
                return false; // Side-effect 0x02f64320 active -> keep full path
            }
            any_active = true;
            continue;
        }
        if (blend_u != 0x3f800000u) {
            return false;
        }

        // If world-offset bit (elem+27 & 0x10) is set, 0x02f61700 reads parent_cloth (ctx_x3):
        // require exact parent_cloth when running the pre-0x0103fef0 fast path!
        if ((le_ld8(m + elem + 27u) & 0x10u) != 0u) {
            has_world_off = true;
            if (check_sp && !parent_known) {
                return false;
            }
        }

        if (r_arr == 0u || l1_arr == 0u) return false;
        if (i >= r_cnt || i >= l1_cnt) return false;
        uint32_t r_ent = r_arr + i * 56u;
        if (!perf_va_ok((uint64_t)r_ent, 56ull)) return false;

        // Verify R_N (3x3 rotation/scale at r_ent+0..44) is finite and cleanly invertible
        float a00 = le_ldf32(m + r_ent + 0u),  a01 = le_ldf32(m + r_ent + 4u),  a02 = le_ldf32(m + r_ent + 8u);
        float a10 = le_ldf32(m + r_ent + 16u), a11 = le_ldf32(m + r_ent + 20u), a12 = le_ldf32(m + r_ent + 24u);
        float a20 = le_ldf32(m + r_ent + 32u), a21 = le_ldf32(m + r_ent + 36u), a22 = le_ldf32(m + r_ent + 40u);
        float det = a00 * (a11 * a22 - a12 * a21) -
                    a01 * (a10 * a22 - a12 * a20) +
                    a02 * (a10 * a21 - a11 * a20);
        if (!isfinite(det) || fabsf(det) <= 0.01f) return false;

        int32_t r_mi = (int32_t)le_ld32(m + r_ent + 48u);
        int32_t r_bi = (int32_t)le_ld32(m + r_ent + 52u);
        if (r_mi < 0 || r_bi < 0) return false;
        uint32_t l1 = l1_arr + (i << 4);
        if (!perf_va_ok((uint64_t)l1, 16ull)) return false;
        uint32_t l2_cnt = le_ld32(m + l1);
        uint32_t l2_arr = le_ld32(m + l1 + 8u);
        if ((uint32_t)r_mi >= l2_cnt || l2_arr == 0u) return false;
        uint32_t l2 = l2_arr + ((uint32_t)r_mi << 4);
        if (!perf_va_ok((uint64_t)l2, 16ull)) return false;
        uint32_t l3_cnt = le_ld32(m + l2);
        uint32_t l3_arr = le_ld32(m + l2 + 8u);
        if ((uint32_t)r_bi >= l3_cnt || l3_arr == 0u) return false;
        uint32_t rb_inf = l3_arr + (uint32_t)r_bi * 168u;
        if (!perf_va_ok((uint64_t)rb_inf, 120ull)) return false;
        int16_t rb0 = (int16_t)le_ld16(m + rb_inf + 112u);
        int16_t rb1 = (int16_t)le_ld16(m + rb_inf + 114u);
        if (rb0 < 0 || rb1 < 0) return false;

        any_active = true;
        need_fa00  = true;
    }
    if (!any_active) return false;

    if (need_fa00) {
        if (check_sp && (sp < 0x450ull || !perf_va_ok(sp - 0x450ull, 0x450ull))) {
            return false;
        }
#ifdef ACNH_PERF_HOOKS_STANDALONE
        if (dispatch_lookup(0x02f5fa00ull) == NULL) {
            return false;
        }
#endif
        if (!perf_va_ok(0x042d0670ull, 8ull) || !perf_va_ok(0x042d0660ull, 8ull) ||
            !perf_va_ok(0x042d1740ull, 8ull) || !perf_va_ok(0x042d17b0ull, 8ull)) {
            return false;
        }
        if (!perf_va_ok(le_ld64(m + 0x042d0660u), 1ull) ||
            !perf_va_ok(le_ld64(m + 0x042d17b0u), 48ull)) {
            return false;
        }
        // When bit 17 (coupled-cloth scale matrix) is set, verify unity scale on self (and parent_cloth
        // if coupled) directly on ModelUnitNW root bone 0 (the exact matrix 0x02f614b0 reads!) with
        // fallback to gsys::Model scale fields so BoneCopyModelComponent (0x010345a0, no mc+0xdc0!)
        // and AttachModelComponent (0x017cbe60) both prove 0x02f614b0 == Identity cleanly!
        if ((le_ld32(m + cloth32 + 0x48u) & (1u << 17)) != 0u) {
            int sb0 = perf_cloth_check_bone0_unity(m, (uint64_t)cloth32, NULL);
            if (sb0 < 0) return false;
            if (sb0 == 0 && !perf_model_has_unity_scale(m, model)) {
                return false;
            }
            if (parent_cloth != 0ull) {
                uint64_t p_cloth_mdl = 0ull;
                int pb0 = perf_cloth_check_bone0_unity(m, parent_cloth, &p_cloth_mdl);
                if (pb0 < 0) return false;
                if (pb0 == 0) {
                    bool p_ok = (p_cloth_mdl != 0ull && perf_model_has_unity_scale(m, p_cloth_mdl));
                    if (!p_ok && mc32 != 0u && perf_va_ok((uint64_t)mc32, 0xdc8ull)) {
                        uint64_t parent_mdl = le_ld64(m + mc32 + 0xdc0u);
                        p_ok = perf_model_has_unity_scale(m, parent_mdl);
                    }
                    if (!p_ok) return false;
                }
            } else if (!parent_known && mc32 != 0u && perf_va_ok((uint64_t)mc32, 8ull)) {
                uint64_t mc_vt = le_ld64(m + mc32);
                bool has_attach_pmdl = false;
                if (mc_vt == 0ull) {
                    has_attach_pmdl = true; // Synthetic unit-test mock with mc+0xdc0
                } else if (perf_va_ok(mc_vt, 0x1c8ull) &&
                           le_ld64(m + (uint32_t)mc_vt + 0x1c0u) == 0x017cbe60ull) {
                    has_attach_pmdl = true; // AttachModelComponent (has parent_mdl at +0xdc0)
                }
                if (has_attach_pmdl) {
                    if (!perf_va_ok((uint64_t)mc32, 0xdc8ull)) {
                        return false;
                    }
                    uint64_t parent_mdl = le_ld64(m + mc32 + 0xdc0u);
                    if (parent_mdl != 0ull) {
                        int pb0 = perf_model_root_bone0_unity(m, parent_mdl);
                        if (pb0 < 0 || (pb0 == 0 && !perf_model_has_unity_scale(m, parent_mdl))) {
                            return false;
                        }
                    }
                } else {
                    // Non-AttachModelComponent (e.g. BoneCopyModelComponent 0x010345a0 has no mc+0xdc0!):
                    // do not guess parent_cloth scale when !parent_known; 0x010317f0 resolves exact
                    // parent_cloth (parent_known=true via w9_id==0 or s_t23_cloth_target_cache)!
                    return false;
                }
            }
        }
    }

    if (out_need_fa00)     *out_need_fa00     = need_fa00;
    if (out_has_world_off) *out_has_world_off = has_world_off;
    return true;
}

static inline bool perf_phive_cloth_can_root_reproject(const uint8_t *m, uint32_t cloth32,
                                                       uint64_t model, uint64_t parent_cloth,
                                                       uint32_t mc32, uint64_t sp,
                                                       bool *out_need_fa00) {
    return perf_phive_cloth_can_root_reproject_ex(m, cloth32, model, parent_cloth, true,
                                                  mc32, sp, true, out_need_fa00, NULL);
}

static void perf_phive_cloth_exec_root_reproject(Cpu *c, uint32_t cloth32,
                                                 uint64_t parent_cloth, float incoming_dt) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp32     = (uint32_t)(saved_sp - 0x450ull);
    c->sp             = (uint64_t)sp32;

    // Build sead::FixedSafeString<1024> identically to hle_game_02f5ec70 (0x02f5ed30..0x02f5ed8c)
    uint32_t str_va = sp32 + 8u;
    uint32_t buf_va = str_va + 0x14u;
    uint64_t vt_buf = le_ld64(m + 0x042d0670u) + 0x10ull;
    le_st64(m + str_va + 0x00u, vt_buf);
    le_st64(m + str_va + 0x08u, (uint64_t)buf_va);
    le_st32(m + str_va + 0x10u, 0x400u);
    le_st8(m + buf_va + 0x3ffu, 0u);
    uint8_t  nul    = le_ld8(m + le_ld32(m + 0x042d0660u));
    uint64_t vt_fix = le_ld64(m + 0x042d1740u) + 0x10ull;
    le_st8(m + buf_va, nul);
    le_st64(m + str_va + 0x00u, vt_fix);

    c->x[0] = (uint64_t)cloth32;
    c->x[1] = (uint64_t)str_va;
    c->x[2] = 1ull; // flag_w2 = 1 -> rigid 30 Hz root-bone reprojection (R_{N+1} * inv(R_N) * C_N)!
    c->x[3] = parent_cloth;
    v_set32(&c->v[0], f32_bits(incoming_dt));
#ifdef ACNH_PERF_HOOKS_STANDALONE
    GuestFn fa00 = dispatch_lookup(0x02f5fa00ull);
    if (fa00) fa00(c);
#else
    hle_game_02f5fa00_reproject(c);
#endif
    c->sp = saved_sp;
}

static inline uint32_t perf_pcloth_cache_flags_key(void) {
    uint32_t k = acnh_perf_fast_flags();
    if (s_cfg.enabled)           k |= 0x10000000u;
    if (s_cfg.gate_phive_cloth)  k |= 0x20000000u;
    if (s_cfg.q16_rigid_cloth)   k |= 0x40000000u;
    return k;
}

static inline uint32_t perf_pcloth_cache_mtx_sig(const uint8_t *mem, uint32_t cloth32, uint64_t model) {
    uint32_t sig = perf_va_ok(model, 0x268ull) ? perf_mtx_sig_48(mem + (uint32_t)model + 0x238u) : 0u;
    if (perf_va_ok((uint64_t)cloth32, 0x50ull)) {
        sig ^= le_ld32(mem + cloth32 + 0x48u) * 0x01000193u;
    }
    return sig;
}

// Wave L WL-P23-2b + Wave Q14 Rank 1 + Wave W4.8 Opt 2: Strictly read-only prediction of whether the upcoming
// 0x02f5fb80 call for (cloth_obj, mc_obj) on this frame will skip Havok sim, plus single-frame per-core decision
// cache so acnh_perf_try_skip_phive_cloth_fast_cpu doesn't repeat eval_policy + can_reproject + bucket-63 lock!
bool acnh_perf_will_skip_phive_cloth(const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    uint32_t cid = perf_core_idx();
    PerfPclothDecCache *dc = &s_pcloth_dec_cache[cid];
    dc->valid = 0u;

    if (mem == NULL || cloth_obj == 0ull || mc_obj == 0ull) return false;
    if (!perf_va_ok(mc_obj, 0x900ull)) return false;

    uint32_t cloth32 = (uint32_t)cloth_obj;
    uint32_t mc32    = (uint32_t)mc_obj;
    uint64_t model   = le_ld64(mem + mc32 + 0x8a8u);
    if (model == 0ull) return false;

    uint32_t cur_frame    = perf_cur_frame();
    uint32_t mc_flags     = le_ld32(mem + mc32 + 0x8f8u);
    uint32_t mtx_sig      = perf_pcloth_cache_mtx_sig(mem, cloth32, model);
    uint32_t cam_seq_snap = __atomic_load_n(&s_cam_seq, __ATOMIC_RELAXED);

    PerfClothPolicy pol;
    const float nom_dt = 1.0f / 30.0f;
    perf_phive_cloth_eval_policy(mem, cloth32, model, mc_obj, nom_dt, &pol);
    uint32_t flags_snap = perf_pcloth_cache_flags_key();
    if (!pol.offscreen_pause && pol.cadence <= 1u && pol.stationary_cadence <= 1u &&
        !pol.q16_rigid_always && !pol.player_reproject_15hz &&
        !pol.npc_rigid_reproject && !pol.npc_far_160) {
        // Cache action == 0 (run) so try_skip_fast_cpu avoids duplicate eval_policy!
        dc->cloth_va      = cloth32;
        dc->mc_va         = mc32;
        dc->model_va      = (uint32_t)model;
        dc->mc_flags      = mc_flags;
        dc->mtx_sig       = mtx_sig;
        dc->cur_frame     = cur_frame;
        dc->scene_epoch   = perf_combined_scene_epoch();
        dc->flags_snap    = flags_snap;
        dc->cam_seq_snap  = cam_seq_snap;
        dc->slot_idx      = ACNH_PHIVE_CLOTH_SLOTS;
        dc->action        = 0u;
        dc->need_fa00     = 0u;
        dc->bank_dt       = 0u;
        dc->pause_flag    = 0u;
        dc->has_world_off = 0u;
        dc->has_bit17     = 0u;
        dc->valid         = 1u;
        return false;
    }

    bool can_reproject = false;
    bool need_fa00     = true;
    bool has_world_off = false;
    bool checked_rep   = false;
    if (pol.q16_rigid_always || pol.player_reproject_15hz || pol.npc_rigid_reproject ||
        pol.npc_far_160 || pol.stationary_cadence > 1u) {
        checked_rep   = true;
        can_reproject = perf_phive_cloth_can_root_reproject_ex(mem, cloth32, model, 0ull, false,
                                                               pol.mc32, 0ull, false,
                                                               &need_fa00, &has_world_off);
    }
    bool has_bit17 = checked_rep && perf_va_ok(cloth_obj, 0x4cull) &&
                     ((le_ld32(mem + cloth32 + 0x48u) & (1u << 17)) != 0u);

    uint8_t  action     = 0u;
    uint8_t  bank_dt    = 0u;
    uint8_t  pause_flag = 0u;
    uint32_t slot_idx   = ACNH_PHIVE_CLOTH_SLOTS;
    perf_bucket_lock(63u);
    uint32_t ep = perf_combined_scene_epoch();
    PhiveClothEntry *e = perf_phive_cloth_slot_locked(cloth32, ep, false);
    if (e != NULL) {
        slot_idx = (uint32_t)(e - s_st.phive_cloth);
        uint32_t age = cur_frame - e->first_frame;
        bool first_4f = !(age >= 4u && age <= 0x80000000u);
        bool same_frame = (e->last_frame == cur_frame);
        if (!first_4f && !same_frame) {
            if (pol.offscreen_pause || (pol.npc_far_160 && !can_reproject)) {
                action     = 1u;
                pause_flag = 1u;
                bank_dt    = pol.offscreen_pause ? 1u : 0u;
            } else if (!e->was_paused) {
                uint32_t eff_cadence = (pol.q16_rigid_always && can_reproject) ? 1u : pol.cadence;
                if (eff_cadence <= 1u && pol.q16_fallback_stat_15hz && !can_reproject &&
                    perf_cloth_mtx_match(e, &pol) && e->idle_solves >= 4u) {
                    eff_cadence = 2u;
                }
                if ((pol.q16_rigid_always || pol.npc_far_160) && can_reproject && e->pending_dt == 0.0f) {
                    action = 3u;
                } else if (eff_cadence <= 1u && pol.stationary_cadence > 1u && can_reproject &&
                           perf_cloth_mtx_match(e, &pol) && e->pending_dt == 0.0f && e->idle_solves >= 4u &&
                           (((cloth32 >> 6) + cur_frame) % pol.stationary_cadence) != 0u) {
                    action = 4u;
                } else if (eff_cadence > 1u) {
                    float max_pending = (float)(eff_cadence - 1u) * nom_dt + 1e-5f;
                    if ((e->pending_dt + nom_dt) <= max_pending &&
                        (((cloth32 >> 6) + cur_frame) % eff_cadence) != 0u) {
                        action  = 2u;
                        bank_dt = 1u;
                    }
                } else if (pol.npc_rigid_reproject && can_reproject && e->pending_dt == 0.0f &&
                           (((cloth32 >> 6) + cur_frame) & pol.npc_rigid_mask) != 0u) {
                    action = 5u;
                } else if (pol.player_reproject_15hz && can_reproject &&
                           (pol.player_reproject_no_bank
                                ? (e->pending_dt == 0.0f)
                                : ((e->pending_dt + nom_dt) <= (1.0f / 30.0f + 1e-5f))) &&
                           (((cloth32 >> 6) + cur_frame) % 2u) != 0u) {
                    action  = 6u;
                    bank_dt = pol.player_reproject_no_bank ? 0u : 1u;
                }
            }
        }
    }
    perf_bucket_unlock(63u);

    dc->cloth_va      = cloth32;
    dc->mc_va         = mc32;
    dc->model_va      = (uint32_t)model;
    dc->mc_flags      = mc_flags;
    dc->mtx_sig       = mtx_sig;
    dc->cur_frame     = cur_frame;
    dc->scene_epoch   = ep;
    dc->flags_snap    = flags_snap;
    dc->cam_seq_snap  = cam_seq_snap;
    dc->slot_idx      = slot_idx;
    dc->action        = action;
    dc->need_fa00     = (action >= 3u && need_fa00) ? 1u : 0u;
    dc->bank_dt       = bank_dt;
    dc->pause_flag    = pause_flag;
    dc->has_world_off = has_world_off ? 1u : 0u;
    dc->has_bit17     = has_bit17 ? 1u : 0u;
    dc->valid         = 1u;
    return (action != 0u);
}

// Wave M V2 + Wave Q14 Rank 1: Pre-skip cloth before 0x0103fef0 + RTTI + component-list walk + vfn+0x160.
// Used by stationary AttachModelComponent (0x017cbe60, where bone_exact proves R_{N+1} == R_N and
// 0x02ab78e0 is skipped) and tests. Matches acnh_perf_will_skip_phive_cloth 100%!
bool acnh_perf_try_skip_phive_cloth_fast(const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj, float dt) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    s_pcloth_dec_cache[perf_core_idx()].valid = 0u;
    if (mem == NULL || cloth_obj == 0ull || mc_obj == 0ull) return false;
    if (!perf_va_ok(mc_obj, 0x900ull)) return false;

    uint32_t cloth32 = (uint32_t)cloth_obj;
    uint64_t model   = le_ld64(mem + (uint32_t)mc_obj + 0x8a8u);
    if (model == 0ull) return false;

    PerfClothPolicy pol;
    perf_phive_cloth_eval_policy(mem, cloth32, model, mc_obj, dt, &pol);
    if (!pol.offscreen_pause && pol.cadence <= 1u && pol.stationary_cadence <= 1u &&
        !pol.q16_rigid_always && !pol.player_reproject_15hz &&
        !pol.npc_rigid_reproject && !pol.npc_far_160) {
        return false;
    }

    bool can_reproject = false;
    if (pol.q16_rigid_always || pol.player_reproject_15hz || pol.npc_rigid_reproject ||
        pol.npc_far_160 || pol.stationary_cadence > 1u) {
        can_reproject = perf_phive_cloth_can_root_reproject_ex(mem, cloth32, model, 0ull, false,
                                                               pol.mc32, 0ull, false, NULL, NULL);
    }

    uint32_t cur_frame   = perf_cur_frame();
    bool     should_skip = false;
    perf_bucket_lock(63u);
    uint32_t ep = perf_combined_scene_epoch();
    PhiveClothEntry *e = perf_phive_cloth_slot_locked(cloth32, ep, false);
    if (e != NULL) {
        uint32_t age = cur_frame - e->first_frame;
        bool first_4f   = !(age >= 4u && age <= 0x80000000u);
        bool same_frame = (e->last_frame == cur_frame);
        if (!first_4f && !same_frame) {
            if (pol.offscreen_pause || (pol.npc_far_160 && !can_reproject)) {
                if (pol.offscreen_pause) {
                    float next_dt = e->pending_dt + dt;
                    e->pending_dt = (next_dt > 0.167f) ? 0.167f : next_dt;
                }
                e->was_paused     = true;
                e->last_frame     = cur_frame;
                e->calls_in_frame = 1u;
                should_skip       = true;
            } else if (!e->was_paused) {
                uint32_t eff_cadence = (pol.q16_rigid_always && can_reproject) ? 1u : pol.cadence;
                if (eff_cadence <= 1u && pol.q16_fallback_stat_15hz && !can_reproject &&
                    perf_cloth_mtx_match(e, &pol) && e->idle_solves >= 4u) {
                    eff_cadence = 2u;
                }
                if ((pol.q16_rigid_always || pol.npc_far_160) && can_reproject && e->pending_dt == 0.0f) {
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    should_skip       = true;
                } else if (eff_cadence <= 1u && pol.stationary_cadence > 1u && can_reproject &&
                           perf_cloth_mtx_match(e, &pol) && e->pending_dt == 0.0f && e->idle_solves >= 4u &&
                           (((cloth32 >> 6) + cur_frame) % pol.stationary_cadence) != 0u) {
                    // Wave U: Pure skip ONLY here in acnh_perf_try_skip_phive_cloth_fast (called from
                    // 0x017cbe60 when bone_exact actually skipped 0x02ab78e0, so previous cloth bones
                    // weren't overwritten!). Matches acnh_perf_will_skip_phive_cloth 100%!
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    should_skip       = true;
                } else if (eff_cadence > 1u) {
                    float max_pending = (float)(eff_cadence - 1u) * (1.0f / 30.0f) + 1e-5f;
                    if ((e->pending_dt + dt) <= max_pending &&
                        (((cloth32 >> 6) + cur_frame) % eff_cadence) != 0u) {
                        e->pending_dt    += dt;
                        e->last_frame     = cur_frame;
                        e->calls_in_frame = 1u;
                        should_skip       = true;
                    }
                } else if (pol.npc_rigid_reproject && can_reproject && e->pending_dt == 0.0f &&
                           (((cloth32 >> 6) + cur_frame) & pol.npc_rigid_mask) != 0u) {
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    should_skip       = true;
                } else if (pol.player_reproject_15hz && can_reproject &&
                           (pol.player_reproject_no_bank
                                ? (e->pending_dt == 0.0f)
                                : ((e->pending_dt + dt) <= (1.0f / 30.0f + 1e-5f))) &&
                           (((cloth32 >> 6) + cur_frame) % 2u) != 0u) {
                    if (!pol.player_reproject_no_bank) {
                        e->pending_dt += dt;
                    }
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    should_skip       = true;
                }
            }
        }
    }
    perf_bucket_unlock(63u);

    if (should_skip) {
        s_stats.phive_cloth_skips++;
        return true;
    }
    return false;
}

// Wave Q14 Rank 1 + Wave Q15 + Wave Q16 A#2: Full Cpu*-aware pre-skip for hle_game_010317f0 (ClothComponent::calcCloth).
// Handles pure skips AND directly invokes exact 30 Hz rigid root-bone reprojection 0x02f5fa00_reproject(flag_w2=1)
// on q16_rigid_always / player_reproject_15hz / npc_rigid_reproject / npc_far_160 frames (strictly when can_reproject == true),
// bypassing 0x0103fef0 + RTTI + component walk + vfn+0x160 + 0x02f5fb80 with ZERO head/shirt lag!
bool acnh_perf_try_skip_phive_cloth_fast_cpu(Cpu *c, uint64_t cloth_obj, uint64_t mc_obj,
                                             float dt, uint64_t parent_cloth, bool parent_known) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (c == NULL || c->mem == NULL || cloth_obj == 0ull || mc_obj == 0ull) return false;
    if (!perf_va_ok(mc_obj, 0x900ull)) return false;

    const uint8_t *mem = c->mem;
    uint32_t cloth32   = (uint32_t)cloth_obj;
    uint32_t mc32      = (uint32_t)mc_obj;
    uint64_t model     = le_ld64(mem + mc32 + 0x8a8u);
    if (model == 0ull) return false;

    uint32_t cur_frame = perf_cur_frame();
    uint32_t cid       = perf_core_idx();
    PerfPclothDecCache *dc = &s_pcloth_dec_cache[cid];
    if (dc->valid != 0u && dc->cloth_va == cloth32 && dc->cur_frame == cur_frame &&
        dc->mc_va == mc32 && dc->model_va == (uint32_t)model) {
        uint32_t ep_now = perf_combined_scene_epoch();
        bool dt_ok = isfinite(dt) && fabsf(dt - (1.0f / 30.0f)) < 1e-4f;
        bool bit17_conflict = (dc->has_bit17 != 0u) &&
                              (parent_cloth != 0ull || (dc->action == 0u && parent_known));
        bool world_off_conflict = (dc->has_world_off != 0u) && !parent_known;
        bool sp_ok = (dc->action < 3u || dc->need_fa00 == 0u) ||
                     (c->sp >= 0x450ull && perf_va_ok(c->sp - 0x450ull, 0x450ull));
        if (dt_ok && !bit17_conflict && !world_off_conflict && sp_ok &&
            dc->scene_epoch == ep_now &&
            dc->flags_snap == perf_pcloth_cache_flags_key() &&
            dc->cam_seq_snap == __atomic_load_n(&s_cam_seq, __ATOMIC_RELAXED) &&
            dc->mc_flags == le_ld32(mem + mc32 + 0x8f8u) &&
            dc->mtx_sig == perf_pcloth_cache_mtx_sig(mem, cloth32, model)) {
            uint8_t  action     = dc->action;
            uint8_t  need_fa00  = dc->need_fa00;
            uint8_t  bank_dt    = dc->bank_dt;
            uint8_t  pause_flag = dc->pause_flag;
            uint32_t slot_idx   = dc->slot_idx;
            dc->valid = 0u; // Consume single-frame cache so settle loops fall through cleanly!

            if (action == 0u) {
                return false; // Zero eval_policy, zero can_reproject, zero bucket-63 lock!
            }
            if (action >= 3u && bank_dt == 0u && pause_flag == 0u && slot_idx < ACNH_PHIVE_CLOTH_SLOTS) {
                PhiveClothEntry *e = &s_st.phive_cloth[slot_idx];
                if (__atomic_load_n(&e->epoch, __ATOMIC_RELAXED) == ep_now &&
                    __atomic_load_n(&e->cloth_va, __ATOMIC_RELAXED) == cloth32 &&
                    __atomic_load_n(&e->last_frame, __ATOMIC_RELAXED) != cur_frame) {
                    __atomic_store_n(&e->last_frame,     cur_frame, __ATOMIC_RELAXED);
                    __atomic_store_n(&e->calls_in_frame, 1u,        __ATOMIC_RELAXED);
                    s_stats.phive_cloth_skips++;
                    if (need_fa00 != 0u) {
                        perf_phive_cloth_exec_root_reproject(c, cloth32, parent_cloth, dt);
                    }
                    return true;
                }
            } else if (slot_idx < ACNH_PHIVE_CLOTH_SLOTS) {
                bool applied = false;
                perf_bucket_lock(63u);
                PhiveClothEntry *e = &s_st.phive_cloth[slot_idx];
                if (e->epoch == ep_now && e->cloth_va == cloth32 && e->last_frame != cur_frame) {
                    if (pause_flag != 0u) {
                        if (bank_dt != 0u) {
                            float next_dt = e->pending_dt + dt;
                            e->pending_dt = (next_dt > 0.167f) ? 0.167f : next_dt;
                        }
                        e->was_paused = true;
                    } else if (bank_dt != 0u) {
                        e->pending_dt += dt;
                    }
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    applied           = true;
                }
                perf_bucket_unlock(63u);
                if (applied) {
                    s_stats.phive_cloth_skips++;
                    if (action >= 3u && need_fa00 != 0u) {
                        perf_phive_cloth_exec_root_reproject(c, cloth32, parent_cloth, dt);
                    }
                    return true;
                }
            }
        }
    }
    dc->valid = 0u;

    PerfClothPolicy pol;
    perf_phive_cloth_eval_policy(mem, cloth32, model, mc_obj, dt, &pol);
    if (!pol.offscreen_pause && pol.cadence <= 1u && pol.stationary_cadence <= 1u &&
        !pol.q16_rigid_always && !pol.player_reproject_15hz &&
        !pol.npc_rigid_reproject && !pol.npc_far_160) {
        return false;
    }

    bool can_reproject = false;
    bool need_fa00     = true;
    if (pol.q16_rigid_always || pol.player_reproject_15hz || pol.npc_rigid_reproject ||
        pol.npc_far_160 || pol.stationary_cadence > 1u) {
        can_reproject = perf_phive_cloth_can_root_reproject_ex(mem, cloth32, model, parent_cloth,
                                                               parent_known, pol.mc32, c->sp, true,
                                                               &need_fa00, NULL);
    }

    bool     should_skip       = false;
    bool     do_root_reproject = false;
    perf_bucket_lock(63u);
    uint32_t ep = perf_combined_scene_epoch();
    PhiveClothEntry *e = perf_phive_cloth_slot_locked(cloth32, ep, false);
    if (e != NULL) {
        uint32_t age    = cur_frame - e->first_frame;
        bool first_4f   = !(age >= 4u && age <= 0x80000000u);
        bool same_frame = (e->last_frame == cur_frame);
        if (!first_4f && !same_frame) {
            if (pol.offscreen_pause || (pol.npc_far_160 && !can_reproject)) {
                if (pol.offscreen_pause) {
                    float next_dt = e->pending_dt + dt;
                    e->pending_dt = (next_dt > 0.167f) ? 0.167f : next_dt;
                }
                e->was_paused     = true;
                e->last_frame     = cur_frame;
                e->calls_in_frame = 1u;
                should_skip       = true;
            } else if (!e->was_paused) {
                uint32_t eff_cadence = (pol.q16_rigid_always && can_reproject) ? 1u : pol.cadence;
                if (eff_cadence <= 1u && pol.q16_fallback_stat_15hz && !can_reproject &&
                    perf_cloth_mtx_match(e, &pol) && e->idle_solves >= 4u) {
                    eff_cadence = 2u;
                }
                if ((pol.q16_rigid_always || pol.npc_far_160) && can_reproject && e->pending_dt == 0.0f) {
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    do_root_reproject = true;
                } else if (eff_cadence <= 1u && pol.stationary_cadence > 1u && can_reproject &&
                           perf_cloth_mtx_match(e, &pol) && e->pending_dt == 0.0f && e->idle_solves >= 4u &&
                           (((cloth32 >> 6) + cur_frame) % pol.stationary_cadence) != 0u) {
                    // Wave U: ALWAYS execute 30 Hz rigid root-bone reprojection (NEVER pure should_skip!)
                    // because 0x02ab7c60 overwrites ear/tail bones with Pose_Anim(t) at 30 Hz!
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    do_root_reproject = true;
                } else if (eff_cadence > 1u) {
                    float max_pending = (float)(eff_cadence - 1u) * (1.0f / 30.0f) + 1e-5f;
                    if ((e->pending_dt + dt) <= max_pending &&
                        (((cloth32 >> 6) + cur_frame) % eff_cadence) != 0u) {
                        e->pending_dt    += dt;
                        e->last_frame     = cur_frame;
                        e->calls_in_frame = 1u;
                        should_skip       = true;
                    }
                } else if (pol.npc_rigid_reproject && can_reproject && e->pending_dt == 0.0f &&
                           (((cloth32 >> 6) + cur_frame) & pol.npc_rigid_mask) != 0u) {
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    do_root_reproject = true;
                } else if (pol.player_reproject_15hz && can_reproject &&
                           (pol.player_reproject_no_bank
                                ? (e->pending_dt == 0.0f)
                                : ((e->pending_dt + dt) <= (1.0f / 30.0f + 1e-5f))) &&
                           (((cloth32 >> 6) + cur_frame) % 2u) != 0u) {
                    if (!pol.player_reproject_no_bank) {
                        e->pending_dt += dt;
                    }
                    e->last_frame     = cur_frame;
                    e->calls_in_frame = 1u;
                    do_root_reproject = true;
                }
            }
        }
    }
    perf_bucket_unlock(63u);

    if (should_skip) {
        s_stats.phive_cloth_skips++;
        return true;
    }
    if (do_root_reproject) {
        s_stats.phive_cloth_skips++;
        if (need_fa00) {
            perf_phive_cloth_exec_root_reproject(c, cloth32, parent_cloth, dt);
        }
        return true;
    }
    return false;
}

void hle_perf_phive_cloth_calc(Cpu *c) {
    perf_ensure_init();
#ifdef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PHIVE_CLOTH_CALC);
    if (!orig) return;
#endif

    uint32_t cloth32   = (uint32_t)c->x[0];
    uint32_t cur_frame = perf_cur_frame();
    bool gate_active   = (s_cfg.enabled && s_cfg.gate_phive_cloth);
    float incoming_dt  = v_getf32(&c->v[0], 0);
    uint32_t core_id   = perf_core_idx();
    s_pcloth_dec_cache[core_id].valid = 0u;
    uint32_t hint_slot = core_id & 3u;
    uint64_t mc_hint   = (s_phive_cloth_mc_hint_ep[hint_slot] == perf_heap_destroy_epoch_relaxed())
                             ? (uint64_t)s_phive_cloth_mc_hint[hint_slot]
                             : 0ull;

    // Compute camera, distance, LOD eligibility & strict off-screen pause BEFORE acquiring lock!
    PerfClothPolicy pol;
    perf_phive_cloth_eval_policy(c->mem, cloth32, c->x[1], mc_hint, incoming_dt, &pol);

    // Wave Q9-2C / Q10.5 / Q15 / Q16 A#2 / Wave U: Pre-validate rigid root-bone reprojection BEFORE acquiring lock(63)!
    bool can_reproject = false;
    bool need_fa00     = true;
    if (pol.q16_rigid_always || pol.player_reproject_15hz || pol.npc_rigid_reproject ||
        pol.npc_far_160 || pol.stationary_cadence > 1u) {
        can_reproject = perf_phive_cloth_can_root_reproject(c->mem, cloth32, c->x[1], c->x[3],
                                                            pol.mc32, c->sp, &need_fa00);
    }

    bool     should_skip       = false;
    bool     do_root_reproject = false;
    bool     clamp_wake_dt     = false;
    float    consumed_dt       = 0.0f;
    uint32_t cloth_lod         = 0u;
    if (cloth32 != 0u) {
        perf_bucket_lock(63u);
        uint32_t ep = perf_combined_scene_epoch();
        PhiveClothEntry *e = perf_phive_cloth_slot_locked(cloth32, ep, true);
        bool first_4f       = true;
        bool is_settle_loop = false;
        if (e->epoch != ep || e->cloth_va != cloth32) {
            e->cloth_va       = cloth32;
            e->first_frame    = cur_frame;
            e->last_frame     = cur_frame;
            e->calls_in_frame = 1u;
            e->epoch          = ep;
            e->pending_dt     = 0.0f;
            e->was_paused     = false;
            e->has_last_state = false;
            e->idle_solves    = 0u;
            e->idle_skips     = 0u;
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

        bool mtx_same = perf_cloth_mtx_match(e, &pol);

        // Never skip during warmup, settle loops, or beyond (cadence - 1) consecutive skipped frames
        // so conserved pending_dt + incoming_dt stays bounded and flushes immediately on frustum entry!
        if ((pol.offscreen_pause || (pol.npc_far_160 && !can_reproject)) && !first_4f && !is_settle_loop) {
            if (pol.offscreen_pause) {
                float next_dt = e->pending_dt + incoming_dt;
                e->pending_dt = (next_dt > 0.167f) ? 0.167f : next_dt;
            }
            e->was_paused = true;
            should_skip   = true;
        } else {
            bool waking_from_pause = e->was_paused;
            e->was_paused = false;
            uint32_t eff_cadence = (pol.q16_rigid_always && can_reproject) ? 1u : pol.cadence;
            if (eff_cadence <= 1u && pol.q16_fallback_stat_15hz && !can_reproject &&
                mtx_same && e->idle_solves >= 4u) {
                eff_cadence = 2u;
            }
            float max_pending = (eff_cadence > 1u) ? ((float)(eff_cadence - 1u) * (1.0f / 30.0f) + 1e-5f) : 0.0f;
            if (!waking_from_pause && (pol.q16_rigid_always || pol.npc_far_160) && can_reproject &&
                !first_4f && !is_settle_loop && e->pending_dt == 0.0f) {
                // Wave Q16 A#2 / Q11 Cut #11b / Wave U: Checked FIRST (before stationary_cadence) so dense
                // outdoor Island (gov>=3, !cam_cut) PlayerParts & ALL NPCs (or >=160u visible NPCs) ALWAYS
                // execute 30 Hz rigid root-bone reprojection (ZERO Havok solve & ZERO Pose_Anim snap-back!).
                do_root_reproject = true;
            } else if (!waking_from_pause && eff_cadence <= 1u && pol.stationary_cadence > 1u &&
                       can_reproject && !first_4f && !is_settle_loop && mtx_same && e->pending_dt == 0.0f &&
                       e->idle_solves >= 4u &&
                       (((cloth32 >> 6) + cur_frame) % pol.stationary_cadence) != 0u) {
                // Wave Q5/Q6/Q8 + Wave U + E10 Hole B: Settled stationary NPC (10 Hz >8u / 15 Hz <=8u, 0.002f eps),
                // PlayerParts (15 Hz exact), or stationary Player (7.5 Hz exact) MUST execute 30 Hz rigid root-bone
                // reprojection (do_root_reproject, NEVER pure should_skip!) because 0x02ab7c60 overwrites ear/tail
                // bones with Pose_Anim(t) at 30 Hz!
                do_root_reproject = true;
            } else if (!waking_from_pause && eff_cadence > 1u && !first_4f && !is_settle_loop &&
                       (e->pending_dt + incoming_dt) <= max_pending &&
                       (((cloth32 >> 6) + cur_frame) % eff_cadence) != 0u) {
                e->pending_dt += incoming_dt;
                should_skip = true;
            } else if (!waking_from_pause && pol.npc_rigid_reproject && can_reproject &&
                       !first_4f && !is_settle_loop && e->pending_dt == 0.0f &&
                       (((cloth32 >> 6) + cur_frame) & pol.npc_rigid_mask) != 0u) {
                // Wave Q10.5 + Wave Q14.2 Cut #3: Distant visible NPC/prop cloth on dense Island:
                // 3/4 frames (7.5 Hz, <=14u) or 7/8 frames (3.75 Hz, >14u gov>=3) use exact 30 Hz
                // rigid root-bone reprojection (0x02f5fa00 flag_w2=1) with zero Havok solve & zero
                // pending_dt banking, plus single-step Havok refresh so cloth stays relaxed!
                do_root_reproject = true;
            } else if (!waking_from_pause && pol.player_reproject_15hz && can_reproject &&
                       !first_4f && !is_settle_loop &&
                       (pol.player_reproject_no_bank
                            ? (e->pending_dt == 0.0f)
                            : ((e->pending_dt + incoming_dt) <= (1.0f / 30.0f + 1e-5f))) &&
                       (((cloth32 >> 6) + cur_frame) % 2u) != 0u) {
                // Wave Q9-2C + Wave Q15: Moving secondary PlayerParts / near props / close steady-walk NPCs
                // on heavy outdoor Island: skip Havok cloth sim on odd frames and run 30 Hz rigid root-bone
                // reprojection (0x02f5fa00_reproject flag_w2=1) so attachment stays 100% 30 Hz (ZERO detachment!).
                // Under gov >= 3 (player_reproject_no_bank=true), step even frames at exact 1/30s (cloth_lod=1)!
                if (!pol.player_reproject_no_bank) {
                    e->pending_dt += incoming_dt;
                }
                do_root_reproject  = true;
            } else if (e->pending_dt > 0.0f) {
                consumed_dt   = e->pending_dt;
                e->pending_dt = 0.0f;
                clamp_wake_dt = (waking_from_pause ||
                                 (pol.q16_rigid_always && can_reproject) ||
                                 (eff_cadence <= 1u &&
                                  (!pol.player_reproject_15hz || pol.player_reproject_no_bank)));
            }
        }

        if (!should_skip && !do_root_reproject) {
            if (pol.has_mtx) {
                if (mtx_same) {
                    if (e->idle_solves < 1000u) e->idle_solves++;
                } else {
                    memcpy(e->last_mtx, pol.cur_mtx, sizeof e->last_mtx);
                    e->has_last_state = true;
                    e->idle_solves    = 0u;
                }
            } else {
                e->idle_solves = 0u;
            }
            if (pol.lod_eligible) {
                // Wave T Fix #3: Keep cloth_lod = 1u (sub=1, iter<=2, BendLink/BendStiffness active!)
                // for all eligible 3D actors instead of downgrading NPCs > 10u to cloth_lod = 2u
                // (which dropped BendLink and caused K.K. Slider & villager ear-edge jitter/collapse!).
                cloth_lod = 1u;
            }
        }
        perf_bucket_unlock(63u);
    }

    if (should_skip) {
        s_stats.phive_cloth_skips++;
        return;
    }

    if (do_root_reproject) {
        s_stats.phive_cloth_skips++;
        if (need_fa00) {
            perf_phive_cloth_exec_root_reproject(c, cloth32, c->x[3], incoming_dt);
        }
        return;
    }

    float eff_dt = incoming_dt;
    if (consumed_dt > 0.0f && isfinite(incoming_dt) && incoming_dt > 0.0f) {
        // On wake from off-screen pause (entering camera frustum), step with single-frame incoming_dt
        // (1/30s) rather than 5x dt (25x Verlet dt^2 impulse) so skirts/shirts never collapse on entry!
        eff_dt = clamp_wake_dt ? incoming_dt : (incoming_dt + consumed_dt);
        v_set32(&c->v[0], f32_bits(eff_dt));
    }
    // Hard visual invariant: Cloth LOD 1/2 MUST use exact 1/30s dt (ZERO Verlet dt banking!)
    if (eff_dt > (1.0f / 30.0f + 1e-4f)) {
        cloth_lod = 0u;
    }

    s_stats.phive_cloth_runs++;
    uint32_t cslot = perf_cpu_slot(c);
    uint8_t prev_active = s_in_phive_cloth_active[cslot];
    if (gate_active) s_in_phive_cloth_active[cslot] = 1u;
    uint32_t prev_lod = __atomic_load_n(&s_cloth_lod_core[core_id], __ATOMIC_RELAXED);
    __atomic_store_n(&s_cloth_lod_core[core_id], cloth_lod, __ATOMIC_RELAXED);
#ifdef ACNH_PERF_HOOKS_STANDALONE
    orig(c);
#else
    // Exact 0x02f5fb80 thunk (`mov x2, x3; b 0x02f5ec70`) -> direct native C hle_game_02f5ec70!
    c->x[2] = c->x[3];
    hle_game_02f5ec70(c);
#endif
    __atomic_store_n(&s_cloth_lod_core[core_id], prev_lod, __ATOMIC_RELAXED);
    s_in_phive_cloth_active[cslot] = prev_active;
}

// ============================================================================
// 8. Wave 21 Layer3D Clean Pass Cuts:
//    - 0x02b26ad0 / 0x02b26ca0 : SSAO draw / release (fallback slot 15 = WHITE 1.0)
//    - 0x02b1eb10 / 0x02b1eb80 : Planar Reflection draw / release (fallback slot 13 = BLACK 0.0)
//    Audit #4: ssao_skipped_this_frame / ssao_saved_obj / refl_skipped_this_frame are owned
//    STRICTLY by Core 1 (NEVER cleared from Core 0 in perf_reset_scene_caches()!).
// ============================================================================

// Wave I: Strong atomic getters for active SSAO / Planar Reflection cuts (cleared on scene change/interior!).
bool acnh_perf_is_ssao_cut(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    return __atomic_load_n(&s_st.ssao_cut_active, __ATOMIC_RELAXED) != 0u;
}

bool acnh_perf_is_refl_cut(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    return __atomic_load_n(&s_st.refl_cut_active, __ATOMIC_RELAXED) != 0u;
}

// Wave Q14.2 Cut #4: Record engine's own view-0 "water visible in frustum" flag ([view0+0x401] & 0x20)
// atomically in a single 32-bit word for acnh_perf_gate_water_wave (strictly perf_va_ok-guarded!).
static inline void perf_record_view0_water_vis(const uint8_t *mem, uint64_t view,
                                               uint32_t cur_frame, uint32_t ep) {
    if (mem == NULL || view == 0ull || !perf_va_ok(view, 0x430ull)) return;
    uint32_t v32 = (uint32_t)view;
    if (le_ld8(mem + v32 + 8u) != 0u) return; // main camera view 0 only
    uint32_t has_w  = ((le_ld8(mem + v32 + 0x401u) & 0x20u) != 0u) ? 0x80000000u : 0u;
    uint32_t ep8    = (ep ^ (ep >> 16)) & 0xffu;
    uint32_t packed = has_w | 0x40000000u | (ep8 << 22) | (cur_frame & 0x3fffffu);
    __atomic_store_n(&s_st.water_vis_packed, packed, __ATOMIC_RELAXED);
}

// Wave W4.8 Opt 3 T1-5: Drain stale SSAO stack entries from prior aborted frames (keeps current-frame
// multi-view entries like WorkCraft MainView + ItemPreview intact!). Strictly enforces Wave R0 heap epoch UAF guard!
static void perf_ssao_drain_stale_entries(uint8_t *mem, uint32_t cur_frame) {
    if (s_st.ssao_stack_depth == 0u) return;
    uint32_t cur_hep = rt_heap_destroy_epoch();
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < s_st.ssao_stack_depth; i++) {
        PerfSsaoSavedEntry *e = &s_st.ssao_stack[i];
        if (e->frame == cur_frame) {
            if (kept != i) s_st.ssao_stack[kept] = *e;
            kept++;
        } else {
            if (e->has_saved_obj != 0u && e->ssao_obj != 0ull &&
                e->heap_epoch == cur_hep &&
                mem != NULL && perf_va_ok(e->ssao_obj, 0x6c9ull)) {
                le_st8(mem + (uint32_t)e->ssao_obj + 0x6c8u, e->saved_en);
            }
        }
    }
    s_st.ssao_stack_depth = kept;
}

void hle_perf_ssao_draw(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SSAO_DRAW);
    if (!orig) return;

    uint64_t view      = c->x[2];
    uint32_t cur_frame = perf_cur_frame();
    uint32_t ep        = perf_combined_scene_epoch();

    // Defensive Core-1 restoration ONLY for prior aborted frames (preserves nested WorkCraft multi-view stack!).
    perf_ssao_drain_stale_entries(c->mem, cur_frame);

    perf_record_view0_water_vis(c->mem, view, cur_frame, ep);
    if (s_st.ssao_epoch != ep) {
        s_st.ssao_epoch          = ep;
        s_st.ssao_cut_latched    = false;
        s_st.ssao_cut_interior   = false;
        s_st.ssao_on_streak      = 0u;
        s_st.ssao_off_streak     = 0u;
        s_st.has_ssao_eval_frame = false;
    }

    // Wave Q4 G1: Permanent post-warmup 3D-scene SSAO cut whenever draws >= scene_3d_draw_threshold
    // (cuts 7 Airport SSAO passes/frame, -1.5 ms GPU, plus Flyover/Island/WorkCraft cleanly using native
    // WHITE 1.0 fallback slot 15 & depth-4 ShadowMask guard; rollback via gate_ssao=0 in acnh_mem.cfg).
    if (!s_cfg.enabled || !s_cfg.gate_ssao || s_st.warmup_remaining > 0u) {
        s_st.ssao_cut_latched    = false;
        s_st.ssao_cut_interior   = false;
        s_st.ssao_on_streak      = 0u;
        s_st.ssao_off_streak     = 0u;
        s_st.has_ssao_eval_frame = false;
    } else if (!s_st.has_ssao_eval_frame || cur_frame != s_st.ssao_last_eval_frame) {
        s_st.ssao_last_eval_frame = cur_frame;
        s_st.has_ssao_eval_frame  = true;
        s_st.ssao_cut_latched     = (s_st.last_frame_draws >= s_cfg.scene_3d_draw_threshold);
        s_st.ssao_cut_interior    = false;
        s_st.ssao_on_streak       = 0u;
        s_st.ssao_off_streak      = 0u;
    }

    if (s_st.ssao_cut_latched && view != 0ull && perf_va_ok(view, 0xa0ull) &&
        s_st.ssao_stack_depth < ACNH_SSAO_STACK_MAX) {
        __atomic_store_n(&s_st.ssao_cut_active, 1u, __ATOMIC_RELAXED);
        // W24 + Wave R0 + Wave W4.8 Opt 3 T1-5: Push onto depth-4 SSAO stack so nested multi-view
        // scenes (WorkCraft MainView + ItemPreview Layer3D) NEVER prematurely restore [ssao_obj+0x6c8]
        // or double-release! If the same ssao_obj is already on the stack for cur_frame, mark
        // has_saved_obj = 0 on the inner entry so only the outermost release restores the byte!
        PerfSsaoSavedEntry *ent = &s_st.ssao_stack[s_st.ssao_stack_depth++];
        ent->ssao_obj      = 0ull;
        ent->heap_epoch    = 0u;
        ent->frame         = cur_frame;
        ent->saved_en      = 0u;
        ent->has_saved_obj = 0u;
        if (c->mem != NULL && perf_va_ok(c->x[0], 0x428ull)) {
            uint64_t ssao_obj = le_ld64(c->mem + (uint32_t)c->x[0] + 0x420u);
            if (ssao_obj != 0ull && perf_va_ok(ssao_obj, 0x6c9ull)) {
                ent->ssao_obj = ssao_obj;
                bool already_saved = false;
                for (uint32_t i = 0u; i + 1u < s_st.ssao_stack_depth; i++) {
                    if (s_st.ssao_stack[i].ssao_obj == ssao_obj &&
                        s_st.ssao_stack[i].has_saved_obj != 0u) {
                        already_saved = true;
                        break;
                    }
                }
                if (!already_saved) {
                    ent->saved_en      = le_ld8(c->mem + (uint32_t)ssao_obj + 0x6c8u);
                    ent->heap_epoch    = rt_heap_destroy_epoch();
                    ent->has_saved_obj = 1u;
                    le_st8(c->mem + (uint32_t)ssao_obj + 0x6c8u, 0u);
                }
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

    if (s_st.ssao_stack_depth == 0u) {
        __atomic_store_n(&s_st.ssao_cut_active, 0u, __ATOMIC_RELAXED);
    }
    s_stats.ssao_runs++;
    orig(c);
}

void hle_perf_ssao_release(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_SSAO_RELEASE);
    if (!orig) return;

    if (s_st.ssao_stack_depth > 0u) {
        uint64_t rel_obj = 0ull;
        if (c->mem != NULL && perf_va_ok(c->x[0], 0x428ull)) {
            rel_obj = le_ld64(c->mem + (uint32_t)c->x[0] + 0x420u);
        }
        // Match top-down by ssao_obj (supports both LIFO & FIFO multi-view releases; falls back to top).
        uint32_t idx = s_st.ssao_stack_depth - 1u;
        if (rel_obj != 0ull) {
            for (uint32_t i = s_st.ssao_stack_depth; i > 0u; i--) {
                if (s_st.ssao_stack[i - 1u].ssao_obj == rel_obj) {
                    idx = i - 1u;
                    break;
                }
            }
        }
        PerfSsaoSavedEntry e = s_st.ssao_stack[idx];
        for (uint32_t i = idx; i + 1u < s_st.ssao_stack_depth; i++) {
            s_st.ssao_stack[i] = s_st.ssao_stack[i + 1u];
        }
        s_st.ssao_stack_depth--;
        if (e.has_saved_obj != 0u && e.ssao_obj != 0ull &&
            e.heap_epoch == rt_heap_destroy_epoch() &&
            c->mem != NULL && perf_va_ok(e.ssao_obj, 0x6c9ull)) {
            le_st8(c->mem + (uint32_t)e.ssao_obj + 0x6c8u, e.saved_en);
        }
        return;
    }
    orig(c);
}

void hle_perf_planar_refl_draw(Cpu *c) {
    perf_ensure_init();
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_PLANAR_REFL_DRAW);
    if (!orig) return;

    s_st.refl_skipped_this_frame = false;

    uint64_t view      = c->x[2];
    uint32_t cur_frame = perf_cur_frame();
    uint32_t ep        = perf_combined_scene_epoch();
    perf_record_view0_water_vis(c->mem, view, cur_frame, ep);
    if (s_st.refl_epoch != ep) {
        s_st.refl_epoch          = ep;
        s_st.refl_cut_latched    = false;
        s_st.refl_on_streak      = 0u;
        s_st.refl_off_streak     = 0u;
        s_st.has_refl_eval_frame = false;
    }

    bool indoor_pres  = acnh_perf_indoor_pressure_active();
    bool dense_draws  = __atomic_load_n(&s_st.prop_dense_latched,   __ATOMIC_RELAXED);
    bool dense_island = __atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED);
    if (!s_cfg.enabled || !s_cfg.gate_planar_refl || s_st.warmup_remaining > 0u) {
        s_st.refl_cut_latched    = false;
        s_st.refl_on_streak      = 0u;
        s_st.refl_off_streak     = 0u;
        s_st.has_refl_eval_frame = false;
    } else if (!s_st.has_refl_eval_frame || cur_frame != s_st.refl_last_eval_frame) {
        s_st.refl_last_eval_frame = cur_frame;
        s_st.has_refl_eval_frame  = true;
        // Wave I D1 + Wave R2 C1:
        //   - Real Wii U default (!s_planar_refl_cfg_explicit): clean DynTex-safe PlanarRefl cut
        //     STRICTLY on latched dense outdoor Island at gov >= 3 (releases at !dense_island || gov < 2
        //     w/ 8f debounce so rivers stay reflective in Airport/Flyover/light Island/interiors!).
        //   - Explicit gate_planar_refl=1 override: Wave 21/I full policy (incl. Flyover/interiors).
        uint32_t gov = perf_cpu_gov_level();
        bool dense_want;
        bool interior_want;
        if (s_planar_refl_cfg_explicit) {
            dense_want    = dense_draws || (s_st.last_frame_draws >= 400u && s_st.pressure >= 0.45f);
            interior_want = perf_interior_pressure(0.65f);
        } else {
            dense_want    = (dense_island && gov >= 3u);
            interior_want = false;
        }
        if (!s_st.refl_cut_latched) {
            s_st.refl_off_streak = 0u;
            if (dense_want || interior_want) {
                if (++s_st.refl_on_streak >= 8u) {
                    s_st.refl_cut_latched = true;
                    s_st.refl_on_streak   = 0u;
                }
            } else {
                s_st.refl_on_streak = 0u;
            }
        } else {
            // Hysteresis release band + 8-frame debounce: never chatter ON/OFF on single-frame
            // WorldAoMap/streaming draw spikes or when pressure/draws hover near threshold.
            s_st.refl_on_streak = 0u;
            bool want_off = s_planar_refl_cfg_explicit
                                ? (!dense_want && (s_st.last_frame_draws < 45u || s_st.pressure <= 0.30f))
                                : (!dense_island || gov < 2u);
            if (want_off) {
                if (++s_st.refl_off_streak >= 8u) {
                    s_st.refl_cut_latched = false;
                    s_st.refl_off_streak  = 0u;
                }
            } else {
                s_st.refl_off_streak = 0u;
            }
        }
    }

    // Wave W4.8 Opt 3 T1-1: Skip PlanarRefl immediately under Indoor Tent Pressure (zero water indoors!)
    bool skip_refl_now = s_st.refl_cut_latched ||
                         (indoor_pres && s_cfg.enabled && s_cfg.gate_planar_refl);
    if (skip_refl_now && view != 0ull && perf_va_ok(view, 0xa0ull)) {
        __atomic_store_n(&s_st.refl_cut_active, 1u, __ATOMIC_RELAXED);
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

    __atomic_store_n(&s_st.refl_cut_active, 0u, __ATOMIC_RELAXED);
    s_st.refl_skipped_this_frame = false;
    s_stats.refl_runs++;

    // Wave Q6: Quarter-res (<= 0.25f, 256x144 @ 576p) PlanarReflection RT scale clamp on dense
    // outdoor Island/Flyover when PlanarRefl runs (4x less GPU fillrate while preserving real sky &
    // cliff reflections through animated river ripples!). Validates pointers & scale in (0.1f, 1.0f]
    // and cleanly restores original floats after orig(c) returns.
    uint32_t clamp_p32     = 0u;
    bool     clamped_sx    = false;
    bool     clamped_sy    = false;
    uint32_t saved_sx_bits = 0u;
    uint32_t saved_sy_bits = 0u;
    if (s_cfg.enabled && s_st.warmup_remaining == 0u &&
        (dense_island || dense_draws) &&
        c->mem != NULL && c->x[0] != 0ull && perf_va_ok(c->x[0], 0x428ull)) {
        uint64_t p420 = le_ld64(c->mem + (uint32_t)c->x[0] + 0x420u);
        if (p420 != 0ull && perf_va_ok(p420, 0x328ull)) {
            uint32_t p32 = (uint32_t)p420;
            float sx = le_ldf32(c->mem + p32 + 0x320u);
            float sy = le_ldf32(c->mem + p32 + 0x324u);
            if (isfinite(sx) && sx > 0.1f && sx <= 1.0f &&
                isfinite(sy) && sy > 0.1f && sy <= 1.0f) {
                clamp_p32 = p32;
                if (sx > 0.25f) {
                    saved_sx_bits = le_ld32(c->mem + p32 + 0x320u);
                    le_stf32(c->mem + p32 + 0x320u, 0.25f);
                    clamped_sx = true;
                }
                if (sy > 0.25f) {
                    saved_sy_bits = le_ld32(c->mem + p32 + 0x324u);
                    le_stf32(c->mem + p32 + 0x324u, 0.25f);
                    clamped_sy = true;
                }
            }
        }
    }

    orig(c);

    if (clamp_p32 != 0u) {
        if (clamped_sx) le_st32(c->mem + clamp_p32 + 0x320u, saved_sx_bits);
        if (clamped_sy) le_st32(c->mem + clamp_p32 + 0x324u, saved_sy_bits);
    }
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
// 9. Wave Q5 Arch B C1 & C3:
//    - 0x029f9720 : agl::pfx::DepthOfField::draw (atomic gameplay DoF cut on outdoor Island/Flyover !ev)
//    - Bloom 64x36 mip-2 tail trim predicate (acnh_perf_should_trim_bloom_tail)
//    - 0x02ae3d90 : gsys::DrawList::heapSortAndGatherFlags @ LR=0x0179fccc (WorldAoMap mr < 5.5f clutter filter)
// ============================================================================

#ifndef ACNH_PERF_HOOKS_STANDALONE
__attribute__((weak)) void hle_game_029f9720(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_DOF_DRAW);
    if (fn) fn(c);
}
__attribute__((weak)) void hle_game_02ae3d90(Cpu *c) {
    GuestFn fn = dispatch_lookup(ACNH_PERF_VA_DRAWLIST_SORT);
    if (fn) fn(c);
}
#endif

// Wave Q5 C1 / Q10.5 / Wave W4.8 Opt 3 T1-3: Skip gameplay DoF (mode == 0) on Playable Outdoor
// Island, Flyover, AND Indoor Tent Pressure! Stays 100% ON in CharaMake, Airport, light interiors,
// and bokeh/photo mode (mode == 1)!
bool acnh_perf_should_skip_gameplay_dof(const uint8_t *mem) {
    (void)mem;
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (!s_cfg.enabled || !s_cfg.gate_dof || s_st.warmup_remaining > 0u) return false;
    if (acnh_perf_indoor_pressure_active()) return true;
    if (!(__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
          __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED))) {
        return false;
    }
    return true;
}

// Wave Q10.5 + Wave W5.6: Clean native zero-bloom bypass on dense Outdoor Island & Flyover ONLY!
// Stays 100% ON indoors (tents keep warm lantern bloom!), in CharaMake, Airport, and Title (rollback: gate_bloom=0).
bool acnh_perf_should_skip_bloom(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    if (s_cfg.enabled && s_cfg.gate_bloom && s_st.warmup_remaining == 0u &&
        (__atomic_load_n(&s_st.dense_island_latched, __ATOMIC_RELAXED) ||
         __atomic_load_n(&s_st.prop_dense_latched, __ATOMIC_RELAXED))) {
        s_stats.bloom_skips++;
        return true;
    }
    s_stats.bloom_runs++;
    __atomic_store_n(&s_st.blm_ran_this_frame, 1u, __ATOMIC_RELAXED);
    return false;
}

bool acnh_perf_should_trim_bloom_tail(void) {
    if (!__atomic_load_n(&s_st.initialized, __ATOMIC_RELAXED)) return false;
    return s_cfg.enabled && s_cfg.gate_bloom_tail && s_st.warmup_remaining == 0u;
}

// Atomic top-level DepthOfField::draw (0x029f9720) cut:
// Returning early before 0x029f98b0/0x029f9370/0x029fa3d0/0x029fb010 is 100% identical to dof->enable==0
// ([x0+0x12d0]==0): allocates zero temp DoF RTs, leaves crisp HDR color RT untouched (zero black screen!).
void hle_perf_dof_draw(Cpu *c) {
    perf_ensure_init();
#ifdef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DOF_DRAW);
    if (!orig) return;
#endif
    uint64_t dof = c->x[0];
    if (c->mem != NULL && dof != 0ull && perf_va_ok(dof, 0x12d4ull)) {
        uint32_t d32 = (uint32_t)dof;
        uint32_t w23 = (uint32_t)c->x[2];
        // Check DoF enabled, view bit active, and normal gameplay mode == 0 (never cut mode == 1 bokeh/photo!)
        if (le_ld8(c->mem + d32 + 0x12d0u) != 0u &&
            (le_ld32(c->mem + d32 + 8u) & (1u << (w23 & 31u))) != 0u &&
            le_ld32(c->mem + d32 + 0x7d0u) == 0u &&
            acnh_perf_should_skip_gameplay_dof(c->mem)) {
            s_stats.dof_skips++;
            return;
        }
    }
    __atomic_store_n(&s_st.dof_ran_this_frame, 1u, __ATOMIC_RELAXED);
    s_stats.dof_runs++;
#ifdef ACNH_PERF_HOOKS_STANDALONE
    orig(c);
#else
    hle_game_029f9720(c);
#endif
}

// Wave Q5 C3: WorldAoMap static clutter caster filter (0x02ae3d90 @ LR=0x0179fccc from WorldAoMap::drawImpl).
// Compacts WorldAoMap's private DrawList in-place, dropping static ModelUnitNW clutter with 0.01f < mr < 5.5f
// (flowers, weeds, pebbles, tiny props) while keeping ALL mr >= 5.5f (trees, buildings, cliffs, Player, Villagers)
// and ALL dynamic/skinned models 100% untouched! Kills the 1330-draw WorldAoMap refresh spike.
void hle_perf_drawlist_sort_worldao_filter(Cpu *c) {
    if (__builtin_expect(c->x[30] == ACNH_PERF_VA_WORLDAO_SORT_LR, 0)) {
        perf_ensure_init();
        if (s_cfg.enabled && s_cfg.gate_worldao && !perf_worldao_in_warmup() &&
            c->mem != NULL && perf_va_ok(c->x[0], 0x40ull)) {
            uint8_t *m   = c->mem;
            uint32_t dl  = (uint32_t)c->x[0];
            int32_t  n   = (int32_t)le_ld32(m + dl + 0x3cu);
            uint64_t a28 = le_ld64(m + dl + 0x28u);
            uint64_t a30 = le_ld64(m + dl + 0x30u);
            if (n > 0 && n <= 8192 && a30 != 0ull && a28 == a30 &&
                perf_va_ok(a30, (uint64_t)(uint32_t)n << 3)) {
                uint32_t arr  = (uint32_t)a30;
                uint32_t kept = 0u;
                uint32_t drop = 0u;
                for (int32_t i = 0; i < n; i++) {
                    uint64_t item = le_ld64(m + arr + ((uint32_t)i << 3));
                    bool cull = false;
                    if (item != 0ull && perf_va_ok(item, 8ull)) {
                        uint64_t shape = le_ld64(m + (uint32_t)item);
                        if (shape != 0ull && perf_va_ok(shape, 0x10ull)) {
                            uint64_t mu = le_ld64(m + (uint32_t)shape + 8u);
                            if (mu != 0ull && perf_va_ok(mu, 0x40ull)) {
                                uint32_t mu32 = (uint32_t)mu;
                                // Strictly static ModelUnitNW (vt[+0x218] == 0x02adaa40 && [mu+0x10] == 0)
                                if (le_ld64(m + mu32 + 0x10u) == 0ull) {
                                    uint64_t vt = le_ld64(m + mu32);
                                    if (vt != 0ull && perf_va_ok(vt, 0x220ull) &&
                                        le_ld64(m + (uint32_t)vt + 0x218u) == 0x02adaa40ull) {
                                        uint64_t sph = le_ld64(m + mu32 + 0x38u);
                                        if (sph != 0ull && perf_va_ok(sph, 0x10ull)) {
                                            float wy = le_ldf32(m + (uint32_t)sph + 4u);
                                            float mr = le_ldf32(m + (uint32_t)sph + 12u);
                                            // Wave Q5 C3 + Wave Q6 G5: drop static clutter mr < 5.5f AND
                                            // flat Level-0 ground/beach/road/riverbed tiles (wy <= 0.5f && mr <= 7.25f).
                                            if (isfinite(mr) && mr > 0.01f &&
                                                (mr < 5.5f || (isfinite(wy) && wy <= 0.5f && mr <= 7.25f))) {
                                                cull = true;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (cull) {
                        drop++;
                    } else {
                        if (kept != (uint32_t)i) {
                            le_st64(m + arr + (kept << 3), item);
                        }
                        kept++;
                    }
                }
                if (drop > 0u) {
                    le_st32(m + dl + 0x3cu, kept);
                    s_stats.worldao_clutter_culled += (uint64_t)drop;
                }
            }
        }
    }
#ifdef ACNH_PERF_HOOKS_STANDALONE
    GuestFn orig = dispatch_lookup(ACNH_PERF_VA_DRAWLIST_SORT);
    if (orig) orig(c);
#else
    hle_game_02ae3d90(c);
#endif
}

// ============================================================================
// Explicit registration (call from loader.c after game_hot_hle_*_register)
// ============================================================================

void acnh_perf_register(void) {
    perf_ensure_init();
#if !defined(ACNH_PERF_HOOKS_STANDALONE) && defined(__WIIU__)
    perf_load_mem_cfg_once();
#endif
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_DRAW,    acnh_perf_gate_depth_shadow,         "perf::DepthShadow::draw");
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_CALC,    acnh_perf_gate_depth_shadow_calc,    "perf::DepthShadow::calc");
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_CROP,    acnh_perf_gate_shadow_crop,          "perf::DepthShadow::crop");
    hle_override(ACNH_PERF_VA_DEPTH_SHADOW_RELEASE, acnh_perf_gate_depth_shadow_release, "perf::DepthShadow::release");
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

    // Wave 17 hooks (Phase-3 ModelComponent cull cache + SkyDome/SkyEnv; SoundAtten 0x020410c0 opt-in below!)
    hle_override(ACNH_PERF_VA_MODEL_COMP_CALC_CULL, acnh_perf_gate_model_cull,      "perf:ModelComp::calcCull");
    hle_override(ACNH_PERF_VA_SKYDOME_CALC,         acnh_perf_gate_skydome,         "perf::ParkVR::skyDome");
    hle_override(ACNH_PERF_VA_SKY_ENV_CTRL,         acnh_perf_gate_sky_env_ctrl,    "perf::SkyEnv::ctrl");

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

    // Wave Q5 GPU Gameplay DoF cut & WorldAoMap mr < 5.5f static clutter filter
    hle_override(ACNH_PERF_VA_DOF_DRAW,             hle_perf_dof_draw,                    "perf::DepthOfField::draw");
    hle_override(ACNH_PERF_VA_DRAWLIST_SORT,        hle_perf_drawlist_sort_worldao_filter,"perf::WorldAoMap::sortFilter");

    // Opt-in delegates: ONLY register if explicitly enabled in config (avoids dead wrapper / dispatch overhead!)
    if (s_cfg.gate_sound_atten) {
        hle_override(ACNH_PERF_VA_SOUND_EMITTER_ATTEN, acnh_perf_gate_sound_atten,  "perf::SoundEmitter::atten");
    }
    if (s_cfg.gate_depth_shadow_cb) {
        hle_override(ACNH_PERF_VA_DEPTH_SHADOW_CB, acnh_perf_gate_depth_shadow_cb,  "perf::DepthShadow::drawCb");
    }
    if (s_cfg.gate_reflection) {
        hle_override(ACNH_PERF_VA_REFLECTION_CB,   acnh_perf_gate_reflection_cb,    "perf::Reflection::drawCb");
    }
    LOG("[perf-hooks] registered 35 engine performance hooks (+opt-in 0x020410c0/shd_cb/refl_cb)\n");
}
